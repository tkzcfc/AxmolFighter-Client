#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "../support/AdmittedTransfer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/view/WorldView.h"
#include "mugen/sim/view/HudView.h"
#include "mugen/sim/net/LockstepAuthority.h"
#include "mugen/sim/net/NetCodec.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/replay/Replay.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <algorithm>
#include <array>
#include <limits>

using namespace mugen;
using namespace mugen::sim;
using Room = mugen::sim::RoomState;

namespace
{
// 共用现有真实配置、动作资源和出生入口。
void loadAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
}

// 非 AI 队员均为友方；可在首槽位放一个敌方 AI 验证成员来源。
World makeParty(uint32_t members, int32_t copyId = 0, bool leadingAi = false, bool moveOffAnchor = true,
                bool waitForProcess = true)
{
    loadAssets();
    WorldSetup setup;
    setup.seed = 319;
    setup.roomId = 2010101;
    setup.copyId = copyId;
    setup.aiEnabled = false;
    const uint32_t count = members + (leadingAi ? 1u : 0u);
    for (uint32_t slot = 0; slot < count; ++slot)
    {
        auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
        player.slot = slot;
        player.level = 1;
        player.isAi = leadingAi && slot == 0;
        player.camp = static_cast<int32_t>(player.isAi ? EntityCamp::Enemy : EntityCamp::Our);
        setup.players.push_back(player);
    }
    World world;
    REQUIRE(bootstrapBattle(world, setup).size() == count);
    if (moveOffAnchor)
        for (const auto& [slot, entity] : world.ecs().singleton<PlayerSlots>().entities)
        {
            // 避免配置接触拾取与受击干扰死亡及队伍时钟断言。
            world.ecs().get<TransformComponent>(entity).position = {"950"_fx, {}, "600"_fx};
            (void)slot;
        }
    if (waitForProcess)
    {
        for (int frame = 0; frame < 120 && world.ecs().singleton<Room>().state != mugen::RoomState::Process; ++frame)
            world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
        REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
    }
    return world;
}

// 通过真实帧序推进所有系统。
void tick(World& world, int count = 1)
{
    for (int frame = 0; frame < count; ++frame)
        world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

// 按槽位取得当前受控形态。
Entity member(const World& world, uint32_t slot)
{
    return world.ecs().singleton<PlayerSlots>().entities.at(slot);
}

// 房间排队时即登记失败事实。
bool failed(const World& world)
{
    const auto& room = world.ecs().singleton<Room>();
    return room.failure || std::find(room.recorded.begin(), room.recorded.end(), mugen::RoomState::FightFailure) !=
                               room.recorded.end();
}

// 致死走唯一生命入口，死亡演出与完成事件由真实 FSM 产生。
void kill(World& world, uint32_t slot)
{
    const Entity entity = member(world, slot);
    health::rules::applyDelta(world, entity, -world.ecs().get<HealthComponent>(entity).hp, HpCause::Hit, entity, {});
    REQUIRE(world.ecs().get<HealthComponent>(entity).dead);
}

// 只有完成死亡演出之后才允许死亡相关房间结算。
void completeDeath(World& world, uint32_t slot)
{
    const Entity entity = member(world, slot);
    for (int frame = 0; frame < 360 && !world.ecs().get<RoleStateComponent>(entity).deathCompleted; ++frame)
        tick(world);
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).deathCompleted);
}

// 验证已完成减员在快照恢复后仍可确定性处理。
World restored(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    buffer.resetPosition();
    World result;
    REQUIRE(result.deserialize(buffer));
    REQUIRE(result.hash() == world.hash());
    return result;
}

// 已准入门的边界夹具；请求仍由真实 P12 两次调用完成排队和提交。
Entity transferPortal(World& world, int32_t destinationRoom, const FixedVec3& destination)
{
    TransformComponent transform;
    transform.position = {"1600"_fx, {}, "130"_fx};
    const Entity portal = room::rules::spawnPortal(world, test::firstPortalConfigId(), transform, destinationRoom, -1,
                                                  PortalLimitType::Key, 2, destination);
    world.ecs().get<PortalStateComponent>(portal).phase = PortalPhase::Transfer;
    world.ecs().singleton<Room>().victory = true;
    world.ecs().singleton<CopyRunState>().portalKeys = 3;
    runRoomTransfer(world);
    REQUIRE(world.ecs().singleton<Room>().transferRoom == destinationRoom);
    REQUIRE(world.ecs().singleton<Room>().transferKeyCost == 2);
    return portal;
}
}  // namespace

