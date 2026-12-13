#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedAvatarAssetOverride.h"
#include "mugen/core/serialize/BinaryArchive.h"

#include <type_traits>
#include <utility>

namespace
{
using namespace mugen;

// 原缓存反射字段的独立对照；不包含运行时加载标记或绑定索引。
struct OriginalAvatarFields
{
    std::map<std::string, AniData> aniDatas;
    std::map<std::string, CombatTimeline> combatTimelines;
    std::map<std::string, MotionMap> motionMaps;
    MG_REFLECT(OriginalAvatarFields, aniDatas, combatTimelines, motionMaps)
};

// 倒序插入不同非空值，覆盖三个有序映射和动作定义中的顺序。
AvatarAssetArchive fixture()
{
    AvatarAssetArchive archive;
    for (const std::string key : {"z", "a"})
    {
        AniData ani;
        ani.sourcePath = "/source/" + key + ".ani";
        AniFrame frame;
        frame.imagePath = "/image/" + key + ".png";
        frame.delay = key == "a" ? 17 : 29;
        frame.offsetX = Fixed::fromInt(3);
        ani.frames.push_back(frame);
        archive.aniDatas["/" + key + ".ani"] = ani;

        CombatTimeline timeline;
        timeline.duration = key == "a" ? 33 : 47;
        timeline.sourcePath = "/source/" + key + ".box";
        CombatKey box;
        box.hasBox = true;
        box.box.pos = {1, 2, 3};
        box.box.size = {4, 5, 6};
        timeline.tracks.push_back({"damage", CombatTrackKind::Damage, {box}});
        timeline.events.push_back({12, "marker", key});
        archive.combatTimelines["/" + key + ".box"] = timeline;

        MotionMap map;
        map.sourcePath = "/source/" + key + ".motion";
        map.defs.push_back({"audit", {{"first", MotionEntryType::kSpine, "0", "/a.box"},
                                      {"second", MotionEntryType::kAni, "/z.ani", "/z.box"}}});
        map.defs.push_back({"other", {{"only", MotionEntryType::kSpine, "1", "/z.box"}}});
        archive.motionMaps["/" + key + ".motion"] = map;
    }
    return archive;
}

// 包含完整头部，必须 finish 后才读取有效长度。
template <class Archive>
std::vector<uint8_t> bytes(const Archive& archive)
{
    ByteBuffer buffer;
    for (uint8_t byte : kAvatarMagic)
        buffer.writeByte(byte);
    buffer.writeUint32(kAvatarVersion);
    buffer.writeUint64(reflect::schemaHash<Archive>());
    BinaryWriter writer(buffer);
    writer.write(archive);
    writer.finish();
    return {buffer.data(), buffer.data() + buffer.len()};
}

// 文件仅落在测试 VFS 的可写目录，不修改素材。
bool write(const std::vector<uint8_t>& data)
{
    return io::vfs()->writeFile("/user/avatar-archive-fixture.bin", data.data(), data.size()) == vfs::Error::OK;
}
}

TEST_CASE("Avatar archive preserves original schema header and ordered nonempty payload")
{
    const auto archive = fixture();
    OriginalAvatarFields original{archive.aniDatas, archive.combatTimelines, archive.motionMaps};
    CHECK(avatarSchemaHash() == reflect::schemaHash<OriginalAvatarFields>());
    CHECK(bytes(archive) == bytes(original));
    CHECK(archive.aniDatas.begin()->first == "/a.ani");
    CHECK(archive.combatTimelines.begin()->first == "/a.box");
    CHECK(archive.motionMaps.begin()->first == "/a.motion");
    static_assert(!reflect::isReflected<AvatarAssetCache>);
    static_assert(std::is_same_v<decltype(std::declval<AvatarAssetCache&>().getAniData("")), const AniData*>);
    static_assert(std::is_same_v<decltype(std::declval<AvatarAssetCache&>().getCombatTimeline("")), const CombatTimeline*>);
    static_assert(std::is_same_v<decltype(std::declval<AvatarAssetCache&>().getMotionMap("")), const MotionMap*>);
}

