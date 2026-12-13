#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "../support/AdmittedTransfer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/LayerLoader.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 独立挂载只覆盖夹具键，角色和配置仍使用真实 Content。
class MapFailureFixture
{
public:
    MapFailureFixture()
    {
        REQUIRE(test::ensureContentVfs());
        m_directory = std::filesystem::temp_directory_path() /
                      ("mugen-map-failure-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        REQUIRE(std::filesystem::create_directory(m_directory));
        m_fs = io::vfs();
        m_mount = m_fs->mountNative("/map-audit", m_directory.string());
        REQUIRE(m_mount != 0);
        write("empty.layer", R"({"root":{}})");
        write("ranged.layer", R"({"root":{"size":{"width":10.5,"height":-2.5},"children":[
            {"type":"Object","name":"meta","object":{"properties":[{"key":"soundId","value":-3.5}]}},
            {"type":"Object","name":"meta","object":{"properties":[{"key":"soundId","value":99}]}}
        ]},"plugins":{"shape":{"shapes":[
            {"name":"range-first","position":{"x":10.5,"y":-10.5},"size":{"width":5,"height":7}},
            {"name":"authored","size":{"width":3,"height":1},"properties":[{"key":"kind","value":"moveRange"}]}
        ]}}})");
        write("bad.layer", "{");
        write("root.layer", R"({"root":[]})");
        write("zero.layer", "");
        REQUIRE(std::filesystem::create_directory(m_directory / "directory.layer"));
    }
    ~MapFailureFixture()
    {
        if (m_mount)
            m_fs->unmount(m_mount);
        std::error_code error;
        std::filesystem::remove_all(m_directory, error);
    }
private:
    void write(const char* name, const std::string& bytes)
    {
        std::ofstream file(m_directory / name, std::ios::binary);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        file.close();
        REQUIRE(file.good());
    }
    std::filesystem::path m_directory;
    vfs::VirtualFileSystem* m_fs = nullptr;
    vfs::MountId m_mount = 0;
};

// 原始完整快照包含所有已登记队列，避免只比较房间编号或哈希。
std::vector<uint8_t> worldBytes(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    return {buffer.data(), buffer.data() + buffer.len()};
}

void loadMapTestAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
}

WorldSetup mapTestSetup()
{
    WorldSetup setup;
    setup.seed = 314159;
    setup.roomId = 2010101;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.slot = 0;
    player.level = 1;
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    return setup;
}

void checkDefaultWorld(World& world)
{
    CHECK_FALSE(world.initialized());
    CHECK(worldBytes(world) == worldBytes(World{}));
    CHECK(world.drawPolicy() == nullptr);
    CHECK(world.traceLines().empty());
    CHECK(world.debugLines().empty());
    CHECK(world.buffChain().depth == 0);
    CHECK(world.buffChain().seen.empty());
}
} // namespace

