#include "doctest/doctest.h"
#include "mugen/render/battle/MapPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/core/io/FileUtils.h"
#    include "mugen/render/LayerRuntimeLoader.h"
#    include "vfs/VirtualFileSystem.h"

#    include <memory>
#    include <string>
#    include <string_view>
#    include <vector>

namespace
{
std::string_view stripSlash(std::string_view path)
{
    while (!path.empty() && path.front() == '/')
        path.remove_prefix(1);
    return path;
}

// 按层路径注入独立元数据读取失败，不改生产 VFS / LayerLoader。
// openOnce 的 READ 快路径遇到非 IS_DIR 错误会 resolve 再 open；
// 只失败一次全局 open 序号时慢路径会补开成功并发布。
class ScriptedMemoryBackend final : public vfs::MemoryBackend
{
public:
    void failAfterSuccessfulOpens(std::string_view path, int allowedSuccessfulOpens)
    {
        m_failRel                = std::string(stripSlash(path));
        m_allowedSuccessfulOpens = allowedSuccessfulOpens;
        m_successfulArmedOpens   = 0;
        m_injectedFailures       = 0;
    }
    void succeedFromNow()
    {
        m_openCount              = 0;
        m_failRel.clear();
        m_allowedSuccessfulOpens = 0;
        m_successfulArmedOpens   = 0;
        m_injectedFailures       = 0;
    }
    int openCount() const { return m_openCount; }
    int successfulArmedOpens() const { return m_successfulArmedOpens; }
    int injectedFailures() const { return m_injectedFailures; }

    std::unique_ptr<vfs::IFileStream> open(std::string_view rel, vfs::IFileStream::Mode mode,
                                           vfs::Error* err) override
    {
        ++m_openCount;
        if (!m_failRel.empty() && stripSlash(rel) == m_failRel &&
            m_successfulArmedOpens >= m_allowedSuccessfulOpens)
        {
            ++m_injectedFailures;
            vfs::setError(err, vfs::Error::IO_ERROR);
            return nullptr;
        }
        auto stream = vfs::MemoryBackend::open(rel, mode, err);
        if (stream && !m_failRel.empty() && stripSlash(rel) == m_failRel)
            ++m_successfulArmedOpens;
        return stream;
    }

private:
    int m_openCount              = 0;
    int m_allowedSuccessfulOpens = 0;
    int m_successfulArmedOpens   = 0;
    int m_injectedFailures       = 0;
    std::string m_failRel;
};

// 整表替换进程 VFS，避免回落到已装载的 Content。
class IsolatedMapVfs
{
public:
    IsolatedMapVfs() : m_previous(mugen::io::vfs())
    {
        m_backend = std::make_shared<ScriptedMemoryBackend>();
        m_mount   = m_fs.mount("/", m_backend);
        if (m_mount)
            mugen::io::setVfs(&m_fs);
    }

    ~IsolatedMapVfs()
    {
        if (m_mount)
        {
            mugen::io::setVfs(m_previous);
            m_fs.unmount(m_mount);
        }
    }

    bool ready() const { return m_mount != 0; }

    ScriptedMemoryBackend& backend() { return *m_backend; }

    void put(const std::string& path, std::string_view bytes)
    {
        REQUIRE(m_backend->addFile(stripSlash(path), bytes) == vfs::Error::OK);
    }

