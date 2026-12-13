#include "doctest.h"
#include "../support/AdmittedTransfer.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/replay/Replay.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/view/WorldView.h"

#include <algorithm>
#include <cstring>

using namespace mugen;
using namespace mugen::sim;
using Room = mugen::sim::RoomState;

namespace
{
// 挂载真实内容并加载完整调度使用的配置与动作数据。
void loadAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
}

// 固定内容 id 仅用于选择真实的初始房间夹具。
const conf::RoomConfig& initialRoom()
{
    loadAssets();
    return conf::Config::instance().get<conf::RoomConfig>(2010101);
}

// 按配置的地图键选择同图或异图房间，不从主键推断关系。
const conf::RoomConfig& anotherRoom(bool sameMap)
{
    const auto& initial = initialRoom();
    const auto& rooms = conf::Config::instance().table<conf::RoomConfig>();
    const auto found = std::find_if(rooms.begin(), rooms.end(), [&](const auto& room) {
        return room.id != initial.id && !room.mapKey.empty() && (room.mapKey == initial.mapKey) == sameMap;
    });
    REQUIRE(found != rooms.end());
    return *found;
}

// 通过生产出生入口建立有玩家槽位的战斗世界。
World makeBattleWorld()
{
    WorldSetup setup;
    setup.roomId = initialRoom().id;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

// 完整推进一帧，使入口帧来自生产时钟与 P12 调度。
void tick(World& world)
{
    FrameInput input;
    input.frame = world.frame() + 1;
    world.tick(input);
}

// 夹具播种已准入 Transfer 门与匹配请求；完整帧 P12 才执行换房，不是自然击杀接触证明。
MapPresentationView transferOnTick(World& world, const conf::RoomConfig& destination)
{
    const auto before = view::readMapPresentation(world);
    test::admitTransferRequest(world, destination.id);
    CHECK(view::readMapPresentation(world) == before);
    tick(world);
    auto& room = world.ecs().singleton<Room>();
    const auto entered = view::readMapPresentation(world);
    REQUIRE(world.frame() > 0);
    REQUIRE(room.enabled);
    REQUIRE(room.roomId == destination.id);
    CHECK(entered.mapKey == destination.mapKey);
    CHECK(entered.roomId == destination.id);
    CHECK(entered.enteredFrame == world.frame());
    CHECK(entered != before);
    return entered;
}
}  // namespace

TEST_CASE("MapPresentationView initializes battle and town entries at frame zero")
{
    CHECK(MapRegion{}.enteredFrame == 0);
    World battle = makeBattleWorld();
    const auto initial = view::readMapPresentation(battle);
    CHECK(battle.frame() == 0);
    CHECK(initial.mapKey == initialRoom().mapKey);
    CHECK(initial.roomId == initialRoom().id);
    CHECK(initial.enteredFrame == 0);

    const auto& townConfig = conf::Config::instance().get<conf::TownConfig>(41);
    WorldSetup setup;
    setup.mode = WorldMode::Town;
    setup.roomId = townConfig.id;
    World town;
    REQUIRE(town.init(setup));
    const auto townEntry = view::readMapPresentation(town);
    CHECK(town.frame() == 0);
    CHECK(townEntry.mapKey == townConfig.mapKey);
    CHECK(townEntry.roomId == townConfig.id);
    CHECK(townEntry.enteredFrame == 0);
    CHECK_FALSE(town.ecs().singleton<Room>().enabled);
    tick(town);
    CHECK(view::readMapPresentation(town) == townEntry);

    transferOnTick(battle, initialRoom());
    const WorldSetup originalSetup = battle.setup();
    REQUIRE(battle.init(originalSetup));
    CHECK(battle.frame() == 0);
    CHECK(view::readMapPresentation(battle).enteredFrame == 0);
}

TEST_CASE("MapPresentationView P12 key change publishes the active battle room")
{
    World world = makeBattleWorld();
    const auto initial = view::readMapPresentation(world);
    const auto& destination = anotherRoom(false);
    REQUIRE(destination.mapKey != initial.mapKey);
    const auto entered = transferOnTick(world, destination);
    CHECK(entered.mapKey != initial.mapKey);
    CHECK(entered.roomId != world.setup().roomId);
    tick(world);
    CHECK(view::readMapPresentation(world) == entered);
}