TEST_CASE("MapLoadFailure direct VFS status and transactional empty ranges")
{
    MapFailureFixture fixture;
    CHECK(LayerLoader::load("/map-audit/missing.layer").status == LayerLoadStatus::ReadFailure);
    CHECK(LayerLoader::load("/map-audit/directory.layer").status == LayerLoadStatus::ReadFailure);
    CHECK(LayerLoader::load("/map-audit/zero.layer").status == LayerLoadStatus::ReadFailure);
    CHECK(LayerLoader::load("/map-audit/bad.layer").status == LayerLoadStatus::ParseFailure);
    CHECK(LayerLoader::load("/map-audit/root.layer").status == LayerLoadStatus::InvalidRoot);
    CHECK(LayerLoader::load("/map-audit/empty.layer").status == LayerLoadStatus::Success);
    MapRegion region;
    region.mapKey = "retained";
    region.enteredFrame = 19;
    region.moveRanges = {{"1"_fx, "2"_fx, "3"_fx, "4"_fx}};
    for (const char* path : {"missing", "directory", "zero", "bad", "root"})
    {
        CAPTURE(path);
        CHECK_FALSE(region.load(std::string("/map-audit/") + path + ".layer"));
        CHECK(region.mapKey == "retained");
        CHECK(region.enteredFrame == 19);
        REQUIRE(region.moveRanges.size() == 1);
        CHECK(region.moveRanges[0].x == "1"_fx);
        CHECK(region.moveRanges[0].y == "2"_fx);
        CHECK(region.moveRanges[0].width == "3"_fx);
        CHECK(region.moveRanges[0].height == "4"_fx);
    }
    REQUIRE(region.load("/map-audit/empty.layer"));
    CHECK(region.moveRanges.empty());
    CHECK(region.mapKey == "retained");
    CHECK(region.enteredFrame == 19);
    REQUIRE(region.load("/map-audit/ranged.layer"));
    REQUIRE(region.moveRanges.size() == 2);
    CHECK(region.moveRanges[0].x == Fixed::ratio(17, 2));
    CHECK(region.moveRanges[1].x == Fixed::ratio(-3, 2));
}

TEST_CASE("MapLoadFailure init resets whole dirty World and accepts empty or absent maps")
{
    loadMapTestAssets();
    MapFailureFixture fixture;
    test::ScopedConfigOverride row(conf::Config::instance().get<conf::RoomConfig>(2010101));
    const auto setup = mapTestSetup();
    DrawPolicy policy;
    for (const char* path : {"missing", "directory", "zero", "bad", "root"})
    {
        World world;
        REQUIRE(world.init(WorldSetup{}));
        world.ecs().create();
        world.appendTrace("old trace");
        world.appendDebug("old debug");
        world.setDrawPolicy(&policy);
        world.buffChain() = {2, {11, 17}};
        row.value().mapKey = std::string("/map-audit/") + path + ".layer";
        CHECK_FALSE(world.init(setup));
        checkDefaultWorld(world);
    }
    World world;
    world.setDrawPolicy(&policy);
    world.buffChain() = {1, {29}};
    row.value().mapKey = "/map-audit/empty.layer";
    REQUIRE(world.init(setup));
    CHECK(world.drawPolicy() == &policy);
    CHECK(world.buffChain().depth == 1);
    CHECK(world.buffChain().seen == std::vector<uint64_t>{29});
    CHECK(world.ecs().singleton<MapRegion>().moveRanges.empty());
    CHECK(world.ecs().singleton<MapRegion>().mapKey == row.value().mapKey);
    row.value().mapKey.clear();
    REQUIRE(world.init(setup));
    CHECK(world.ecs().singleton<MapRegion>().mapKey.empty());
    world.appendTrace("discard");
    world.setDrawPolicy(&policy);
    world.buffChain() = {1, {23}};
    auto invalid = setup;
    invalid.roomId = -1;
    CHECK_FALSE(world.init(invalid));
    checkDefaultWorld(world);
}

TEST_CASE("MapLoadFailure town init rejects bad maps and retains empty map convention")
{
    loadMapTestAssets();
    MapFailureFixture fixture;
    test::ScopedConfigOverride town(conf::Config::instance().get<conf::TownConfig>(41));
    WorldSetup setup;
    setup.mode = WorldMode::Town;
    setup.roomId = 41;
    World world;
    for (const char* path : {"missing", "directory", "zero", "bad", "root"})
    {
        town.value().mapKey = std::string("/map-audit/") + path + ".layer";
        world.appendTrace("discard");
        CHECK_FALSE(world.init(setup));
        checkDefaultWorld(world);
    }
    town.value().mapKey = "/map-audit/empty.layer";
    REQUIRE(world.init(setup));
    CHECK(world.ecs().singleton<MapRegion>().moveRanges.empty());
    town.value().mapKey.clear();
    REQUIRE(world.init(setup));
    CHECK(world.ecs().singleton<MapRegion>().mapKey.empty());
}