TEST_CASE("party PvE: two heroes continue after slot zero dies and fail only on wipe")
{
    World world = makeParty(2);
    kill(world, 0);
    completeDeath(world, 0);
    CHECK_FALSE(failed(world));
    CHECK_FALSE(world.ecs().singleton<Room>().reviving);
    const Fixed before = world.ecs().singleton<CopyRunState>().elapsedSeconds;
    tick(world, 4);
    CHECK(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
    CHECK(world.ecs().singleton<CopyRunState>().elapsedSeconds > before);
    CHECK_FALSE(world.ecs().get<HealthComponent>(member(world, 1)).dead);
    kill(world, 1);
    completeDeath(world, 1);
    tick(world, 4);
    CHECK(failed(world));
    CHECK(world.ecs().singleton<Room>().failure);
    CHECK_FALSE(world.ecs().singleton<Room>().victory);
}

TEST_CASE("party PvE: four heroes keep fighting until the last allied hero dies")
{
    World world = makeParty(4);
    for (uint32_t slot = 0; slot < 3; ++slot)
    {
        kill(world, slot);
        completeDeath(world, slot);
        CHECK_FALSE(failed(world));
        CHECK_FALSE(world.ecs().singleton<Room>().reviving);
        CHECK(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
    }
    kill(world, 3);
    completeDeath(world, 3);
    tick(world, 4);
    CHECK(world.ecs().singleton<Room>().failure);
    CHECK_FALSE(world.ecs().singleton<Room>().victory);
}

TEST_CASE("party PvE: nonzero member revives while allies continue and survives snapshot restore")
{
    loadAssets();
    test::ScopedConfigOverride copy(conf::Config::instance().get<conf::CopyConfig>(101));
    copy.value().maxRevive = 1;
    World world = makeParty(4, 101);
    kill(world, 2);
    completeDeath(world, 2);
    CHECK_FALSE(failed(world));
    CHECK_FALSE(world.ecs().singleton<Room>().reviving);
    World branch = restored(world);
    FrameInput input{world.frame() + 1, {}, {}, {}};
    input.systemCommands.push_back(ReviveCommand{2});
    world.tick(input);
    branch.tick(input);
    CHECK(world.hash() == branch.hash());
    CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 1);
    CHECK(world.ecs().get<RoleStateComponent>(member(world, 2)).reviveRequested);
    tick(world);
    tick(branch);
    CHECK(world.hash() == branch.hash());
    const auto& health = world.ecs().get<HealthComponent>(member(world, 2));
    CHECK_FALSE(health.dead);
    CHECK(health.hp == health.maxHp);
    CHECK(world.ecs().get<RoleStateComponent>(member(world, 2)).state == RoleStateId::Idle);
    CHECK_FALSE(failed(world));
    tick(world);
    CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 1);
}

TEST_CASE("party PvE: partial death with revive budget keeps the clock running and wipe waits for revive")
{
    loadAssets();
    test::ScopedConfigOverride copy(conf::Config::instance().get<conf::CopyConfig>(101));
    copy.value().maxRevive = 1;
    World world = makeParty(2, 101);
    kill(world, 0);
    completeDeath(world, 0);
    const Fixed before = world.ecs().singleton<CopyRunState>().elapsedSeconds;
    tick(world, 3);
    CHECK(world.ecs().singleton<CopyRunState>().elapsedSeconds > before);
    CHECK_FALSE(world.ecs().singleton<Room>().reviving);
    CHECK_FALSE(failed(world));
    kill(world, 1);
    completeDeath(world, 1);
    CHECK(world.ecs().singleton<Room>().reviving);
    CHECK_FALSE(failed(world));
    const Fixed waiting = world.ecs().singleton<CopyRunState>().elapsedSeconds;
    tick(world, 3);
    CHECK(world.ecs().singleton<CopyRunState>().elapsedSeconds == waiting);
    FrameInput input{world.frame() + 1, {}, {}, {}};
    input.systemCommands.push_back(ReviveCommand{1});
    world.tick(input);
    tick(world);
    CHECK_FALSE(world.ecs().singleton<Room>().reviving);
    CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 1);
    for (uint32_t slot = 0; slot < 2; ++slot)
        CHECK_FALSE(world.ecs().get<HealthComponent>(member(world, slot)).dead);
}

TEST_CASE("party PvE: AI lead slot cannot supply the party hostility or prevent its wipe")
{
    World world = makeParty(2, 0, true);
    CHECK_FALSE(room::rules::isPartyMember(world, member(world, 0)));
    CHECK(room::rules::isPartyMember(world, member(world, 1)));
    CHECK(room::rules::isPartyMember(world, member(world, 2)));
    tick(world, 3);
    CHECK_FALSE(world.ecs().singleton<Room>().victory);
    kill(world, 1);
    completeDeath(world, 1);
    CHECK_FALSE(failed(world));
    kill(world, 2);
    completeDeath(world, 2);
    tick(world, 4);
    CHECK(world.ecs().singleton<Room>().failure);
    CHECK_FALSE(world.ecs().get<HealthComponent>(member(world, 0)).dead);
}