TEST_CASE("MapPresentationView P12 same map other room changes entry identity")
{
    World world = makeBattleWorld();
    const auto initial = view::readMapPresentation(world);
    const auto& destination = anotherRoom(true);
    const auto entered = transferOnTick(world, destination);
    CHECK(entered.mapKey == initial.mapKey);
    CHECK(entered.roomId != initial.roomId);
    CHECK(entered.enteredFrame != initial.enteredFrame);
}

TEST_CASE("MapPresentationView P12 self transfer changes only the entry stamp")
{
    World world = makeBattleWorld();
    const auto initial = view::readMapPresentation(world);
    const auto entered = transferOnTick(world, initialRoom());
    CHECK(entered.mapKey == initial.mapKey);
    CHECK(entered.roomId == initial.roomId);
    CHECK(entered.enteredFrame != initial.enteredFrame);
    tick(world);
    CHECK(view::readMapPresentation(world) == entered);
}

TEST_CASE("MapPresentationView repeated entries use distinct actual tick frames")
{
    World world = makeBattleWorld();
    const auto& destination = anotherRoom(true);
    const auto first = transferOnTick(world, destination);
    tick(world);
    transferOnTick(world, initialRoom());
    tick(world);
    const auto second = transferOnTick(world, destination);
    CHECK(second.mapKey == first.mapKey);
    CHECK(second.roomId == first.roomId);
    CHECK(second.enteredFrame != first.enteredFrame);
    CHECK(second != first);
    const auto selfEntry = transferOnTick(world, destination);
    CHECK(selfEntry.enteredFrame != second.enteredFrame);
    CHECK(selfEntry != second);
}

TEST_CASE("MapPresentationView rejected transfer leaves the entry stamp unchanged")
{
    World world = makeBattleWorld();
    const auto entered = transferOnTick(world, initialRoom());
    const auto roomId = world.ecs().singleton<Room>().roomId;
    test::seedRejectedMissingDestination(world);
    CHECK(view::readMapPresentation(world) == entered);
    tick(world);
    CHECK(view::readMapPresentation(world) == entered);
    CHECK(world.ecs().singleton<Room>().roomId == roomId);
    CHECK(world.ecs().singleton<Room>().enabled);
    CHECK(world.ecs().singleton<Room>().transferRoom == 0);
}

TEST_CASE("MapPresentationView map range reload preserves the entry identity")
{
    World world = makeBattleWorld();
    const auto entered = transferOnTick(world, anotherRoom(true));
    auto& region = world.ecs().singleton<MapRegion>();
    const auto hashBefore = world.hash();
    region.load(region.mapKey.ends_with(".layer") ? region.mapKey : "/mugen/map/" + region.mapKey + ".layer");
    CHECK(view::readMapPresentation(world) == entered);
    CHECK(world.hash() == hashBefore);
}

TEST_CASE("MapPresentationView backwards snapshot restore changes identity by inequality")
{
    World world = makeBattleWorld();
    const auto earlierEntry = transferOnTick(world, initialRoom());
    ByteBuffer earlierSnapshot;
    world.serialize(earlierSnapshot);
    const auto earlierHash = world.hash();
    tick(world);
    const auto laterEntry = transferOnTick(world, initialRoom());
    REQUIRE(laterEntry.mapKey == earlierEntry.mapKey);
    REQUIRE(laterEntry.roomId == earlierEntry.roomId);
    REQUIRE(laterEntry.enteredFrame > earlierEntry.enteredFrame);

    earlierSnapshot.resetPosition();
    REQUIRE(world.deserialize(earlierSnapshot));
    const auto restored = view::readMapPresentation(world);
    CHECK(restored.enteredFrame < laterEntry.enteredFrame);
    CHECK(restored != laterEntry);
    CHECK(restored == earlierEntry);
    CHECK(world.hash() == earlierHash);
    CHECK(world.clone().hash() == earlierHash);
}