TEST_CASE("MapLoadFailure admitted paid transfer cancels atomically and successful controls enter")
{
    loadMapTestAssets();
    MapFailureFixture fixture;
    test::ScopedConfigOverride destination(conf::Config::instance().get<conf::RoomConfig>(2010102));
    const std::string originalMap = destination.value().mapKey;
    DrawPolicy policy;
    for (const std::string map : std::vector<std::string>{"/map-audit/missing.layer", "/map-audit/directory.layer", "/map-audit/zero.layer",
                                  "/map-audit/bad.layer", "/map-audit/root.layer", "/map-audit/empty.layer",
                                  std::string{}, originalMap})
    {
        CAPTURE(map);
        World world;
        REQUIRE_FALSE(bootstrapBattle(world, mapTestSetup()).empty());
        REQUIRE(world.ecs().singleton<EventQueue<SpawnRequest>>().empty());
        const auto player = world.ecs().singleton<PlayerSlots>().entities.at(0);
        const auto arrival = world.ecs().get<TransformComponent>(player).position;
        test::admitTransferRequest(world, 2010102, arrival, -1);
        world.ecs().singleton<CopyRunState>().portalKeys = 7;
        Entity portal;
        world.ecs().each<PortalStateComponent>([&](Entity entity, PortalStateComponent& state) {
            if (state.phase == PortalPhase::Transfer)
            {
                portal = entity;
                state.limit = PortalLimitType::Key;
                state.limitValue = 3;
            }
        });
        REQUIRE(portal.value != 0);
        REQUIRE(room::rules::queryPortalAdmission(world, world.ecs().get<PortalStateComponent>(portal),
                                                  PortalPhase::Transfer).keyCost == 3);
        world.ecs().singleton<sim::RoomState>().transferKeyCost = 3;
        world.appendTrace("preserved trace");
        world.appendDebug("preserved debug");
        world.setDrawPolicy(&policy);
        world.buffChain() = {2, {101, 102}};
        destination.value().mapKey = map;
        World expected = world;
        auto& expectedRoom = expected.ecs().singleton<sim::RoomState>();
        expectedRoom.transferRoom = 0;
        expectedRoom.transferPosition = {};
        expectedRoom.transferToward = 1;
        expectedRoom.transferKeyCost = 0;
        room::rules::cancelPortalTransfers(expected);
        runRoomTransfer(world);
        const bool success = map.empty() || map == originalMap || map == "/map-audit/empty.layer";
        if (!success)
        {
            CHECK(worldBytes(world) == worldBytes(expected));
            CHECK(world.traceLines() == expected.traceLines());
            CHECK(world.debugLines() == expected.debugLines());
            CHECK(world.drawPolicy() == &policy);
            CHECK(world.buffChain().depth == expected.buffChain().depth);
            CHECK(world.buffChain().seen == expected.buffChain().seen);
            CHECK(world.ecs().alive(player));
            CHECK(world.ecs().alive(portal));
            CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 7);
            CHECK(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
            const auto cancelled = worldBytes(world);
            runRoomTransfer(world);
            CHECK(worldBytes(world) == cancelled);
        }
        else
        {
            CHECK(world.ecs().singleton<sim::RoomState>().roomId == 2010102);
            CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 4);
            CHECK(world.ecs().singleton<MapRegion>().mapKey == map);
            CHECK(world.ecs().singleton<MapRegion>().enteredFrame == world.frame());
            CHECK(world.ecs().alive(player));
            CHECK_FALSE(world.ecs().alive(portal));
            CHECK(world.ecs().get<TransformComponent>(player).towardX == -1);
            CHECK(world.ecs().get<TransformComponent>(player).position.x == arrival.x);
            CHECK(world.ecs().get<TransformComponent>(player).position.y == arrival.y);
            CHECK(world.ecs().get<TransformComponent>(player).position.z == arrival.z);
        }
    }
}