    void makeDirectory(const std::string& path)
    {
        REQUIRE(m_backend->createDir(stripSlash(path)) == vfs::Error::OK);
    }

private:
    vfs::VirtualFileSystem* m_previous = nullptr;
    vfs::VirtualFileSystem m_fs;
    std::shared_ptr<ScriptedMemoryBackend> m_backend;
    vfs::MountId m_mount = 0;
};

std::string layerJson(std::string_view name, int width, int height, bool entity)
{
    std::string json = "{\"root\":{\"name\":\"";
    json += name;
    json += "\",\"size\":{\"width\":";
    json += std::to_string(width);
    json += ",\"height\":";
    json += std::to_string(height);
    json += "}";
    if (entity)
        json += ",\"children\":[{\"type\":\"Node\",\"name\":\"entity\"}]";
    json += "}}";
    return json;
}

std::string layerJsonNoSize(std::string_view name)
{
    std::string json = "{\"root\":{\"name\":\"";
    json += name;
    json += "\",\"children\":[{\"type\":\"Node\",\"name\":\"entity\"}]}}";
    return json;
}

struct Published
{
    std::string key;
    ax::ParallaxNode* map     = nullptr;
    ax::Node* entity          = nullptr;
    mugen::VirtualCamera* camera = nullptr;
    ax::Vec2 worldPos;
    float worldScale          = 1.0f;
    ssize_t worldChildren     = 0;
};

ax::ParallaxNode* publishedMap(ax::Node& world)
{
    ax::ParallaxNode* map = nullptr;
    for (auto* child : world.getChildren())
    {
        auto* candidate = dynamic_cast<ax::ParallaxNode*>(child);
        if (!candidate)
            continue;
        REQUIRE(map == nullptr);
        map = candidate;
    }
    return map;
}

Published snapshot(const mugen::MapPresenter& presenter, ax::Node& world)
{
    Published published;
    published.key           = presenter.loadedKey();
    published.map           = publishedMap(world);
    published.camera        = presenter.camera();
    published.worldPos      = world.getPosition();
    published.worldScale    = world.getScale();
    published.worldChildren = world.getChildrenCount();
    if (published.map)
        published.entity = mugen::LayerRuntimeLoader::findLayer(*published.map, "entity");
    if (!published.key.empty())
    {
        REQUIRE(published.map);
        REQUIRE(published.entity);
        REQUIRE(published.camera);
        CHECK(&presenter.entityLayer() == published.entity);
        CHECK(presenter.layer("entity") == published.entity);
    }
    return published;
}

void checkUnpublished(const mugen::MapPresenter& presenter, ax::Node& world)
{
    CHECK(presenter.loadedKey().empty());
    CHECK(presenter.camera() == nullptr);
    CHECK(presenter.layer("entity") == nullptr);
    CHECK(presenter.layer("ground") == nullptr);
    CHECK(world.getChildrenCount() == 0);
    CHECK(publishedMap(world) == nullptr);
}

// loadNode 对该层路径只成功 open 一次（readFile 快路径）。随后 LayerLoader::load
// 的独立 readFile 必须让快路径与 resolve 补开都失败，readFile 才会返回 IO_ERROR。
void checkIndependentMetadataReadFailed(const ScriptedMemoryBackend& backend)
{
    CHECK(backend.successfulArmedOpens() == 1);
    CHECK(backend.injectedFailures() >= 2);
}

void checkSamePublished(const Published& before, const Published& after)
{
    CHECK(after.key == before.key);
    CHECK(after.map == before.map);
    CHECK(after.entity == before.entity);
    CHECK(after.camera == before.camera);
    CHECK(after.worldPos.equals(before.worldPos));
    CHECK(after.worldScale == before.worldScale);
    CHECK(after.worldChildren == before.worldChildren);
}

// 析构记录不持有节点。releases 必须在 AutoreleasePool 之前声明，
// 否则 REQUIRE 中止时池排空会写入已销毁的 vector。断言必须在池排空之后。
class ReleaseObserver final : public ax::Object
{
public:
    ReleaseObserver(std::vector<std::string>& releases, std::string name)
        : m_releases(releases), m_name(std::move(name))
    {}
    ~ReleaseObserver() override { m_releases.push_back(m_name); }

private:
    std::vector<std::string>& m_releases;
    std::string m_name;
};

void observeRelease(ax::Node& node, std::vector<std::string>& releases, const std::string& name)
{
    auto* observer = new ReleaseObserver(releases, name);
    node.setUserObject(observer);
    observer->release();
}
}  // namespace

