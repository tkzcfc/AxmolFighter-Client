#include "doctest.h"
#include "mugen/render/spine/Spine34AtlasLoader.h"
#include "spine_3_4/AtlasAttachmentLoader.h"
#include "spine_3_4/spine.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace
{
int textureCreations = 0;
int fileReads = 0;

// 直接生成 3.4 reader 所需的小型二进制，覆盖 attachment 后的 skin/event/animation 数据。
class BinaryFixture
{
public:
    explicit BinaryFixture(const char* parent)
    {
        text("fixture-hash"); text("3.4.02");
        floats({32, 16}); byte(1); text("images/");
        varint(1); text("root");
        floats({0, 0, 0, 1, 1, 0, 0, 0}); byte(1); byte(1); color();
        varint(1); text("slot"); varint(0); color(); text("child"); varint(0);
        varint(0); varint(0); varint(0); // IK / transform / path constraints.
        varint(1); varint(0); varint(5); // Default skin: one slot, five attachments.
        region("region", "region-path");
        text("mesh"); text(nullptr); byte(SP_ATTACHMENT_MESH); text("mesh-path"); color();
        varint(3); floats({0, 0, 1, 0, 0, 1});
        varint(3); shortValue(0); shortValue(1); shortValue(2);
        byte(0); floats({0, 0, 8, 0, 0, 8}); varint(3);
        varint(3); shortValue(0); shortValue(1); shortValue(2); floats({8, 8});
        text("child"); text(nullptr); byte(SP_ATTACHMENT_LINKED_MESH); text("child-path"); color();
        text(nullptr); text(parent); byte(1); floats({8, 8});
        region("tail", "tail-path");
        text("bounds"); text(nullptr); byte(SP_ATTACHMENT_BOUNDING_BOX);
        varint(3); byte(0); floats({0, 0, 1, 0, 0, 1}); color();
        varint(1); text("alternate"); varint(1); varint(0); varint(1);
        region("alternate-region", "alternate-path");
        varint(1); text("after-skins"); varint(34); floats({2.5f}); text("event-marker");
        varint(2); text("after-attachments");
        varint(1); varint(0); varint(1); byte(0); varint(2); // Slot attachment timeline.
        floats({0}); text("child"); floats({1}); text("tail");
        varint(1); varint(0); varint(1); byte(1); varint(1); floats({1, 3, 4});
        varint(0); varint(0); varint(0); // Constraint timelines.
        varint(1); varint(0); varint(1); varint(0); varint(2); // Default skin deform timelines.
        for (const char* name : {"mesh", "child"})
        {
            text(name); varint(1); floats({0.5f}); varint(2); varint(0); floats({1, 2});
        }
        varint(0); // Draw order.
        varint(1); floats({1}); varint(0); varint(34); floats({2.5f}); byte(0);
        text("last-animation");
        for (int i = 0; i < 8; ++i) varint(0);
    }

    const std::vector<unsigned char>& bytes() const { return m_bytes; }

private:
    void byte(unsigned char value) { m_bytes.push_back(value); }
    void varint(unsigned int value)
    {
        while (value >= 128) { byte(static_cast<unsigned char>(value | 128)); value >>= 7; }
        byte(static_cast<unsigned char>(value));
    }
    void shortValue(unsigned short value) { byte(value >> 8); byte(value & 255); }
    void text(const char* value)
    {
        if (!value) { varint(0); return; }
        varint(static_cast<unsigned int>(std::strlen(value)) + 1);
        while (*value) byte(static_cast<unsigned char>(*value++));
    }
    void floats(std::initializer_list<float> values)
    {
        for (float value : values)
        {
            auto bits = std::bit_cast<std::uint32_t>(value);
            byte(bits >> 24); byte((bits >> 16) & 255); byte((bits >> 8) & 255); byte(bits & 255);
        }
    }
    void color() { for (int i = 0; i < 4; ++i) byte(255); }
    void region(const char* name, const char* path)
    {
        text(name); text(nullptr); byte(SP_ATTACHMENT_REGION); text(path);
        floats({15, 2, 3, 1, 1, 16, 8}); color();
    }
    std::vector<unsigned char> m_bytes; // 独立拥有 fixture 字节。
};

std::string jsonFixture(const char* parent)
{
    std::string json = R"({
        "skeleton":{"hash":"fixture-hash","spine":"3.4.02","width":32,"height":16},
        "bones":[{"name":"root"}],
        "slots":[{"name":"slot","bone":"root","attachment":"child"}],
        "skins":{
            "default":{"slot":{
                "region":{"path":"region-path","x":2,"y":3,"rotation":15,"width":16,"height":8},
                "mesh":{"type":"mesh","path":"mesh-path","uvs":[0,0,1,0,0,1],
                    "triangles":[0,1,2],"vertices":[0,0,8,0,0,8],"hull":3,"edges":[0,1,2],"width":8,"height":8},
                "child":{"type":"linkedmesh","path":"child-path","parent":"PARENT","deform":true},
                "tail":{"path":"tail-path","width":16,"height":8},
                "bounds":{"type":"boundingbox","vertexCount":3,"vertices":[0,0,1,0,0,1]}
            }},
            "alternate":{"slot":{"alternate-region":{"path":"alternate-path","width":16,"height":8}}}
        },
        "events":{"after-skins":{"int":17,"float":2.5,"string":"event-marker"}},
        "animations":{
            "after-attachments":{
                "slots":{"slot":{"attachment":[{"time":0,"name":"child"},{"time":1,"name":"tail"}]}},
                "bones":{"root":{"translate":[{"time":1,"x":3,"y":4}]}},
                "deform":{"default":{"slot":{
                    "mesh":[{"time":0.5,"vertices":[1,2]}],
                    "child":[{"time":0.5,"vertices":[1,2]}]
                }}},
                "events":[{"time":1,"name":"after-skins"}]
            },
            "last-animation":{}
        }
    })";
    json.replace(json.find("PARENT"), 6, parent);
    return json;
}

