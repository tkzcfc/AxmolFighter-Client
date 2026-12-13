#include "doctest/doctest.h"
#include "mugen/render/LayerRuntimeLoader.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/core/io/FileUtils.h"
#    include "vfs/VirtualFileSystem.h"
#    include <chrono>
#    include <filesystem>
#    include <fstream>
#    include <string>
#    include <vector>

namespace
{
// 原生临时文件只供本用例使用，不改变客户端既有挂载或资源缓存。
class RenderLayerFixture
{
public:
    RenderLayerFixture() : m_previous(mugen::io::vfs())
    {
        m_directory = std::filesystem::temp_directory_path() /
                      ("mugen-render-layer-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::error_code error;
        m_created = std::filesystem::create_directory(m_directory, error);
        if (m_created)
            m_mount = m_fs.mountNative("/", m_directory.string());
        if (m_mount)
            mugen::io::setVfs(&m_fs);
    }

    ~RenderLayerFixture()
    {
        if (m_mount)
        {
            mugen::io::setVfs(m_previous);
            m_fs.unmount(m_mount);
        }
        std::error_code error;
        if (m_created)
            std::filesystem::remove_all(m_directory, error);
    }

    bool ready() const { return m_mount != 0; }

    void write(const std::string& bytes)
    {
        std::ofstream file(m_directory / "fixture.layer", std::ios::binary | std::ios::trunc);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        file.close();
        REQUIRE(file.good());
    }

private:
    vfs::VirtualFileSystem* m_previous;
    vfs::VirtualFileSystem m_fs;
    std::filesystem::path m_directory;
    vfs::MountId m_mount = 0;
    bool m_created = false;
};

void checkEmptyResources(const mugen::LayerResourceList& resources)
{
    CHECK(resources.textures.empty());
    CHECK(resources.spriteFrames.empty());
    CHECK(resources.spines.empty());
    CHECK(resources.soundId == 0);
}
}  // namespace

TEST_SUITE("LayerDocument.Render")
{
TEST_CASE("Both runtime entries retain read parse and root failure defaults")
{
    using mugen::LayerRuntimeLoader;
    RenderLayerFixture fixture;
    REQUIRE(fixture.ready());
    CHECK(LayerRuntimeLoader::loadNode("/missing.layer") == nullptr);
    checkEmptyResources(LayerRuntimeLoader::collectResources("/missing.layer"));
    for (const std::string bytes : {"", "{", "7", "[]", "{}", "{\"root\":null}",
                                    "{\"root\":7}", "{\"root\":[]}", "{\"root\":{}} trailing"})
    {
        CAPTURE(bytes);
        fixture.write(bytes);
        CHECK(LayerRuntimeLoader::loadNode("/fixture.layer") == nullptr);
        checkEmptyResources(LayerRuntimeLoader::collectResources("/fixture.layer"));
    }
}

TEST_CASE("Both runtime entries accept empty roots and preserve valid child order")
{
    using mugen::LayerRuntimeLoader;
    ax::AutoreleasePool pool;
    RenderLayerFixture fixture;
    REQUIRE(fixture.ready());
    fixture.write(R"({"root":{}})");
    auto* empty = LayerRuntimeLoader::loadNode("/fixture.layer");
    REQUIRE(empty);
    CHECK(empty->getChildrenCount() == 0);
    CHECK(empty->getContentSize().width == 100.0f);
    CHECK(empty->getContentSize().height == 100.0f);
    checkEmptyResources(LayerRuntimeLoader::collectResources("/fixture.layer"));

    fixture.write(R"({"root":{"name":"authored-root","size":{"width":320,"height":180},"children":[
        null,{"type":"Object","name":"meta","object":{"properties":[{"key":"soundId","value":7.5}]}},
        {"type":"Node","name":"ground","position":{"x":12,"y":-4},"children":[
            {"type":"Node","name":"nested-first","position":{"x":12,"y":-4}},
            {"type":"Object","name":"hidden"},
            {"type":"Node","name":"nested-second"}]},
        {"type":"Node","name":"entity"}
    ]}})");
    auto* root = LayerRuntimeLoader::loadNode("/fixture.layer");
    REQUIRE(root);
    CHECK(root->getName() == "authored-root");
    CHECK(root->getContentSize().width == 320.0f);
    CHECK(root->getContentSize().height == 180.0f);
    REQUIRE(root->getChildrenCount() == 2);
    auto* ground = root->getChildren().at(0);
    CHECK(ground->getName() == "ground");
    CHECK(ground->getLocalZOrder() == 0);
    // 顶层挂到视差根时采用零偏移，普通嵌套节点保留编辑坐标。
    CHECK(ground->getPositionX() == 0.0f);
    CHECK(ground->getPositionY() == 0.0f);
    CHECK(root->getChildren().at(1)->getName() == "entity");
    CHECK(root->getChildren().at(1)->getLocalZOrder() == 1);
    REQUIRE(ground->getChildrenCount() == 2);
    CHECK(ground->getChildren().at(0)->getName() == "nested-first");
    CHECK(ground->getChildren().at(0)->getPositionX() == 12.0f);
    CHECK(ground->getChildren().at(0)->getPositionY() == -4.0f);
    CHECK(ground->getChildren().at(1)->getName() == "nested-second");
    const auto resources = LayerRuntimeLoader::collectResources("/fixture.layer");
    CHECK(resources.soundId == 8);
    CHECK(resources.textures.empty());
    CHECK(resources.spriteFrames.empty());
    CHECK(resources.spines.empty());
}

TEST_CASE("Resource traversal preserves depth first order duplicates and first metadata")
{
    RenderLayerFixture fixture;
    REQUIRE(fixture.ready());
    fixture.write(R"({"root":{"children":[
        {"type":"Object","name":"other","object":{"properties":[
            {"key":"kind","value":"meta"},{"key":"soundId","value":-2.5}]}},
        {"type":"Object","name":"meta","object":{"properties":[{"key":"soundId","value":99}]}},
        {"type":"Sprite","sprite":{"imagePath":"first.png"},"children":[
            {"type":"Sprite","sprite":{"imagePath":"nested.png"}},
            {"type":"Sprite","sprite":{"sourceType":"SpriteFrame","atlasPath":"nested.plist"}},
            {"type":"Spine","spine":{"jsonPath":"first.json","atlasPath":"first.atlas"}}]},
        {"type":"Sprite","sprite":{"imagePath":"first.png"}},
        {"type":"Sprite","sprite":{"sourceType":"SpriteFrame","atlasPath":"last.plist"}},
        {"type":"Spine","spine":{"jsonPath":"last.json","atlasPath":"last.atlas"}},
        {"type":"Spine","spine":{"jsonPath":"incomplete.json"}}
    ]}})");
    const auto resources = mugen::LayerRuntimeLoader::collectResources("/fixture.layer");
    CHECK(resources.soundId == -3);
    const std::vector<std::string> textures{"first.png", "nested.png", "first.png"};
    const std::vector<std::string> frames{"nested.plist", "last.plist"};
    const std::vector<std::pair<std::string, std::string>> spines{
        {"first.json", "first.atlas"}, {"last.json", "last.atlas"}};
    CHECK(resources.textures == textures);
    CHECK(resources.spriteFrames == frames);
    CHECK(resources.spines == spines);
}
}

#endif