TEST_SUITE("MapPresenter.Publication")
{
TEST_CASE("initial IO parse root and entity failures leave the presenter unpublished")
{
    ax::AutoreleasePool pool;
    IsolatedMapVfs vfs;
    REQUIRE(vfs.ready());
    auto* world = ax::Node::create();
    mugen::MapPresenter presenter(*world);
    checkUnpublished(presenter, *world);

    {
        ax::AutoreleasePool inner;
        presenter.load("/missing.layer");
    }
    checkUnpublished(presenter, *world);

    vfs.put("/empty.layer", "");
    {
        ax::AutoreleasePool inner;
        presenter.load("/empty.layer");
    }
    checkUnpublished(presenter, *world);

    vfs.makeDirectory("/directory.layer");
    {
        ax::AutoreleasePool inner;
        presenter.load("/directory.layer");
    }
    checkUnpublished(presenter, *world);

    vfs.put("/bad.layer", "{");
    {
        ax::AutoreleasePool inner;
        presenter.load("/bad.layer");
    }
    checkUnpublished(presenter, *world);

    vfs.put("/root.layer", "{\"root\":[]}");
    {
        ax::AutoreleasePool inner;
        presenter.load("/root.layer");
    }
    checkUnpublished(presenter, *world);

    vfs.put("/no-entity.layer", layerJson("no-entity", 64, 48, false));
    {
        ax::AutoreleasePool inner;
        presenter.load("/no-entity.layer");
    }
    checkUnpublished(presenter, *world);
}

TEST_CASE("second metadata read failure after node construction stays unpublished and retries")
{
    ax::AutoreleasePool pool;
    IsolatedMapVfs vfs;
    REQUIRE(vfs.ready());
    auto* world = ax::Node::create();
    mugen::MapPresenter presenter(*world);
    vfs.put("/retry.layer", layerJson("retry", 220, 140, true));
    vfs.backend().succeedFromNow();
    vfs.backend().failAfterSuccessfulOpens("/retry.layer", 1);
    {
        ax::AutoreleasePool inner;
        presenter.load("/retry.layer");
    }
    checkIndependentMetadataReadFailed(vfs.backend());
    checkUnpublished(presenter, *world);

    vfs.backend().succeedFromNow();
    {
        ax::AutoreleasePool inner;
        presenter.load("/retry.layer");
    }
    const auto published = snapshot(presenter, *world);
    CHECK(published.key == "/retry.layer");
    CHECK(published.map->getName() == "retry");
}

TEST_CASE("repaired same-key retry publishes after IO parse root and entity failures")
{
    ax::AutoreleasePool pool;
    IsolatedMapVfs vfs;
    REQUIRE(vfs.ready());
    auto* world = ax::Node::create();
    mugen::MapPresenter presenter(*world);

    {
        ax::AutoreleasePool inner;
        presenter.load("/repaired.layer");
    }
    checkUnpublished(presenter, *world);
    vfs.put("/repaired.layer", "{");
    {
        ax::AutoreleasePool inner;
        presenter.load("/repaired.layer");
    }
    checkUnpublished(presenter, *world);
    vfs.put("/repaired.layer", "{\"root\":[]}");
    {
        ax::AutoreleasePool inner;
        presenter.load("/repaired.layer");
    }
    checkUnpublished(presenter, *world);
    vfs.put("/repaired.layer", layerJson("broken-entity", 16, 16, false));
    {
        ax::AutoreleasePool inner;
        presenter.load("/repaired.layer");
    }
    checkUnpublished(presenter, *world);

    vfs.put("/repaired.layer", layerJson("repaired", 96, 64, true));
    {
        ax::AutoreleasePool inner;
        presenter.load("/repaired.layer");
    }
    const auto published = snapshot(presenter, *world);
    CHECK(published.key == "/repaired.layer");
    CHECK(published.map->getName() == "repaired");
}

TEST_CASE("successful publication is a same-key no-op and empty key clears")
{
    std::vector<std::string> releases;
    ax::AutoreleasePool pool;
    IsolatedMapVfs vfs;
    REQUIRE(vfs.ready());
    auto* world = ax::Node::create();
    mugen::MapPresenter presenter(*world);
    vfs.put("/keep.layer", layerJson("keep", 320, 180, true));
    {
        ax::AutoreleasePool inner;
        presenter.load("/keep.layer");
    }
    world->setPosition(12.0f, 34.0f);
    world->setScale(2.5f);
    const auto first = snapshot(presenter, *world);
    observeRelease(*first.map, releases, "keep");

    {
        ax::AutoreleasePool inner;
        presenter.load("/keep.layer");
    }
    checkSamePublished(first, snapshot(presenter, *world));
    CHECK(releases.empty());

    {
        ax::AutoreleasePool inner;
        presenter.load("");
    }
    REQUIRE(releases == std::vector<std::string>{"keep"});
    checkUnpublished(presenter, *world);
    CHECK(world->getPosition().equals(ax::Vec2(12.0f, 34.0f)));
    CHECK(world->getScale() == 2.5f);

    {
        ax::AutoreleasePool inner;
        presenter.load("");
    }
    checkUnpublished(presenter, *world);
}

TEST_CASE("failed replacement retains map key entity camera and world transform")
{
    std::vector<std::string> releases;
    ax::AutoreleasePool pool;
    IsolatedMapVfs vfs;
    REQUIRE(vfs.ready());
    auto* world = ax::Node::create();
    mugen::MapPresenter presenter(*world);
    vfs.put("/keep.layer", layerJson("keep", 320, 180, true));
    {
        ax::AutoreleasePool inner;
        presenter.load("/keep.layer");
    }
    world->setPosition(-8.0f, 19.0f);
    world->setScale(1.5f);
    const auto published = snapshot(presenter, *world);
    observeRelease(*published.map, releases, "keep");

    const auto tryRetain = [&](const std::string& key) {
        ax::AutoreleasePool inner;
        presenter.load(key);
        checkSamePublished(published, snapshot(presenter, *world));
        CHECK(releases.empty());
    };

    tryRetain("/missing.layer");
    vfs.put("/empty.layer", "");
    tryRetain("/empty.layer");
    vfs.put("/bad.layer", "{");
    tryRetain("/bad.layer");
    vfs.put("/root.layer", "{\"root\":[]}");
    tryRetain("/root.layer");
    vfs.put("/no-entity.layer", layerJson("no-entity", 40, 40, false));
    tryRetain("/no-entity.layer");

    vfs.put("/next.layer", layerJson("next", 200, 120, true));
    vfs.backend().succeedFromNow();
    vfs.backend().failAfterSuccessfulOpens("/next.layer", 1);
    tryRetain("/next.layer");
    checkIndependentMetadataReadFailed(vfs.backend());

    vfs.backend().succeedFromNow();
    vfs.put("/next.layer", layerJson("next", 200, 120, true));
    {
        ax::AutoreleasePool inner;
        presenter.load("/next.layer");
    }
    REQUIRE(releases == std::vector<std::string>{"keep"});
    const auto replaced = snapshot(presenter, *world);
    CHECK(replaced.key == "/next.layer");
    CHECK(replaced.map != published.map);
    CHECK(replaced.entity != published.entity);
    CHECK(replaced.camera != published.camera);
    CHECK(replaced.map->getName() == "next");
}

TEST_CASE("successful replacement disposes the previous published map")
{
    std::vector<std::string> releases;
    ax::AutoreleasePool pool;
    IsolatedMapVfs vfs;
    REQUIRE(vfs.ready());
    auto* world = ax::Node::create();
    mugen::MapPresenter presenter(*world);
    vfs.put("/first.layer", layerJson("first", 111, 77, true));
    {
        ax::AutoreleasePool inner;
        presenter.load("/first.layer");
    }
    auto* first = publishedMap(*world);
    REQUIRE(first);
    observeRelease(*first, releases, "first");
    const auto* firstCamera = presenter.camera();
    const auto* firstEntity = &presenter.entityLayer();

    vfs.put("/second.layer", layerJson("second", 222, 88, true));
    {
        ax::AutoreleasePool inner;
        presenter.load("/second.layer");
    }
    REQUIRE(releases == std::vector<std::string>{"first"});
    const auto replaced = snapshot(presenter, *world);
    CHECK(replaced.key == "/second.layer");
    CHECK(replaced.map != first);
    CHECK(replaced.entity != firstEntity);
    CHECK(replaced.camera != firstCamera);
    CHECK(replaced.map->getName() == "second");
    CHECK(world->getChildrenCount() == 1);
}

TEST_CASE("successful nonpositive dimensions publish a zero-size map")
{
    ax::AutoreleasePool pool;
    IsolatedMapVfs vfs;
    REQUIRE(vfs.ready());
    auto* world = ax::Node::create();
    mugen::MapPresenter presenter(*world);

    vfs.put("/zero.layer", layerJson("zero", 0, 10, true));
    {
        ax::AutoreleasePool inner;
        presenter.load("/zero.layer");
    }
    auto published = snapshot(presenter, *world);
    CHECK(published.key == "/zero.layer");
    CHECK(published.map->getName() == "zero");

    vfs.put("/negative.layer", layerJson("negative", -4, 20, true));
    {
        ax::AutoreleasePool inner;
        presenter.load("/negative.layer");
    }
    published = snapshot(presenter, *world);
    CHECK(published.key == "/negative.layer");
    CHECK(published.map->getName() == "negative");

    vfs.put("/nosize.layer", layerJsonNoSize("nosize"));
    {
        ax::AutoreleasePool inner;
        presenter.load("/nosize.layer");
    }
    published = snapshot(presenter, *world);
    CHECK(published.key == "/nosize.layer");
    CHECK(published.map->getName() == "nosize");
    CHECK(published.camera != nullptr);
}
}

#endif