// 每个路径独立可缺失，tail 始终可用以检测二进制 reader 是否完整消费前面的数据。
std::string atlasFixture(std::string_view missing)
{
    std::string atlas = "fixture.png\nsize: 64,64\nformat: RGBA8888\nfilter: Linear,Linear\nrepeat: none\n";
    for (const char* path : {"region-path", "mesh-path", "child-path", "tail-path", "alternate-path"})
    {
        if (missing == path || (missing == "all" && std::string_view(path) != "tail-path")) continue;
        atlas += path;
        atlas += "\n  rotate: false\n  xy: 4,8\n  size: 16,8\n  orig: 20,12\n  offset: 2,1\n  index: -1\n";
    }
    return atlas;
}

// 与正式后台解析使用同一个 loader；原生 reader 和 atlas 均未经修改。
class ParsedSkeleton
{
public:
    ParsedSkeleton(bool binary, std::string_view missing, bool safe = true, const char* parent = "mesh")
    {
        auto atlasText = atlasFixture(missing);
        m_atlas = spAtlas_create(atlasText.c_str(), static_cast<int>(atlasText.size()), "", nullptr, 0);
        m_loader = safe ? mugen::createSpine34AtlasLoader(m_atlas, source(binary))
                        : reinterpret_cast<spAttachmentLoader*>(spAtlasAttachmentLoader_create(m_atlas));
        if (binary)
        {
            BinaryFixture fixture(parent);
            auto* reader = spSkeletonBinary_createWithLoader(m_loader);
            m_data = spSkeletonBinary_readSkeletonData(reader, fixture.bytes().data(), static_cast<int>(fixture.bytes().size()));
            m_error = reader->error ? reader->error : "";
            spSkeletonBinary_dispose(reader);
        }
        else
        {
            auto json = jsonFixture(parent);
            auto* reader = spSkeletonJson_createWithLoader(m_loader);
            m_data = spSkeletonJson_readSkeletonData(reader, json.c_str());
            m_error = reader->error ? reader->error : "";
            spSkeletonJson_dispose(reader);
        }
    }
    ~ParsedSkeleton()
    {
        if (m_data) spSkeletonData_dispose(m_data);
        spAttachmentLoader_dispose(m_loader);
        spAtlas_dispose(m_atlas);
    }
    ParsedSkeleton(const ParsedSkeleton&) = delete;
    ParsedSkeleton& operator=(const ParsedSkeleton&) = delete;
    static const char* source(bool binary) { return binary ? "fixtures/missing.skel" : "fixtures/missing.json"; }
    spSkeletonData* data() const { return m_data; }
    const std::string& error() const { return m_error; }
    const mugen::Spine34MissingRegion* missing() const { return mugen::spine34MissingRegions(m_loader); }

private:
    spAtlas* m_atlas = nullptr;                  // 先释放 skeleton 和 loader，再释放 atlas。
    spAttachmentLoader* m_loader = nullptr;    // 解析器不接管外部 loader。
    spSkeletonData* m_data = nullptr;           // 原生结果，由本 fixture 释放。
    std::string m_error;                       // reader 销毁前保留错误。
};

