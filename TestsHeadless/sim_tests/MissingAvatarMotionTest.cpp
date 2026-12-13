#include "doctest.h"

#include "../support/ContentVfs.h"
#include "../support/ScopedAvatarAssetOverride.h"

#include "mugen/avatar/MissingAvatarMotion.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/core/serialize/BinaryArchive.h"

#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>

namespace
{

// 测试直接写被动归档，缓存只负责加载与查询。
bool writeArchive(const mugen::AvatarAssetArchive& archive, const std::string& path)
{
    mugen::ByteBuffer buffer;
    for (uint8_t byte : mugen::kAvatarMagic)
        buffer.writeByte(byte);
    buffer.writeUint32(mugen::kAvatarVersion);
    buffer.writeUint64(mugen::avatarSchemaHash());
    mugen::BinaryWriter writer(buffer);
    writer.write(archive);
    writer.finish();
    return mugen::io::vfs()->writeFile(path, buffer.data(), buffer.len()) == vfs::Error::OK;
}

const char* kYouliMotion = "/mugen/motion/effect/tx_youli_zidongsheji.motion";

const mugen::MotionMap* youliMotionMap()
{
    auto* cache = mugen::AvatarAssetCache::getInstance();
    if (!cache->isLoaded())
    {
        if (!mugen::test::ensureContentVfs())
            return nullptr;
        if (!cache->load("/mugen/config/avatar.bin"))
            return nullptr;
    }
    return cache->getMotionMap(kYouliMotion);
}

int countOf(const std::string& text, const std::string& needle)
{
    int count = 0;
    for (std::size_t pos = 0; (pos = text.find(needle, pos)) != std::string::npos; pos += needle.size())
        ++count;
    return count;
}

template <typename Action>
std::string captureCerr(Action&& action)
{
    std::stringstream buffer;
    auto* previous = std::cerr.rdbuf(buffer.rdbuf());
    action();
    std::cerr.rdbuf(previous);
    return buffer.str();
}

}  // namespace

TEST_CASE("Avatar reload clears stale missing name suppression")
{
    REQUIRE(mugen::test::ensureContentVfs());
    auto* cache = mugen::AvatarAssetCache::getInstance();
    // 恢复完整归档；所有借用均在下一次加载前结束。
    struct Restore
    {
        ~Restore() { mugen::AvatarAssetCache::getInstance()->load("/mugen/config/avatar.bin"); }
    } restore;
    constexpr const char* path = "/mugen/motion/audit_reload.motion";
    constexpr const char* archive = "/user/missing-avatar-motion-reload.bin";
    mugen::AvatarAssetArchive source;
    mugen::CombatTimeline timeline;
    timeline.duration = 33;
    source.combatTimelines["/audit.box"] = timeline;
    mugen::MotionMap map;
    map.sourcePath = path;
    map.defs.push_back({"present", {{"clip", mugen::MotionEntryType::kSpine, "0", "/audit.box"}}});
    source.motionMaps[path] = map;
    REQUIRE(writeArchive(source, archive));
    REQUIRE(cache->load(archive));
    {
        const auto* firstMap = cache->getMotionMap(path);
        REQUIRE(firstMap);
        const auto* present = mugen::findAvatarMotion(*firstMap, path, "present");
        REQUIRE(present);
        const auto text = captureCerr([&] {
            CHECK_FALSE(mugen::findAvatarMotion(*firstMap, path, "later"));
            for (int i = 0; i < 3; ++i)
            {
                CHECK(cache->getMotionMap(path) == firstMap);
                CHECK(mugen::AvatarAssetCache::getInstance() == cache);
                CHECK(mugen::findAvatarMotion(*firstMap, path, "present") == present);
                CHECK_FALSE(mugen::findAvatarMotion(*firstMap, path, "later"));
            }
        });
        CHECK(countOf(text, "Avatar: motion 'later' not found") == 1);
    }
    map.defs.push_back({"later", {{"clip", mugen::MotionEntryType::kSpine, "0", "/audit.box"}}});
    source.motionMaps[path] = map;
    REQUIRE(writeArchive(source, archive));
    REQUIRE(cache->load(archive));
    {
        const auto* reloaded = cache->getMotionMap(path);
        REQUIRE(reloaded);
        const auto* expected = reloaded->findMotion("later");
        REQUIRE(expected);
        CHECK(mugen::findAvatarMotion(*reloaded, path, "later") == expected);
    }
    CHECK_FALSE(cache->load("/user/absent-avatar-reload-input.bin"));
    CHECK_FALSE(cache->isLoaded());
    CHECK_FALSE(cache->getMotionMap(path));
    CHECK(mugen::test::ScopedAvatarAssetOverride::isEmpty(*cache));
}

TEST_CASE("Missing avatar motion warns once for an absent tx_youli name")
{
    const auto* map = youliMotionMap();
    REQUIRE(map != nullptr);
    REQUIRE(map->findMotion("18") == nullptr);

    const mugen::Motion* first  = nullptr;
    const mugen::Motion* second = nullptr;
    const auto text             = captureCerr([&] {
        first  = mugen::findAvatarMotion(*map, kYouliMotion, "18");
        second = mugen::findAvatarMotion(*map, kYouliMotion, "18");
    });

    CHECK(first == nullptr);
    CHECK(second == nullptr);
    CHECK(countOf(text, "Avatar: motion '18' not found in '/mugen/motion/effect/tx_youli_zidongsheji.motion'") == 1);
}

TEST_CASE("Missing avatar motion still returns a name present in tx_youli")
{
    const auto* map = youliMotionMap();
    REQUIRE(map != nullptr);
    REQUIRE(map->findMotion("0") != nullptr);

    const mugen::Motion* first  = nullptr;
    const mugen::Motion* second = nullptr;
    const auto text             = captureCerr([&] {
        first  = mugen::findAvatarMotion(*map, kYouliMotion, "0");
        second = mugen::findAvatarMotion(*map, kYouliMotion, "0");
    });

    CHECK(first != nullptr);
    CHECK(second == first);
    CHECK(countOf(text, "Avatar: motion '0' not found") == 0);
}

TEST_CASE("Missing avatar motion stays quiet for an empty name")
{
    const auto* map = youliMotionMap();
    REQUIRE(map != nullptr);

    const mugen::Motion* first  = nullptr;
    const mugen::Motion* second = nullptr;
    const auto text             = captureCerr([&] {
        first  = mugen::findAvatarMotion(*map, kYouliMotion, "");
        second = mugen::findAvatarMotion(*map, kYouliMotion, "");
    });

    CHECK(first == nullptr);
    CHECK(second == nullptr);
    CHECK(text.find("Avatar: motion") == std::string::npos);
}