TEST_CASE("party PvE: solo death still fails without revives and waits with revive budget")
{
    loadAssets();
    test::ScopedConfigOverride copy(conf::Config::instance().get<conf::CopyConfig>(101));
    copy.value().maxRevive = 1;
    bool budget = false;
    SUBCASE("direct room fails") {}
    SUBCASE("selected copy waits") { budget = true; }
    World world = makeParty(1, budget ? 101 : 0);
    kill(world, 0);
    completeDeath(world, 0);
    tick(world, 4);
    CHECK(world.ecs().singleton<Room>().reviving == budget);
    CHECK(world.ecs().singleton<Room>().failure == !budget);
    CHECK_FALSE(world.ecs().singleton<Room>().victory);
}

TEST_CASE("party PvE: final boss auto pickup uses first living human slot deterministically")
{
    World world = makeParty(3, 101, true);
    kill(world, 1);
    completeDeath(world, 1);
    auto& room = world.ecs().singleton<Room>();
    // 胜利入口边界夹具：不伪造掉落准入或死亡完成事件。
    room.state = mugen::RoomState::Check;
    room.pending = {mugen::RoomState::FightVictory};
    room.waitMs = {};
    room.roomType = EnumRoomType::FinalBoss;
    TransformComponent transform;
    transform.position = {"1600"_fx, {}, "100"_fx};
    const int32_t goodsId = conf::Config::instance().goodsDropId(conf::GoodsDropRole::HpPotion);
    const Entity goods = room::rules::spawnGoods(world, goodsId, transform, false);
    tick(world);
    REQUIRE(room.victory);
    REQUIRE(room.autoPickRemainingMs == room::rules::kPlotSceneAutoPickMs);
    World branch = restored(world);
    for (int frame = 0; frame < 120 && world.ecs().get<GoodsStateComponent>(goods).phase != GoodsPhase::Collect; ++frame)
    {
        tick(world);
        tick(branch);
    }
    CHECK(world.hash() == branch.hash());
    CHECK(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Collect);
    CHECK(world.ecs().get<GoodsStateComponent>(goods).collector == member(world, 2));
    CHECK(branch.ecs().get<GoodsStateComponent>(goods).collector == member(branch, 2));
}

TEST_CASE("party room spawn: single anchor forms deterministic in-bounds formations for one, two and four heroes")
{
    for (const uint32_t count : {1u, 2u, 4u})
    {
        World first = makeParty(count, 101, false, false, false);
        World second = makeParty(count, 101, false, false, false);
        CHECK(first.setup().copyId == 101);
        CHECK(room::rules::selectedStage(first)->id == 40101);
        const auto& authoredRoom = first.ecs().singleton<Room>().config;
        REQUIRE(authoredRoom.id == 2010101);
        REQUIRE(authoredRoom.actorPosX == std::vector<int32_t>{134});
        REQUIRE(authoredRoom.actorPosZ == std::vector<int32_t>{130});
        REQUIRE(first.hash() == second.hash());
        REQUIRE(first.ecs().singleton<MapRegion>().moveRanges.size() == 1);
        const auto& range = first.ecs().singleton<MapRegion>().moveRanges.front();
        std::vector<FixedVec3> positions;
        for (uint32_t slot = 0; slot < count; ++slot)
        {
            const Entity firstEntity = member(first, slot);
            const Entity secondEntity = member(second, slot);
            const auto& position = first.ecs().get<TransformComponent>(firstEntity).position;
            const auto& replayed = second.ecs().get<TransformComponent>(secondEntity).position;
            CHECK(position.x == replayed.x);
            CHECK(position.z == replayed.z);
            CHECK(position.x != Fixed{});
            CHECK(position.z != Fixed{});
            if (slot == 0)
            {
                CHECK(position.x == Fixed::fromInt(134));
                CHECK(position.z == Fixed::fromInt(130));
            }
            const auto& body = first.ecs().get<HitboxesComponent>(firstEntity);
            const Fixed halfDepth = std::max(body.radius, body.depth / Fixed::fromInt(2));
            CHECK(position.x - body.radius >= range.x);
            CHECK(position.x + body.radius <= range.x + range.width);
            CHECK(position.z - halfDepth >= range.y);
            CHECK(position.z + halfDepth <= range.y + range.height);
            CHECK(std::find_if(positions.begin(), positions.end(), [&](const FixedVec3& other) {
                      return other.x == position.x && other.z == position.z;
                  }) == positions.end());
            positions.push_back(position);
        }
        CHECK(first.hash() == second.hash());
        auto reversedSetup = first.setup();
        std::reverse(reversedSetup.players.begin(), reversedSetup.players.end());
        World reversed;
        REQUIRE(bootstrapBattle(reversed, reversedSetup).size() == count);
        for (uint32_t slot = 0; slot < count; ++slot)
        {
            const auto& original = first.ecs().get<TransformComponent>(member(first, slot)).position;
            const auto& reordered = reversed.ecs().get<TransformComponent>(member(reversed, slot)).position;
            CHECK(original.x == reordered.x);
            CHECK(original.z == reordered.z);
        }
        Replay replay;
        replay.setup = first.setup();
        replay.frames.push_back(FrameInput{1, {}, {}, {}});
        World replayed;
        REQUIRE(bootstrapBattle(replayed, replay.setup).size() == count);
        CHECK(replayed.hash() == first.hash());
        replayed.tick(replay.frames.front());
        replay.finalWorldHash = replayed.hash();
        ByteBuffer replayBytes;
        replay.serialize(replayBytes);
        replayBytes.resetPosition();
        Replay decoded;
        std::string replayError;
        REQUIRE(decoded.deserialize(replayBytes, replay.configSchemaHash, replayError));
        World replayBranch;
        REQUIRE(bootstrapBattle(replayBranch, decoded.setup).size() == count);
        replayBranch.tick(decoded.frames.front());
        CHECK(replayBranch.hash() == decoded.finalWorldHash);
        World restoredWorld = restored(first);
        CHECK(restoredWorld.hash() == first.hash());
        for (uint32_t slot = 0; slot < count; ++slot)
        {
            const auto& replayed = restoredWorld.ecs().get<TransformComponent>(member(restoredWorld, slot)).position;
            const auto& original = first.ecs().get<TransformComponent>(member(first, slot)).position;
            CHECK(replayed.x == original.x);
            CHECK(replayed.y == original.y);
            CHECK(replayed.z == original.z);
        }
    }
}