void checkCompleteSkeleton(spSkeletonData* data)
{
    REQUIRE(data != nullptr);
    REQUIRE(data->skinsCount == 2);
    REQUIRE(data->eventsCount == 1);
    CHECK(std::string_view(data->events[0]->name) == "after-skins");
    CHECK(data->events[0]->intValue == 17);
    CHECK(std::string_view(data->events[0]->stringValue) == "event-marker");
    REQUIRE(data->animationsCount == 2);
    auto* animation = spSkeletonData_findAnimation(data, "after-attachments");
    REQUIRE(animation != nullptr);
    CHECK(animation->duration == doctest::Approx(1));
    CHECK(animation->timelinesCount == 5);
    CHECK(spSkeletonData_findAnimation(data, "last-animation") != nullptr);
    REQUIRE(spSkin_getAttachment(data->defaultSkin, 0, "tail") != nullptr);
    auto* bounds = reinterpret_cast<spBoundingBoxAttachment*>(spSkin_getAttachment(data->defaultSkin, 0, "bounds"));
    REQUIRE(bounds != nullptr);
    CHECK(bounds->super.worldVerticesLength == 6);

    auto* parent = reinterpret_cast<spMeshAttachment*>(spSkin_getAttachment(data->defaultSkin, 0, "mesh"));
    auto* child = reinterpret_cast<spMeshAttachment*>(spSkin_getAttachment(data->defaultSkin, 0, "child"));
    REQUIRE(parent != nullptr);
    REQUIRE(child != nullptr);
    CHECK(child->parentMesh == parent);
    CHECK(child->inheritDeform == 1);
    CHECK(child->super.vertices == parent->super.vertices);
    CHECK(child->regionUVs == parent->regionUVs);
    CHECK(child->triangles == parent->triangles);
    CHECK(child->super.worldVerticesLength == 6);
    int deforms = 0;
    for (int i = 0; i < animation->timelinesCount; ++i)
    {
        auto* timeline = animation->timelines[i];
        if (timeline->type != SP_TIMELINE_DEFORM) continue;
        auto* deform = reinterpret_cast<spDeformTimeline*>(timeline);
        CHECK((deform->attachment == reinterpret_cast<spAttachment*>(parent) ||
               deform->attachment == reinterpret_cast<spAttachment*>(child)));
        CHECK(deform->frameVerticesCount == 6);
        ++deforms;
    }
    CHECK(deforms == 2);
    auto* skeleton = spSkeleton_create(data);
    spAnimation_apply(animation, skeleton, -1, 0.75f, 0, nullptr, nullptr);
    CHECK(skeleton->slots[0]->attachment == reinterpret_cast<spAttachment*>(child));
    REQUIRE(skeleton->slots[0]->attachmentVerticesCount == 6);
    CHECK(skeleton->slots[0]->attachmentVertices[0] == doctest::Approx(1));
    CHECK(skeleton->slots[0]->attachmentVertices[1] == doctest::Approx(2));
    spAnimation_apply(animation, skeleton, 0.75f, 1, 0, nullptr, nullptr);
    CHECK(std::string_view(skeleton->slots[0]->attachment->name) == "tail");
    CHECK(skeleton->bones[0]->x == doctest::Approx(3));
    CHECK(skeleton->bones[0]->y == doctest::Approx(4));
    spSkeleton_dispose(skeleton);
}