TEST_CASE("MapPresentationView query preserves snapshot bytes and hash")
{
    World world = makeBattleWorld();
    const auto entered = transferOnTick(world, anotherRoom(false));
    ByteBuffer before;
    world.serialize(before);
    const auto hashBefore = world.hash();
    for (int i = 0; i < 3; ++i)
        CHECK(view::readMapPresentation(world) == entered);
    ByteBuffer after;
    world.serialize(after);
    CHECK(world.hash() == hashBefore);
    REQUIRE(after.len() == before.len());
    CHECK(std::memcmp(after.data(), before.data(), before.len()) == 0);

    World differentEntry = world.clone();
    ++differentEntry.ecs().singleton<MapRegion>().enteredFrame;
    CHECK(differentEntry.hash() != hashBefore);
}

TEST_CASE("MapPresentationView snapshot v29 roundtrips and rejects other versions and trailing bytes")
{
    CHECK(kWorldSnapshotVersion == 29);
    World world = makeBattleWorld();
    ByteBuffer earlier;
    world.serialize(earlier);
    const auto entered = transferOnTick(world, anotherRoom(true));
    ByteBuffer snapshot;
    world.serialize(snapshot);
    BinaryReader header(snapshot);
    uint32_t version = 0;
    REQUIRE(header.read(version));
    CHECK(version == 29);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    CHECK(view::readMapPresentation(restored) == entered);
    CHECK(restored.hash() == world.hash());

    // 用换房前的有效载荷，确保失败时提前提交也能从地图身份上看出。
    const auto restoredHash = restored.hash();
    const auto checkRejected = [&](ByteBuffer& invalid) {
        invalid.resetPosition();
        CHECK_FALSE(restored.deserialize(invalid));
        CHECK(restored.hash() == restoredHash);
        CHECK(view::readMapPresentation(restored) == entered);
    };
    for (const uint32_t rejected : {27u, kWorldSnapshotVersion - 1, kWorldSnapshotVersion + 1})
    {
        CAPTURE(rejected);
        ByteBuffer invalid(earlier.data(), earlier.len());
        invalid.writeUint32(rejected);
        checkRejected(invalid);
    }
    earlier.resetPosition(earlier.len());
    earlier.writeByte(0);
    earlier.writeFinish();
    checkRejected(earlier);

    World wrongKey = world.clone();
    wrongKey.ecs().singleton<MapRegion>().mapKey += ".invalid";
    ByteBuffer wrongKeySnapshot;
    wrongKey.serialize(wrongKeySnapshot);
    checkRejected(wrongKeySnapshot);
}

TEST_CASE("MapPresentationView replay v24 roundtrips and rejects v23 headers")
{
    CHECK(kReplayVersion == 24);
    World world = makeBattleWorld();
    Replay replay;
    replay.configSchemaHash = conf::configSchemaHash();
    replay.setup = world.setup();
    for (int i = 0; i < 3; ++i)
    {
        FrameInput input;
        input.frame = world.frame() + 1;
        replay.frames.push_back(input);
        world.tick(input);
    }
    replay.finalWorldHash = world.hash();
    ByteBuffer bytes;
    replay.serialize(bytes);
    REQUIRE(bytes.len() > 8);
    CHECK(std::memcmp(bytes.data(), "MGRP", 4) == 0);
    bytes.resetPosition(4);
    BinaryReader header(bytes);
    uint32_t version = 0;
    REQUIRE(header.read(version));
    CHECK(version == 24);
    bytes.resetPosition();
    Replay restored;
    std::string error;
    REQUIRE(restored.deserialize(bytes, replay.configSchemaHash, error));
    CHECK(error.empty());
    CHECK(restored.finalWorldHash == replay.finalWorldHash);
    REQUIRE(restored.frames.size() == replay.frames.size());
    World replayed;
    REQUIRE_FALSE(bootstrapBattle(replayed, restored.setup).empty());
    for (const auto& input : restored.frames)
        replayed.tick(input);
    CHECK(replayed.hash() == restored.finalWorldHash);
    CHECK(view::readMapPresentation(replayed) == view::readMapPresentation(world));

    bytes.resetPosition(4);
    bytes.writeUint32(23);
    bytes.resetPosition();
    CHECK_FALSE(restored.deserialize(bytes, replay.configSchemaHash, error));
    CHECK(error == "Unsupported or truncated replay header");
    CHECK(restored.finalWorldHash == replay.finalWorldHash);
}