TEST_CASE("party room spawn: fully authored positions and PvP formation remain unchanged")
{
    loadAssets();
    test::ScopedConfigOverride room(conf::Config::instance().get<conf::RoomConfig>(2010101));
    room.value().actorPosX = {300, 1400};
    room.value().actorPosZ = {120, 150};
    room.value().actorVectorX = {1};
    WorldSetup setup;
    setup.seed = 719;
    setup.roomId = 2010101;
    setup.players.clear();
    for (uint32_t slot = 0; slot < 2; ++slot)
    {
        auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
        player.slot = slot;
        player.level = 1;
        player.camp = static_cast<int32_t>(EntityCamp::Our);
        setup.players.push_back(player);
    }
    World authored;
    REQUIRE(bootstrapBattle(authored, setup).size() == 2);
    CHECK(authored.ecs().get<TransformComponent>(member(authored, 0)).position.x == Fixed::fromInt(300));
    CHECK(authored.ecs().get<TransformComponent>(member(authored, 0)).position.z == Fixed::fromInt(120));
    CHECK(authored.ecs().get<TransformComponent>(member(authored, 1)).position.x == Fixed::fromInt(1400));
    CHECK(authored.ecs().get<TransformComponent>(member(authored, 1)).position.z == Fixed::fromInt(150));

    setup.pvp = true;
    World pvp;
    REQUIRE(bootstrapBattle(pvp, setup).size() == 2);
    const auto& first = pvp.ecs().get<TransformComponent>(member(pvp, 0)).position;
    const auto& second = pvp.ecs().get<TransformComponent>(member(pvp, 1)).position;
    CHECK(first.x == Fixed::fromInt(1900));
    CHECK(first.z == Fixed::fromInt(200));
    CHECK(second.x == Fixed::fromInt(1900));
    CHECK(second.z == Fixed::fromInt(150));
}

TEST_CASE("party room spawn: inconsistent party anchor arrays are rejected before room entry")
{
    loadAssets();
    test::ScopedConfigOverride room(conf::Config::instance().get<conf::RoomConfig>(2010101));
    room.value().actorPosX = {134, 700};
    room.value().actorPosZ = {130};
    room.value().actorVectorX = {1};
    WorldSetup setup;
    setup.seed = 811;
    setup.roomId = 2010101;
    for (uint32_t slot = 0; slot < 2; ++slot)
    {
        auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
        player.slot = slot;
        player.level = 1;
        setup.players.push_back(player);
    }
    World world;
    CHECK(bootstrapBattle(world, setup).empty());
    CHECK_FALSE(world.ecs().singleton<Room>().enabled);
}