template <typename T>
void checkArray(const T* actual, const T* expected, int count)
{
    for (int i = 0; i < count; ++i) CHECK(actual[i] == expected[i]);
}

}  // namespace

// 原生运行时链接钩子：fixture 不读取文件，也不创建 GPU 资源。
extern "C" void _spAtlasPage_createTexture(spAtlasPage*, const char*) { ++textureCreations; }
extern "C" void _spAtlasPage_disposeTexture(spAtlasPage*) {}
extern "C" char* _spUtil_readFile(const char*, int* length) { ++fileReads; *length = 0; return nullptr; }

TEST_CASE("Spine 3.4 missing atlas regions preserve binary and JSON attachments and animation references")
{
    for (bool binary : {true, false})
    {
        for (const char* missingPath : {"region-path", "mesh-path", "child-path", "alternate-path", "all"})
        {
            INFO("binary=", binary, " missing=", missingPath);
            ParsedSkeleton parsed(binary, missingPath);
            REQUIRE_MESSAGE(parsed.data() != nullptr, parsed.error());
            CHECK(parsed.error().empty());
            checkCompleteSkeleton(parsed.data());
            if (std::string_view(missingPath) == "child-path")
            {
                auto* parent = reinterpret_cast<spMeshAttachment*>(
                    spSkin_getAttachment(parsed.data()->defaultSkin, 0, "mesh"));
                CHECK(parent->rendererObject != nullptr);
            }
            auto* skeleton = spSkeleton_create(parsed.data());
            skeleton->x = 11;
            skeleton->y = -7;
            skeleton->bones[0]->rotation = 25;
            skeleton->bones[0]->scaleX = 1.5f;
            skeleton->bones[0]->scaleY = 0.5f;
            spSkeleton_updateWorldTransform(skeleton);
            std::array<bool, 4> seen{};
            int count = 0;
            for (auto* missing = parsed.missing(); missing; missing = missing->next)
            {
                CHECK(std::string_view(missing->skeletonFile) == ParsedSkeleton::source(binary));
                std::string_view path(missing->path);
                CHECK((path == missingPath || std::string_view(missingPath) == "all"));
                int index = path == "region-path" ? 0 : path == "mesh-path" ? 1 : path == "child-path" ? 2 : 3;
                CHECK_FALSE(seen[index]);
                seen[index] = true;
                const char* names[] = {"region", "mesh", "child", "alternate-region"};
                const char* paths[] = {"region-path", "mesh-path", "child-path", "alternate-path"};
                const char* types[] = {"REGION", "MESH", "LINKED_MESH", "REGION"};
                CHECK(path == paths[index]);
                CHECK(std::string_view(missing->attachment) == names[index]);
                CHECK(std::string_view(missing->type) == types[index]);
                CHECK(std::string_view(missing->skin) == (index == 3 ? "alternate" : "default"));
                auto* skin = spSkeletonData_findSkin(parsed.data(), missing->skin);
                auto* attachment = spSkin_getAttachment(skin, 0, missing->attachment);
                REQUIRE(attachment != nullptr);
                std::array<float, 8> worldVertices{};
                int worldVerticesLength = 8;
                spSlot_setAttachment(skeleton->slots[0], attachment);
                if (attachment->type == SP_ATTACHMENT_REGION)
                {
                    auto* region = reinterpret_cast<spRegionAttachment*>(attachment);
                    CHECK(region->rendererObject == nullptr);
                    CHECK(region->regionOriginalWidth > 0);
                    CHECK(region->regionOriginalHeight > 0);
                    for (float value : region->offset) CHECK(std::isfinite(value));
                    for (float value : region->uvs) CHECK(std::isfinite(value));
                    spRegionAttachment_computeWorldVertices(region, skeleton->slots[0]->bone, worldVertices.data());
                }
                else
                {
                    auto* mesh = reinterpret_cast<spMeshAttachment*>(attachment);
                    CHECK(mesh->rendererObject == nullptr);
                    worldVerticesLength = mesh->super.worldVerticesLength;
                    REQUIRE(worldVerticesLength == 6);
                    for (int i = 0; i < mesh->super.verticesCount; ++i)
                        CHECK(std::isfinite(mesh->super.vertices[i]));
                    for (int i = 0; i < worldVerticesLength; ++i)
                        CHECK(std::isfinite(mesh->uvs[i]));
                    spMeshAttachment_computeWorldVertices(mesh, skeleton->slots[0], worldVertices.data());
                }
                for (int i = 0; i < worldVerticesLength; ++i)
                    CHECK(std::isfinite(worldVertices[i]));
                ++count;
            }
            spSkeleton_dispose(skeleton);
            CHECK(count == (std::string_view(missingPath) == "all" ? 4 : 1));
        }
    }
    CHECK(textureCreations == 0);
    CHECK(fileReads == 0);
}