TEST_CASE("Avatar cache cross reads original fields and binds owned timeline sampling")
{
    REQUIRE(test::ensureContentVfs());
    const auto archive = fixture();
    OriginalAvatarFields original{archive.aniDatas, archive.combatTimelines, archive.motionMaps};
    REQUIRE(write(bytes(original)));
    AvatarAssetCache cache;
    REQUIRE(cache.load("/user/avatar-archive-fixture.bin"));
    CHECK(cache.isLoaded());
    REQUIRE(cache.getAniData("/a.ani"));
    CHECK(cache.getAniData("/a.ani")->totalDurationMs() == 17);
    CHECK(cache.getAniData("/a.ani")->sourcePath == "/source/a.ani");
    REQUIRE(cache.getMotionMap("/a.motion"));
    const auto* motion = cache.getMotionMap("/a.motion")->findMotion("audit");
    REQUIRE(motion);
    REQUIRE(motion->clips.size() == 2);
    CHECK(motion->clips[0].timeline == cache.getCombatTimeline("/a.box"));
    CHECK(motion->clips[1].timeline == cache.getCombatTimeline("/z.box"));
    CHECK(motion->durationMs() == 80);
    int local = -1;
    CHECK(motion->clipAt(34, &local) == &motion->clips[1]);
    CHECK(local == 1);
    std::vector<const DamageBox*> attack, damage;
    motion->boxesAt(10, attack, damage);
    CHECK(attack.empty());
    REQUIRE(damage.size() == 1);
    CHECK(damage[0]->pos.x == 1);
    CHECK(damage[0]->size.z == 6);
    std::vector<const CombatEvent*> events;
    motion->eventsBetween(0, 80, events);
    REQUIRE(events.size() == 2);
    CHECK(events[0]->value == "a");
    CHECK(events[1]->value == "z");
    CHECK_FALSE(cache.getMotionMap("a.motion"));
}

TEST_CASE("Avatar cache rejected reload empties every archive map")
{
    REQUIRE(test::ensureContentVfs());
    AvatarAssetCache cache;
    for (int failure = 0; failure != 5; ++failure)
    {
        REQUIRE(write(bytes(fixture())));
        REQUIRE(cache.load("/user/avatar-archive-fixture.bin"));
        auto invalid = fixture();
        auto data = bytes(invalid);
        if (failure == 0)
            data[0] = 0;
        if (failure == 1)
            data[15] ^= 1;
        if (failure == 2)
            data.resize(17);
        if (failure == 3)
        {
            invalid.motionMaps.at("/z.motion").defs[0].entries[0].boxPath = "/absent.box";
            data = bytes(invalid);
        }
        REQUIRE(write(data));
        CHECK_FALSE(cache.load(failure == 4 ? "/user/absent-avatar-archive-fixture.bin" :
                                            "/user/avatar-archive-fixture.bin"));
        CHECK_FALSE(cache.isLoaded());
        CHECK(test::ScopedAvatarAssetOverride::isEmpty(cache));
    }
}

TEST_CASE("Scoped avatar override restores existing node and fixture owned binding")
{
    AvatarAssetCache cache;
    CombatTimeline originalTimeline;
    originalTimeline.duration = 33;
    CombatTimeline replacementTimeline;
    replacementTimeline.duration = 47;
    MotionMap original, replacement;
    original.defs.push_back({"audit", {{"clip", MotionEntryType::kSpine, "0", "/fixture.box"}}});
    replacement.defs = original.defs;
    REQUIRE(original.bindTimelines([&](const std::string&) { return &originalTimeline; }));
    REQUIRE(replacement.bindTimelines([&](const std::string&) { return &replacementTimeline; }));
    {
        test::ScopedAvatarAssetOverride outer(cache, "/fixture.motion", std::move(original));
        const auto* previous = cache.getMotionMap("/fixture.motion");
        const auto* previousMotion = previous->findMotion("audit");
        {
            test::ScopedAvatarAssetOverride inner(cache, "/fixture.motion", std::move(replacement));
            const auto* motion = cache.getMotionMap("/fixture.motion")->findMotion("audit");
            CHECK(motion->clips[0].timeline == &replacementTimeline);
            CHECK(motion->durationMs() == 47);
        }
        CHECK(cache.getMotionMap("/fixture.motion") == previous);
        CHECK(previous->findMotion("audit") == previousMotion);
        CHECK(previousMotion->clips[0].timeline == &originalTimeline);
        CHECK_FALSE(cache.isLoaded());
    }
    CHECK(test::ScopedAvatarAssetOverride::isEmpty(cache));
}