TEST_CASE("party room spawn: invalid geometry is rejected by the pure placement query")
{
    World world = makeParty(2, 101, false, false, false);
    auto config = world.ecs().singleton<Room>().config;
    SUBCASE("missing anchor") { config.actorPosX.clear(); }
    SUBCASE("invalid facing") { config.actorVectorX = {0}; }
    SUBCASE("anchor outside walkable area") { config.actorPosX = {-1000}; }
    SUBCASE("duplicate authored anchors")
    {
        config.actorPosX = {134, 134};
        config.actorPosZ = {130, 130};
    }
    SUBCASE("missing walkable rectangles") { world.ecs().singleton<MapRegion>().moveRanges.clear(); }
    SUBCASE("nonpositive walkable rectangle")
    {
        world.ecs().singleton<MapRegion>().moveRanges.front().width = {};
    }
    SUBCASE("anchor fits centers but not role footprints")
    {
        world.ecs().singleton<MapRegion>().moveRanges = {{"133"_fx, "129"_fx, "2"_fx, "2"_fx}};
    }
    const uint64_t before = world.hash();
    std::vector<room::rules::PlayerRoomSpawn> spawns;
    std::string error;
    CHECK_FALSE(room::rules::queryPvePlayerSpawns(world, config, spawns, error));
    CHECK_FALSE(error.empty());
    CHECK(spawns.empty());
    CHECK(world.hash() == before);
}

TEST_CASE("party room transfer: two and four heroes form around the actual portal destination")
{
    for (const uint32_t count : {2u, 4u})
    {
        World world = makeParty(count, 101, false, false, false);
        test::ScopedConfigOverride target(conf::Config::instance().get<conf::RoomConfig>(2010102));
        target.value().mapKey = world.ecs().singleton<MapRegion>().mapKey;
        // 目的地覆盖初始出生配置；不能拆房后又按无关入口重新校验。
        target.value().actorPosX.clear();
        target.value().actorPosZ.clear();
        const FixedVec3 arrival{"900"_fx, "7"_fx, "130"_fx};
        const Entity portal = transferPortal(world, target.value().id, arrival);
        World branch = restored(world);
        tick(world);
        tick(branch);
        CHECK(world.hash() == branch.hash());
        CHECK(world.ecs().singleton<Room>().enabled);
        CHECK(world.ecs().singleton<Room>().roomId == target.value().id);
        CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 1);
        CHECK_FALSE(world.ecs().alive(portal));
        std::vector<FixedVec3> occupied;
        for (uint32_t slot = 0; slot < count; ++slot)
        {
            const Entity entity = member(world, slot);
            const auto& transform = world.ecs().get<TransformComponent>(entity);
            const auto& body = world.ecs().get<HitboxesComponent>(entity);
            const Fixed halfDepth = std::max(body.radius, body.depth / Fixed::fromInt(2));
            const auto& position = transform.position;
            CHECK(transform.towardX == -1);
            CHECK(position.y == arrival.y);
            CHECK(position.x != Fixed{});
            CHECK(position.z != Fixed{});
            if (slot == 0)
            {
                CHECK(position.x == arrival.x);
                CHECK(position.z == arrival.z);
            }
            const auto& ranges = world.ecs().singleton<MapRegion>().moveRanges;
            CHECK(std::any_of(ranges.begin(), ranges.end(), [&](const MoveRange& range) {
                return position.x - body.radius >= range.x && position.x + body.radius <= range.x + range.width &&
                       position.z - halfDepth >= range.y && position.z + halfDepth <= range.y + range.height;
            }));
            CHECK(std::none_of(occupied.begin(), occupied.end(), [&](const FixedVec3& other) {
                return other.x == position.x && other.z == position.z;
            }));
            occupied.push_back(position);
        }
        runRoomTransfer(world);
        CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 1);
        World afterTransfer = restored(world);
        CHECK(afterTransfer.hash() == world.hash());
    }
}