TEST_CASE("Spine 3.4 valid atlas matches the stock loader without diagnostics")
{
    for (bool binary : {true, false})
    {
        INFO("binary=", binary);
        ParsedSkeleton safe(binary, "");
        ParsedSkeleton stock(binary, "", false);
        REQUIRE_MESSAGE(safe.data() != nullptr, safe.error());
        REQUIRE_MESSAGE(stock.data() != nullptr, stock.error());
        CHECK(safe.missing() == nullptr);
        checkCompleteSkeleton(safe.data());
        for (const char* name : {"region", "tail"})
        {
            auto* actual = reinterpret_cast<spRegionAttachment*>(spSkin_getAttachment(safe.data()->defaultSkin, 0, name));
            auto* expected = reinterpret_cast<spRegionAttachment*>(spSkin_getAttachment(stock.data()->defaultSkin, 0, name));
            REQUIRE(actual->rendererObject != nullptr);
            checkArray(actual->uvs, expected->uvs, 8);
            checkArray(actual->offset, expected->offset, 8);
        }
        for (const char* name : {"mesh", "child"})
        {
            auto* actual = reinterpret_cast<spMeshAttachment*>(spSkin_getAttachment(safe.data()->defaultSkin, 0, name));
            auto* expected = reinterpret_cast<spMeshAttachment*>(spSkin_getAttachment(stock.data()->defaultSkin, 0, name));
            REQUIRE(actual->rendererObject != nullptr);
            CHECK(actual->super.worldVerticesLength == expected->super.worldVerticesLength);
            checkArray(actual->uvs, expected->uvs, actual->super.worldVerticesLength);
            checkArray(actual->super.vertices, expected->super.vertices, actual->super.verticesCount);
            checkArray(actual->triangles, expected->triangles, actual->trianglesCount);
        }
    }
}

TEST_CASE("Spine 3.4 missing atlas protection preserves invalid linked parent errors")
{
    for (bool binary : {true, false})
    {
        INFO("binary=", binary);
        ParsedSkeleton parsed(binary, "child-path", true, "unknown-parent");
        CHECK(parsed.data() == nullptr);
        CHECK(parsed.error().find("Parent mesh not found: unknown-parent") != std::string::npos);
        REQUIRE(parsed.missing() != nullptr);
        CHECK(std::string_view(parsed.missing()->type) == "LINKED_MESH");
        CHECK(parsed.missing()->next == nullptr);
    }
}