TEST_CASE("party room transfer: invalid arrival cancels before teardown and key spend then permits a valid retry")
{
    bool missingGeometry = false;
    SUBCASE("outside target bounds") {}
    SUBCASE("target has no walkable geometry") { missingGeometry = true; }
    for (const uint32_t count : {2u, 4u})
    {
        World world = makeParty(count, 101, false, false, false);
        test::ScopedConfigOverride target(conf::Config::instance().get<conf::RoomConfig>(2010102));
        const std::string validMap = world.ecs().singleton<MapRegion>().mapKey;
        target.value().mapKey = missingGeometry ? std::string{} : validMap;
        const FixedVec3 arrival = missingGeometry ? FixedVec3{"900"_fx, {}, "130"_fx} : FixedVec3{};
        const Entity portal = transferPortal(world, target.value().id, arrival);
        World expected = world.clone();
        // 失败只消费请求并退出本轮传送；整个世界除此之外逐字节保持。
        auto& expectedRoom = expected.ecs().singleton<Room>();
        expectedRoom.transferRoom = 0;
        expectedRoom.transferPosition = {};
        expectedRoom.transferToward = 1;
        expectedRoom.transferKeyCost = 0;
        room::rules::cancelPortalTransfers(expected);
        runRoomTransfer(world);
        CHECK(world.hash() == expected.hash());
        CHECK(world.ecs().singleton<Room>().roomId == 2010101);
        CHECK(world.ecs().singleton<Room>().enabled);
        CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 3);
        CHECK(world.ecs().alive(portal));
        CHECK(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
        runRoomTransfer(world);
        CHECK(world.hash() == expected.hash());

        target.value().mapKey = validMap;
        auto& state = world.ecs().get<PortalStateComponent>(portal);
        const FixedVec3 retry{"900"_fx, {}, "130"_fx};
        state.destination = retry;
        state.phase = PortalPhase::Transfer;
        runRoomTransfer(world);
        REQUIRE(world.ecs().singleton<Room>().transferRoom == target.value().id);
        // 同地图换房也要刷新进入帧，区分请求帧和实际提交帧。
        ++world.ecs().singleton<WorldClock>().frame;
        runRoomTransfer(world);
        CHECK(world.ecs().singleton<Room>().enabled);
        CHECK(world.ecs().singleton<Room>().roomId == target.value().id);
        CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 1);
        CHECK(world.ecs().singleton<MapRegion>().enteredFrame == world.frame());
        CHECK_FALSE(world.ecs().alive(portal));
        for (uint32_t slot = 0; slot < count; ++slot)
        {
            const auto& transform = world.ecs().get<TransformComponent>(member(world, slot));
            CHECK(transform.towardX == -1);
            CHECK(transform.vectorX == "-1"_fx);
            CHECK(transform.position.y == retry.y);
            if (slot == 0)
            {
                CHECK(transform.position.x == retry.x);
                CHECK(transform.position.z == retry.z);
            }
        }
        runRoomTransfer(world);
        CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 1);
    }
}

TEST_CASE("party room transfer: solo and PvP keep exact authored arrivals without new footprint restrictions")
{
    bool pvp = false;
    SUBCASE("solo") {}
    SUBCASE("PvP") { pvp = true; }
    World base = makeParty(pvp ? 2u : 1u, 0, false, false, false);
    World world;
    auto setup = base.setup();
    setup.pvp = pvp;
    REQUIRE(bootstrapBattle(world, setup).size() == setup.players.size());
    test::ScopedConfigOverride target(conf::Config::instance().get<conf::RoomConfig>(2010102));
    target.value().mapKey = base.ecs().singleton<MapRegion>().mapKey;
    // 作者边缘坐标可保持旧语义，不要求容纳新多人队形的完整脚印。
    const FixedVec3 arrival{"49"_fx, "5"_fx, "28"_fx};
    transferPortal(world, target.value().id, arrival);
    runRoomTransfer(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == target.value().id);
    CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 1);
    for (const auto& [slot, entity] : world.ecs().singleton<PlayerSlots>().entities)
    {
        (void)slot;
        const auto& transform = world.ecs().get<TransformComponent>(entity);
        CHECK(transform.position.x == arrival.x);
        CHECK(transform.position.y == arrival.y);
        CHECK(transform.position.z == arrival.z);
        CHECK(transform.towardX == -1);
    }
}

TEST_CASE("party room spawn: authored solo entries do not gain party geometry restrictions")
{
    loadAssets();
    World seed = makeParty(1, 101, false, false, false);
    for (const auto& row : conf::Config::instance().table<conf::RoomConfig>())
    {
        if (row.actorPosX.empty() || row.actorPosZ.empty())
            continue;
        std::vector<room::rules::PlayerRoomSpawn> placements;
        std::string error;
        REQUIRE(room::rules::queryPvePlayerSpawns(seed, row, placements, error));
        REQUIRE(placements.size() == 1);
        CHECK(placements[0].position.x == Fixed::fromInt(row.actorPosX[0]));
        CHECK(placements[0].position.z == Fixed::fromInt(row.actorPosZ[0]));
        const int32_t authoredFacing = row.actorVectorX.empty() ? 1 : row.actorVectorX[0];
        CHECK(placements[0].toward == (authoredFacing < 0 ? -1 : 1));
    }
}

TEST_CASE("party participant removal: one two and four player rosters retain initial setup and monster facts")
{
    for (const uint32_t count : {1u, 2u, 4u})
    {
        World world = makeParty(count, 101);
        const uint32_t removedSlot = count - 1;
        const Entity removed = member(world, removedSlot);
        const uint64_t setupHash = hashCanonical(world.setup());
        std::vector<std::pair<Entity, uint64_t>> monsters;
        world.ecs().each<IdentityComponent, StatsComponent, HealthComponent>(
            [&](Entity entity, const IdentityComponent& identity, const StatsComponent& stats, const HealthComponent& health) {
                if (identity.roleType >= EntityRoleType::kMonster && identity.roleType <= EntityRoleType::kBoss)
                    monsters.push_back({entity, hashCanonical(std::array{hashCanonical(identity), hashCanonical(stats), hashCanonical(health)})});
            });
        REQUIRE_FALSE(monsters.empty());
        World baseline = world.clone();
        FrameInput input{world.frame() + 1, {}, {}, {}};
        input.systemCommands.push_back(RemoveParticipantCommand{removedSlot});
        world.tick(input);
        baseline.tick(FrameInput{baseline.frame() + 1, {}, {}, {}});
        CHECK_FALSE(world.ecs().alive(removed));
        CHECK(view::playerEntity(world, removedSlot).value == 0);
        CHECK(view::hotbarRows(world, removed).empty());
        CHECK(world.ecs().singleton<PlayerSlots>().entities.size() == count - 1);
        CHECK(hashCanonical(world.setup()) == setupHash);
        CHECK(world.setup().players.size() == count);
        CHECK_FALSE(world.ecs().singleton<Room>().returnToTown);
        CHECK_FALSE(world.ecs().singleton<Room>().failure);
        for (const auto& [entity, originalHash] : monsters)
        {
            CHECK(world.ecs().alive(entity));
            const auto facts = std::array{hashCanonical(world.ecs().get<IdentityComponent>(entity)),
                hashCanonical(world.ecs().get<StatsComponent>(entity)), hashCanonical(world.ecs().get<HealthComponent>(entity))};
            CHECK(hashCanonical(facts) == originalHash);
            CHECK(hashCanonical(facts) == hashCanonical(std::array{hashCanonical(baseline.ecs().get<IdentityComponent>(entity)),
                  hashCanonical(baseline.ecs().get<StatsComponent>(entity)), hashCanonical(baseline.ecs().get<HealthComponent>(entity))}));
        }
        World restoredWorld = restored(world);
        World expected = world.clone();
        FrameInput repeated{world.frame() + 1, {}, {}, {}};
        repeated.systemCommands = {RemoveParticipantCommand{removedSlot}, RemoveParticipantCommand{999}};
        world.tick(repeated);
        restoredWorld.tick(repeated);
        tick(expected);
        CHECK(world.hash() == expected.hash());
        CHECK(world.hash() == restoredWorld.hash());
        if (count > 1)
        {
            FrameInput move{world.frame() + 1, {}, {}, {}};
            PlayerInput player;
            player.slot = 0;
            player.direction = InputDirection::Right;
            move.players.push_back(player);
            world.tick(move);
            CHECK(world.ecs().get<PlayerInputStateComponent>(member(world, 0)).direction == InputDirection::Right);
            CHECK_FALSE(failed(world));
        }
    }
}

TEST_CASE("party participant removal: authoritative command transports and replays identically")
{
    World source = makeParty(4, 101, false, false, false);
    Replay replay;
    replay.setup = source.setup();
    FrameInput input{1, {}, {RemoveParticipantCommand{2}}, {}};
    FrameInput decodedInput;
    REQUIRE(net::decodeFrameInput(net::encodeFrameInput(input), decodedInput));
    REQUIRE(std::holds_alternative<RemoveParticipantCommand>(decodedInput.systemCommands.front()));
    source.tick(decodedInput);
    replay.frames.push_back(input);
    replay.finalWorldHash = source.hash();
    ByteBuffer bytes;
    replay.serialize(bytes);
    bytes.resetPosition();
    Replay decoded;
    std::string error;
    REQUIRE(decoded.deserialize(bytes, replay.configSchemaHash, error));
    World replayed;
    REQUIRE(bootstrapBattle(replayed, decoded.setup).size() == 4);
    replayed.tick(decoded.frames.front());
    CHECK(replayed.hash() == decoded.finalWorldHash);
    CHECK(view::playerEntity(replayed, 2).value == 0);
    CHECK(replayed.setup().players.size() == 4);
    net::LockstepAuthority authority(replay.setup);
    REQUIRE(authority.bootstrapped());
    authority.releaseSlot(2);
    REQUIRE(authority.submitSystem(1, RemoveParticipantCommand{2}));
    authority.step();
    CHECK(view::playerEntity(authority.world(), 2).value == 0);
    CHECK(authority.world().hash() == replayed.hash());
}

TEST_CASE("party participant removal: remaining heroes win and removal of the last survivor rechecks wipe")
{
    bool removeSurvivor = false;
    SUBCASE("remaining player clears the room") {}
    SUBCASE("last survivor leaves a dead teammate") { removeSurvivor = true; }
    World world = makeParty(2);
    if (removeSurvivor)
    {
        kill(world, 1);
        completeDeath(world, 1);
        REQUIRE_FALSE(failed(world));
    }
    FrameInput input{world.frame() + 1, {}, {RemoveParticipantCommand{0}}, {}};
    world.tick(input);
    if (removeSurvivor)
    {
        tick(world, 4);
        CHECK(world.ecs().singleton<Room>().failure);
        return;
    }
    REQUIRE_FALSE(failed(world));
    std::vector<Entity> enemies;
    world.ecs().each<IdentityComponent, HealthComponent>(
        [&](Entity entity, const IdentityComponent& identity, const HealthComponent&) {
            if (identity.roleType >= EntityRoleType::kMonster && identity.roleType <= EntityRoleType::kBoss)
                enemies.push_back(entity);
        });
    for (const Entity enemy : enemies)
        health::rules::applyDelta(world, enemy, -world.ecs().get<HealthComponent>(enemy).hp,
                                  HpCause::Hit, member(world, 1), {});
    tick(world, 360);
    CHECK(world.ecs().singleton<Room>().victory);
    CHECK_FALSE(world.ecs().singleton<Room>().failure);
}

TEST_CASE("party participant removal: transformed bodies and owned entities disappear in the same authoritative frame")
{
    World world = makeParty(2, 101);
    const Entity hero = member(world, 1);
    const Entity form = world.ecs().create();
    IdentityComponent formIdentity = world.ecs().get<IdentityComponent>(hero);
    world.ecs().add(form, formIdentity);
    world.ecs().add(form, InactiveComponent{});
    TransformLinkComponent link;
    link.members = {hero, form};
    world.ecs().add(hero, link);
    world.ecs().add(form, link);
    const Entity summon = world.ecs().create();
    IdentityComponent summonIdentity;
    summonIdentity.roleType = EntityRoleType::kSummon;
    summonIdentity.owner = hero;
    summonIdentity.rootOwner = hero;
    world.ecs().add(summon, summonIdentity);
    const Entity child = world.ecs().create();
    IdentityComponent childIdentity;
    childIdentity.kind = SpawnKind::Effect;
    childIdentity.owner = summon;
    world.ecs().add(child, childIdentity);
    FrameInput input{world.frame() + 1, {}, {RemoveParticipantCommand{1}}, {}};
    world.tick(input);
    for (const Entity entity : {hero, form, summon, child})
        CHECK_FALSE(world.ecs().alive(entity));
    CHECK(world.ecs().alive(member(world, 0)));
    CHECK_FALSE(failed(world));
}

TEST_CASE("party participant removal: PvP ignores the PvE map removal command")
{
    World base = makeParty(2, 0, false, false, false);
    auto setup = base.setup();
    setup.pvp = true;
    World world;
    REQUIRE(bootstrapBattle(world, setup).size() == 2);
    World baseline = world.clone();
    world.tick(FrameInput{1, {}, {RemoveParticipantCommand{1}}, {}});
    baseline.tick(FrameInput{1, {}, {}, {}});
    CHECK(world.hash() == baseline.hash());
    CHECK(view::playerEntity(world, 1).value != 0);
}

TEST_CASE("party participant removal: replay v24 rejects v23 and frame validation preserves idempotent removals")
{
    FrameInput input{1, {}, {RemoveParticipantCommand{2}, RemoveParticipantCommand{2},
                            RemoveParticipantCommand{std::numeric_limits<uint32_t>::max()}}, {}};
    CHECK(isValidFrameInput(input));
    FrameInput decodedInput;
    REQUIRE(net::decodeFrameInput(net::encodeFrameInput(input), decodedInput));
    REQUIRE(decodedInput.systemCommands.size() == 3);
    CHECK(std::get<RemoveParticipantCommand>(decodedInput.systemCommands.back()).slot ==
          std::numeric_limits<uint32_t>::max());
    // 既有索引不移动；新增标签后只有新版读取器具有完整命令域。
    CHECK(SystemCommand{ReviveCommand{}}.index() == 0);
    CHECK(SystemCommand{StoryResumeCommand{}}.index() == 5);
    CHECK(SystemCommand{RemoveParticipantCommand{}}.index() == 6);
    CHECK(kReplayVersion == 24);
    Replay replay;
    replay.frames.push_back(input);
    ByteBuffer bytes;
    replay.serialize(bytes);
    bytes.resetPosition();
    Replay decoded;
    std::string error;
    REQUIRE(decoded.deserialize(bytes, replay.configSchemaHash, error));
    REQUIRE(decoded.frames.front().systemCommands.size() == 3);
    bytes.resetPosition(4);
    bytes.writeUint32(23);
    bytes.resetPosition();
    CHECK_FALSE(decoded.deserialize(bytes, replay.configSchemaHash, error));
    CHECK(error == "Unsupported or truncated replay header");
}
