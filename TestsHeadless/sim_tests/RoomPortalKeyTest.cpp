#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>

using namespace mugen;
using namespace mugen::sim;
using Room = mugen::sim::RoomState;

namespace
{
// 真实资源负责角色动作、身体框和物品收集尾段。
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

World makeWorld(int32_t copyId = 101, bool twoHeroes = false)
{
    loadAssets();
    const auto& config = conf::Config::instance();
    WorldSetup setup;
    setup.seed = 314159;
    setup.copyId = copyId;
    setup.roomId = config.get<conf::StageConfig>(config.get<conf::CopyConfig>(copyId).stageId).roomId;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.slot = 0;
    player.level = 1;
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    if (twoHeroes)
    {
        player.slot = 1;
        setup.players.push_back(player);
    }
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

Entity hero(const World& world, uint32_t slot = 0)
{
    return world.ecs().singleton<PlayerSlots>().entities.at(slot);
}

const CopyRunState& run(const World& world)
{
    return world.ecs().singleton<CopyRunState>();
}

void tick(World& world, int32_t count = 1)
{
    for (int32_t frame = 0; frame < count; ++frame)
        world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

void reachProcess(World& world)
{
    for (int32_t frame = 0; frame < 600 && !room::rules::isRoomVisited(world, world.ecs().singleton<Room>().roomId); ++frame)
        tick(world);
    REQUIRE(room::rules::isRoomVisited(world, world.ecs().singleton<Room>().roomId));
}

// 通过统一生命边界击败敌人，死亡与清场仍由正常调度完成。
void clearEnemies(World& world)
{
    std::vector<Entity> targets;
    const auto hostile = world.ecs().get<IdentityComponent>(hero(world)).hostileMask;
    world.ecs().each<IdentityComponent, HealthComponent>(
        [&](Entity entity, const IdentityComponent& identity, const HealthComponent& health) {
            if (identity.kind == SpawnKind::Role && hasAny(hostile, identity.camp) && !health.dead &&
                !world.ecs().has<InactiveComponent>(entity) && !world.ecs().has<DespawningComponent>(entity))
                targets.push_back(entity);
        });
    for (const Entity entity : targets)
    {
        health::rules::applyDelta(world, entity, -world.ecs().get<HealthComponent>(entity).hp,
                                 HpCause::Hit, hero(world), {});
        REQUIRE(world.ecs().get<HealthComponent>(entity).dead);
    }
}

void finishVictory(World& world)
{
    for (int32_t frame = 0; frame < 900 && world.ecs().singleton<Room>().state != mugen::RoomState::End; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::End);
    REQUIRE(world.ecs().singleton<Room>().victory);
    REQUIRE_FALSE(world.ecs().singleton<Room>().failure);
}

// 房间等待期间将英雄保持在门体积外，避免开门后产生意外回程请求。
void moveHeroAwayFromPortals(World& world)
{
    world.ecs().get<TransformComponent>(hero(world)).position = {"950"_fx, {}, "600"_fx};
}

// 自然副本路径等待胜利时保持英雄远离门；真正传送仍通过物理接触完成。
void finishCopy306Victory(World& world)
{
    moveHeroAwayFromPortals(world);
    finishVictory(world);
}

void clearRoom(World& world)
{
    reachProcess(world);
    moveHeroAwayFromPortals(world);
    clearEnemies(world);
    finishVictory(world);
}

Entity portalTo(const World& world, int32_t target)
{
    Entity result;
    world.ecs().each<PortalStateComponent>([&](Entity entity, const PortalStateComponent& portal) {
        if (result.value == 0 && portal.roomId == target)
            result = entity;
    });
    REQUIRE(result.value != 0);
    return result;
}

Entity placedGoods(const World& world, uint32_t index = 0)
{
    Entity result;
    const RoomPlacement expected{world.ecs().singleton<Room>().roomId, RoomPlacementKind::Goods, index};
    world.ecs().each<RoomPlacementComponent>([&](Entity entity, const RoomPlacementComponent& component) {
        if (component.placement == expected)
            result = entity;
    });
    return result;
}

// 只移动角色位置，P6 身体采样与 P8.3 三轴接触来自真实完整帧。
void collect(World& world, Entity goods)
{
    REQUIRE(world.ecs().alive(goods));
    REQUIRE(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Idle);
    world.ecs().get<TransformComponent>(hero(world)).position = world.ecs().get<TransformComponent>(goods).position;
    tick(world);
    REQUIRE(world.ecs().alive(goods));
    REQUIRE(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Collect);
    CHECK(world.ecs().get<GoodsStateComponent>(goods).collector == hero(world));
    CHECK_FALSE(world.ecs().has<DespawningComponent>(goods));
    CHECK(world.ecs().get<MotionStateComponent>(goods).motionName == "death");
}

// 接触帧仅捕获请求；下一完整帧的 P12 才进入和扣款。
void startTransfer(World& world, int32_t target, int32_t cost)
{
    const Entity portal = portalTo(world, target);
    const auto state = world.ecs().get<PortalStateComponent>(portal);
    REQUIRE(state.phase == PortalPhase::Active);
    REQUIRE(room::rules::queryPortalAdmission(world, state, PortalPhase::Active).keyCost == cost);
    const int32_t origin = world.ecs().singleton<Room>().roomId;
    const int32_t keys = run(world).portalKeys;
    world.ecs().get<TransformComponent>(hero(world)).position = world.ecs().get<TransformComponent>(portal).position;
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == origin);
    REQUIRE(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Transfer);
    REQUIRE(world.ecs().singleton<Room>().transferRoom == target);
    CHECK(world.ecs().singleton<Room>().transferKeyCost == cost);
    CHECK(run(world).portalKeys == keys);
    CHECK(world.ecs().singleton<Room>().transferToward == state.toward);
    CHECK(world.ecs().singleton<Room>().transferPosition.x == state.destination.x);
    CHECK(world.ecs().singleton<Room>().transferPosition.z == state.destination.z);
}

void transfer(World& world, int32_t target, int32_t cost = 0)
{
    const auto state = world.ecs().get<PortalStateComponent>(portalTo(world, target));
    const int32_t keys = run(world).portalKeys;
    startTransfer(world, target, cost);
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == target);
    CHECK(run(world).portalKeys == keys - cost);
    CHECK(world.ecs().singleton<Room>().transferRoom == 0);
    CHECK(world.ecs().singleton<Room>().transferKeyCost == 0);
    CHECK(world.ecs().singleton<MapRegion>().enteredFrame == world.frame());
    CHECK(world.ecs().singleton<MapRegion>().mapKey == conf::Config::instance().get<conf::RoomConfig>(target).mapKey);
    const auto transform = world.ecs().get<TransformComponent>(hero(world));
    CHECK(transform.position.x == state.destination.x);
    CHECK(transform.position.y == state.destination.y);
    CHECK(transform.position.z == state.destination.z);
    CHECK(transform.towardX == state.toward);
    // 回房抵达坐标可能已与回程门交叠；完成目标断言后跨深度移出门区。
    moveHeroAwayFromPortals(world);
}

std::vector<Entity> population(const World& world)
{
    std::vector<Entity> entities;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent&) { entities.push_back(entity); });
    return entities;
}

// 特殊成本和授予量只由作用域配置行提供，不声称是自然内容路径。
class PortalFixture
{
public:
    PortalFixture()
        : m_origin(roomRow(2010101)), m_destination(roomRow(2010102)),
          m_goods(conf::Config::instance().get<conf::GoodsConfig>(
              conf::Config::instance().goodsDropId(conf::GoodsDropRole::HpPotion)))
    {
        const int32_t portalId = m_origin.value().portalIds.at(0);
        configure(m_origin.value(), 2010102, portalId);
        configure(m_destination.value(), 2010101, portalId);
        auto& goods = m_goods.value();
        goods.portalKey = 1;
        goods.buffId = -1;
        goods.specialabilityId = -1;
        goods.summonId = -1;
        goods.relativePosition = {0, 0, 0};
        m_origin.value().goodIds = {goods.id};
        m_origin.value().goodPos = {{600, 130}};
        m_origin.value().goodVectorX = {1};
    }

    conf::RoomConfig& origin() { return m_origin.value(); }
    conf::RoomConfig& destination() { return m_destination.value(); }
    conf::GoodsConfig& goods() { return m_goods.value(); }

private:
    static const conf::RoomConfig& roomRow(int32_t id)
    {
        loadAssets();
        return conf::Config::instance().get<conf::RoomConfig>(id);
    }

    static void configure(conf::RoomConfig& row, int32_t target, int32_t portalId)
    {
        row.roomType = EnumRoomType::Normal;
        row.battleRuleType = static_cast<int32_t>(EnumBattleRule::None);
        row.battleRuleParam.clear();
        row.monsterIds.clear();
        row.obstacleIds.clear();
        row.goodIds.clear();
        row.actorBuffIds.clear();
        row.actorPosX = {300, 1400};
        row.actorPosZ = {130, 130};
        row.actorVectorX = {1, 1};
        row.isWarning = {0, 0};
        row.portalIds = {portalId};
        row.portalPosX = {1700};
        row.portalPosZ = {130};
        row.portalDestType = {PortalTransferType::Room};
        // 后续候选不改变首个目标、落点和朝向的配置语义。
        row.portalDestRoomIds = {{target, 2021403}};
        row.portalDestPosX = {{300, 900}};
        row.portalDestPosZ = {{130, 190}};
        row.portalDestVectorX = {{-1, 1}};
        row.portalLimitType = {static_cast<int32_t>(PortalLimitType::Key)};
        row.portalLimitValue = {3};
    }

    test::ScopedConfigOverride<conf::RoomConfig> m_origin;
    test::ScopedConfigOverride<conf::RoomConfig> m_destination;
    test::ScopedConfigOverride<conf::GoodsConfig> m_goods;
};

// 用两条重叠 Damage 轨道让真实 P6 采样出重复身体框，不手写 ContactEvent 或运行时碰撞框。
class OverlappingBodies
{
public:
    explicit OverlappingBodies(const World& world)
    {
        const auto& motion = world.ecs().get<MotionStateComponent>(hero(world));
        const auto* original = AvatarAssetCache::getInstance()->getMotionMap(motion.motionFile);
        REQUIRE(original != nullptr);
        m_timeline.duration = 1000;
        CombatKey key;
        key.hasBox = true;
        key.box.pos = {-100, -100, 0};
        key.box.size = {200, 200, 300};
        CombatTrack track;
        track.kind = CombatTrackKind::Damage;
        track.keys.push_back(key);
        m_timeline.tracks = {track, track};
        MotionDef stand;
        stand.name = "stand";
        stand.entries.push_back({"stand", MotionEntryType::kSpine, "stand", "portal-overlap.box"});
        MotionMap map;
        map.defs.push_back(stand);
        REQUIRE(map.bindTimelines([&](const std::string&) { return &m_timeline; }));
        m_motion.emplace(*original);
        m_motion->value() = std::move(map);
    }

private:
    CombatTimeline m_timeline;
    std::optional<test::ScopedConfigOverride<MotionMap>> m_motion;
};

void checkRng(const World& first, const World& second)
{
    auto a = first.ecs().singleton<RngState>().random;
    auto b = second.ecs().singleton<RngState>().random;
    ByteBuffer aBytes, bBytes;
    BinaryWriter aWriter(aBytes), bWriter(bBytes);
    aWriter.write(a);
    bWriter.write(b);
    aWriter.finish();
    bWriter.finish();
    REQUIRE(aBytes.len() == bBytes.len());
    CHECK(std::memcmp(aBytes.data(), bBytes.data(), aBytes.len()) == 0);
    CHECK(a.next() == b.next());
}
}  // namespace

TEST_CASE("RoomPortalKey: real copy306 earns one key spends after P12 and revisits its key door free")
{
    World world = makeWorld(306);
    REQUIRE(world.ecs().singleton<Room>().roomId == 2021401);
    clearRoom(world);
    transfer(world, 2021403);
    clearRoom(world);
    transfer(world, 2021404);
    reachProcess(world);
    const Entity goods = placedGoods(world);
    REQUIRE(goods.value != 0);
    REQUIRE(world.ecs().get<GoodsStateComponent>(goods).configId == 24);
    REQUIRE(conf::Config::instance().get<conf::GoodsConfig>(24).portalKey == 1);
    CHECK(run(world).portalKeys == 0);
    collect(world, goods);
    CHECK(run(world).portalKeys == 1);
    CHECK(room::rules::isPlacementReleased(world, {2021404, RoomPlacementKind::Goods, 0}));
    tick(world);
    CHECK(run(world).portalKeys == 1);
    clearEnemies(world);
    finishCopy306Victory(world);
    // 2021404 的实际回程门先回到岔路 2021403。
    transfer(world, 2021403);
    finishCopy306Victory(world);
    transfer(world, 2021405);
    clearRoom(world);
    const auto keyDoor = world.ecs().get<PortalStateComponent>(portalTo(world, 2021402));
    CHECK(keyDoor.configId == 151);
    CHECK(keyDoor.limit == PortalLimitType::Key);
    CHECK(keyDoor.limitValue == 1);
    CHECK_FALSE(room::rules::isRoomVisited(world, 2021402));
    transfer(world, 2021402, 1);
    CHECK(run(world).portalKeys == 0);
    clearRoom(world);
    transfer(world, 2021405);
    finishCopy306Victory(world);
    REQUIRE(room::rules::isRoomVisited(world, 2021402));
    const auto& returnedDoor = world.ecs().get<PortalStateComponent>(portalTo(world, 2021402));
    CHECK(room::rules::queryPortalAdmission(world, returnedDoor, PortalPhase::Active).keyCost == 0);
    transfer(world, 2021402);
    finishCopy306Victory(world);
    transfer(world, 2021405);
    finishCopy306Victory(world);
    transfer(world, 2021403);
    finishCopy306Victory(world);
    transfer(world, 2021404);
    CHECK(placedGoods(world).value == 0);
    CHECK(run(world).portalKeys == 0);
    CHECK(run(world).releasedPlacements == std::vector<RoomPlacement>{{2021404, RoomPlacementKind::Goods, 0}});
    CHECK(run(world).elapsedSeconds > Fixed{});
    CHECK(run(world).usedRevives == 0);
}

TEST_CASE("RoomPortalKey: real copy306 key door stays blocked at zero after victory")
{
    World world = makeWorld(306);
    clearRoom(world);
    transfer(world, 2021403);
    clearRoom(world);
    transfer(world, 2021405);
    clearRoom(world);
    tick(world, 30);
    const Entity portal = portalTo(world, 2021402);
    REQUIRE(world.ecs().get<PortalStateComponent>(portal).limit == PortalLimitType::Key);
    REQUIRE(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
    REQUIRE(run(world).portalKeys == 0);
    const auto entities = population(world);
    const auto visited = run(world).visitedRooms;
    const auto enteredFrame = world.ecs().singleton<MapRegion>().enteredFrame;
    world.ecs().get<TransformComponent>(hero(world)).position = world.ecs().get<TransformComponent>(portal).position;
    tick(world, 3);
    CHECK(world.ecs().singleton<Room>().roomId == 2021405);
    CHECK(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
    CHECK(world.ecs().singleton<Room>().transferRoom == 0);
    CHECK(world.ecs().singleton<Room>().transferKeyCost == 0);
    CHECK(run(world).portalKeys == 0);
    CHECK(run(world).visitedRooms == visited);
    CHECK(run(world).releasedPlacements.empty());
    CHECK(population(world) == entities);
    CHECK(world.ecs().singleton<MapRegion>().enteredFrame == enteredFrame);
}

TEST_CASE("RoomPortalKey: scoped quantity three locks once across overlapping bodies second Hero and Collect tail")
{
    PortalFixture fixture;
    fixture.goods().portalKey = 3;
    World world = makeWorld(101, true);
    OverlappingBodies bodies(world);
    const Entity goods = placedGoods(world);
    REQUIRE(goods.value != 0);
    const auto position = world.ecs().get<TransformComponent>(goods).position;
    world.ecs().get<TransformComponent>(hero(world, 1)).position = position;
    collect(world, goods);
    CHECK(world.ecs().get<HitboxesComponent>(hero(world)).damage.size() == 2);
    CHECK(world.ecs().get<HitboxesComponent>(hero(world, 1)).damage.size() == 2);
    CHECK(run(world).portalKeys == 3);
    CHECK(run(world).releasedPlacements.size() == 1);
    REQUIRE(world.ecs().get<MotionStateComponent>(goods).completedLoops == 0);
    tick(world);
    REQUIRE(world.ecs().alive(goods));
    CHECK(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Collect);
    CHECK(world.ecs().get<GoodsStateComponent>(goods).collector == hero(world));
    CHECK(run(world).portalKeys == 3);
    CHECK(run(world).releasedPlacements.size() == 1);
    tick(world, 3);
    CHECK(run(world).portalKeys == 3);
    finishVictory(world);
    const Entity portal = portalTo(world, 2010102);
    CHECK(world.ecs().get<PortalStateComponent>(portal).limitValue == 3);
    transfer(world, 2010102, 3);
    CHECK(run(world).portalKeys == 0);
    CHECK(world.ecs().singleton<PlayerSlots>().entities.size() == 2);
    tick(world, 5);
    CHECK(run(world).portalKeys == 0);
}

TEST_CASE("RoomPortalKey: runtime key drop grants its quantity once without placement persistence")
{
    PortalFixture fixture;
    fixture.goods().portalKey = 3;
    fixture.origin().goodIds.clear();
    World world = makeWorld();
    world.ecs().get<TransformComponent>(hero(world)).position = {"1400"_fx, {}, "130"_fx};
    SpawnRequest request;
    request.kind = SpawnKind::Goods;
    request.configId = fixture.goods().id;
    request.position = {"600"_fx, {}, "130"_fx};
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(request);
    tick(world);
    Entity goods;
    world.ecs().each<GoodsStateComponent>([&](Entity entity, const GoodsStateComponent&) { goods = entity; });
    REQUIRE(goods.value != 0);
    REQUIRE(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Spurt);
    CHECK_FALSE(world.ecs().has<RoomPlacementComponent>(goods));
    CHECK(run(world).portalKeys == 0);
    for (int32_t frame = 0; frame < 120 && world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Spurt; ++frame)
        tick(world);
    REQUIRE(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Idle);
    CHECK(run(world).portalKeys == 0);
    collect(world, goods);
    CHECK(run(world).portalKeys == 3);
    CHECK(run(world).releasedPlacements.empty());
    tick(world, 60);
    CHECK(run(world).portalKeys == 3);
    CHECK(run(world).releasedPlacements.empty());
    CHECK_FALSE(world.ecs().alive(goods));
}

TEST_CASE("RoomPortalKey: scoped cost three rejects zero or one key without transfer or population changes")
{
    bool earnOne = false;
    SUBCASE("zero keys") {}
    SUBCASE("one key is insufficient for three") { earnOne = true; }
    PortalFixture fixture;
    World world = makeWorld();
    if (earnOne)
        collect(world, placedGoods(world));
    finishVictory(world);
    tick(world, 60);
    const Entity portal = portalTo(world, 2010102);
    const auto entities = population(world);
    const auto visited = run(world).visitedRooms;
    const auto released = run(world).releasedPlacements;
    const auto map = world.ecs().singleton<MapRegion>().mapKey;
    const auto frame = world.ecs().singleton<MapRegion>().enteredFrame;
    const auto clock = run(world).elapsedSeconds;
    world.ecs().get<TransformComponent>(hero(world)).position = world.ecs().get<TransformComponent>(portal).position;
    tick(world, 3);
    CHECK(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
    CHECK(world.ecs().singleton<Room>().roomId == 2010101);
    CHECK(world.ecs().singleton<Room>().transferRoom == 0);
    CHECK(world.ecs().singleton<Room>().transferKeyCost == 0);
    CHECK(run(world).portalKeys == (earnOne ? 1 : 0));
    CHECK(run(world).visitedRooms == visited);
    CHECK(run(world).releasedPlacements == released);
    CHECK(run(world).elapsedSeconds == clock + kLogicDtSec * "3"_fx);
    CHECK(population(world) == entities);
    CHECK(world.ecs().singleton<MapRegion>().mapKey == map);
    CHECK(world.ecs().singleton<MapRegion>().enteredFrame == frame);
}

TEST_CASE("RoomPortalKey: invalid destination is rejected by real contact before request and teardown")
{
    PortalFixture fixture;
    fixture.goods().portalKey = 3;
    fixture.origin().portalDestRoomIds = {{std::numeric_limits<int32_t>::max()}};
    World world = makeWorld();
    collect(world, placedGoods(world));
    finishVictory(world);
    tick(world, 60);
    const Entity portal = portalTo(world, std::numeric_limits<int32_t>::max());
    const auto entities = population(world);
    const auto visited = run(world).visitedRooms;
    const auto released = run(world).releasedPlacements;
    const auto enteredFrame = world.ecs().singleton<MapRegion>().enteredFrame;
    const auto hash = world.hash();
    CHECK_FALSE(room::rules::queryPortalAdmission(world, world.ecs().get<PortalStateComponent>(portal), PortalPhase::Active).keyCost);
    CHECK(world.hash() == hash);
    world.ecs().get<TransformComponent>(hero(world)).position = world.ecs().get<TransformComponent>(portal).position;
    tick(world, 3);
    CHECK(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
    CHECK(world.ecs().singleton<Room>().roomId == 2010101);
    CHECK(world.ecs().singleton<Room>().transferRoom == 0);
    CHECK(world.ecs().singleton<Room>().transferKeyCost == 0);
    CHECK(run(world).portalKeys == 3);
    CHECK(run(world).visitedRooms == visited);
    CHECK(run(world).releasedPlacements == released);
    CHECK(population(world) == entities);
    CHECK(world.ecs().singleton<MapRegion>().enteredFrame == enteredFrame);
}

TEST_CASE("RoomPortalKey: simultaneous scoped portals capture first configured cost and debit only once")
{
    bool sameTarget = false;
    SUBCASE("different destinations") {}
    SUBCASE("same destination with different costs") { sameTarget = true; }
    PortalFixture fixture;
    fixture.goods().portalKey = 3;
    const int32_t portalId = fixture.origin().portalIds.at(0);
    fixture.origin().portalIds = {portalId, portalId};
    fixture.origin().portalDestType = {PortalTransferType::Room, PortalTransferType::Room};
    fixture.origin().portalDestRoomIds = {{2010102}, {sameTarget ? 2010102 : 2021403}};
    fixture.origin().portalDestPosX = {{300}, {900}};
    fixture.origin().portalDestPosZ = {{130}, {190}};
    fixture.origin().portalDestVectorX = {{-1}, {1}};
    fixture.origin().portalPosX = {1700, 1700};
    fixture.origin().portalPosZ = {130, 130};
    fixture.origin().portalLimitType = {7, 7};
    fixture.origin().portalLimitValue = {1, 2};
    World world = makeWorld();
    collect(world, placedGoods(world));
    finishVictory(world);
    std::vector<Entity> portals;
    world.ecs().each<PortalStateComponent>([&](Entity entity, const PortalStateComponent&) { portals.push_back(entity); });
    REQUIRE(portals.size() == 2);
    startTransfer(world, 2010102, 1);
    CHECK(world.ecs().get<PortalStateComponent>(portals[0]).phase == PortalPhase::Transfer);
    CHECK(world.ecs().get<PortalStateComponent>(portals[1]).phase == PortalPhase::Transfer);
    CHECK(run(world).portalKeys == 3);
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == 2010102);
    CHECK(run(world).portalKeys == 2);
    CHECK(world.ecs().get<TransformComponent>(hero(world)).position.x == "300"_fx);
    CHECK(world.ecs().get<TransformComponent>(hero(world)).towardX == -1);
    tick(world, 10);
    CHECK(run(world).portalKeys == 2);
    CHECK(world.ecs().singleton<Room>().transferKeyCost == 0);
}

TEST_CASE("RoomPortalKey: pure query rejects malformed limits phases and denied room gates without hash mutation")
{
    PortalFixture fixture;
    fixture.goods().portalKey = 3;
    World world = makeWorld();
    const Entity portal = portalTo(world, 2010102);
    CHECK_FALSE(room::rules::queryPortalAdmission(world, world.ecs().get<PortalStateComponent>(portal), PortalPhase::Active).keyCost);
    collect(world, placedGoods(world));
    finishVictory(world);
    const auto valid = world.ecs().get<PortalStateComponent>(portal);
    const auto hash = world.hash();
    for (int32_t repeat = 0; repeat < 4; ++repeat)
    {
        CHECK(room::rules::queryPortalAdmission(world, valid, PortalPhase::Active).keyCost == 3);
        auto malformed = valid;
        malformed.limit = static_cast<PortalLimitType>(99);
        CHECK_FALSE(room::rules::queryPortalAdmission(world, malformed, PortalPhase::Active).keyCost);
        malformed = valid;
        malformed.limitValue = -1;
        const auto invalidKeyValue = room::rules::queryPortalAdmission(world, malformed, PortalPhase::Active);
        CHECK_FALSE(invalidKeyValue.keyCost);
        CHECK_FALSE(invalidKeyValue.denial);
        malformed.limitValue = 4;
        const auto shortage = room::rules::queryPortalAdmission(world, malformed, PortalPhase::Active);
        CHECK_FALSE(shortage.keyCost);
        CHECK(shortage.denial == PortalDenialReason::KeyShortage);
        malformed = valid;
        malformed.roomId = std::numeric_limits<int32_t>::max();
        CHECK_FALSE(room::rules::queryPortalAdmission(world, malformed, PortalPhase::Active).keyCost);
        malformed.roomId = 0;
        CHECK_FALSE(room::rules::queryPortalAdmission(world, malformed, PortalPhase::Active).keyCost);
        malformed.roomId = -1;
        CHECK_FALSE(room::rules::queryPortalAdmission(world, malformed, PortalPhase::Active).keyCost);
        malformed = valid;
        malformed.phase = PortalPhase::Close;
        CHECK_FALSE(room::rules::queryPortalAdmission(world, malformed, PortalPhase::Active).keyCost);
        CHECK_FALSE(room::rules::queryPortalAdmission(world, malformed, PortalPhase::Close).keyCost);
        CHECK_FALSE(room::rules::queryPortalAdmission(world, valid, PortalPhase::Transfer).keyCost);
        CHECK(world.hash() == hash);
    }
    auto& room = world.ecs().singleton<Room>();
    for (int32_t gate = 0; gate < 4; ++gate)
    {
        const Room saved = room;
        if (gate == 0) room.enabled = false;
        if (gate == 1) room.victory = false;
        if (gate == 2) room.failure = true;
        if (gate == 3) room.returnToTown = true;
        const auto deniedHash = world.hash();
        for (int32_t repeat = 0; repeat < 4; ++repeat)
            CHECK_FALSE(room::rules::queryPortalAdmission(world, valid, PortalPhase::Active).keyCost);
        CHECK(world.hash() == deniedHash);
        room = saved;
    }
    CHECK(world.hash() == hash);
}

TEST_CASE("RoomPortalKey: admitted request is revalidated before teardown and never spends on cancellation")
{
    int32_t reason = 0;
    SUBCASE("failure overrides existing victory") {}
    SUBCASE("victory no longer permits transfer") { reason = 1; }
    SUBCASE("return to town takes precedence") { reason = 2; }
    SUBCASE("captured cost must still match chosen door") { reason = 3; }
    SUBCASE("door cost is no longer affordable") { reason = 4; }
    PortalFixture fixture;
    fixture.goods().portalKey = 3;
    World world = makeWorld();
    collect(world, placedGoods(world));
    finishVictory(world);
    tick(world, 60);
    startTransfer(world, 2010102, 3);
    const auto entities = population(world);
    const auto visited = run(world).visitedRooms;
    const auto released = run(world).releasedPlacements;
    const auto map = world.ecs().singleton<MapRegion>().mapKey;
    const auto enteredFrame = world.ecs().singleton<MapRegion>().enteredFrame;
    // 合成请求失效窗口，不伪造钥匙余额或访问记录。
    auto& room = world.ecs().singleton<Room>();
    if (reason == 0) room.failure = true;
    if (reason == 1) room.victory = false;
    if (reason == 2) room.returnToTown = true;
    if (reason == 3) room.transferKeyCost = 1;
    const Entity portal = portalTo(world, 2010102);
    if (reason == 4) world.ecs().get<PortalStateComponent>(portal).limitValue = 4;
    // 离开门体积后失效的旧接触不能自行重提请求。
    world.ecs().get<TransformComponent>(hero(world)).position = {"300"_fx, {}, "130"_fx};
    tick(world);
    CHECK(room.roomId == 2010101);
    CHECK(room.transferRoom == 0);
    CHECK(room.transferKeyCost == 0);
    CHECK(run(world).portalKeys == 3);
    CHECK(run(world).visitedRooms == visited);
    CHECK(run(world).releasedPlacements == released);
    CHECK(population(world) == entities);
    CHECK(world.ecs().singleton<MapRegion>().mapKey == map);
    CHECK(world.ecs().singleton<MapRegion>().enteredFrame == enteredFrame);
    CHECK(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
    tick(world, 3);
    CHECK(room.roomId == 2010101);
    CHECK(room.transferRoom == 0);
    CHECK(run(world).portalKeys == 3);
    CHECK(population(world) == entities);
}

TEST_CASE("RoomPortalKey: failure or unavailable Hero rejects physical contact even with sufficient keys")
{
    int32_t reason = 0;
    SUBCASE("failure and victory coexist") {}
    SUBCASE("dead health flag") { reason = 1; }
    SUBCASE("death requested before state transition") { reason = 2; }
    SUBCASE("zero HP with explicit death fact") { reason = 3; }
    SUBCASE("Death state") { reason = 4; }
    SUBCASE("inactive Hero") { reason = 5; }
    PortalFixture fixture;
    fixture.goods().portalKey = 3;
    World world = makeWorld();
    collect(world, placedGoods(world));
    finishVictory(world);
    const Entity portal = portalTo(world, 2010102);
    const Entity player = hero(world);
    world.ecs().get<TransformComponent>(player).position = world.ecs().get<TransformComponent>(portal).position;
    if (reason == 0) world.ecs().singleton<Room>().failure = true;
    if (reason == 1) world.ecs().get<HealthComponent>(player).dead = true;
    if (reason == 2) world.ecs().get<RoleStateComponent>(player).deathRequested = true;
    if (reason == 3)
    {
        world.ecs().get<HealthComponent>(player).hp = {};
        world.ecs().get<HealthComponent>(player).dead = true;
    }
    if (reason == 4) world.ecs().get<RoleStateComponent>(player).state = RoleStateId::Death;
    if (reason == 5) world.ecs().add(player, InactiveComponent{});
    tick(world, 2);
    CHECK(world.ecs().singleton<Room>().roomId == 2010101);
    CHECK(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
    CHECK(world.ecs().singleton<Room>().transferRoom == 0);
    CHECK(world.ecs().singleton<Room>().transferKeyCost == 0);
    CHECK(run(world).portalKeys == 3);
}

TEST_CASE("S5a death facts: portal contact admits living zero HP and rejects dead positive HP")
{
    bool dead = false;
    bool zeroHp = true;
    SUBCASE("zero HP living Hero") {}
    SUBCASE("positive HP dead Hero") { dead = true; zeroHp = false; }
    SUBCASE("healthy Hero control") { zeroHp = false; }
    PortalFixture fixture;
    fixture.goods().portalKey = 3;
    World world = makeWorld();
    collect(world, placedGoods(world));
    finishVictory(world);
    const Entity player = hero(world);
    auto& health = world.ecs().get<HealthComponent>(player);
    health.hp = zeroHp ? Fixed{} : health.maxHp;
    health.dead = dead;
    if (!dead)
    {
        transfer(world, 2010102, 3);
        CHECK(run(world).portalKeys == 0);
        CHECK(hero(world) == player);
    }
    else
    {
        const Entity portal = portalTo(world, 2010102);
        world.ecs().get<TransformComponent>(player).position = world.ecs().get<TransformComponent>(portal).position;
        tick(world, 2);
        CHECK(world.ecs().singleton<Room>().roomId == 2010101);
        CHECK(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
        CHECK(world.ecs().singleton<Room>().transferRoom == 0);
        CHECK(world.ecs().singleton<Room>().transferKeyCost == 0);
        CHECK(run(world).portalKeys == 3);
    }
}

TEST_CASE("RoomPortalKey: all known non-Key limits retain zero cost through physical P12")
{
    PortalFixture fixture;
    fixture.origin().goodIds.clear();
    for (const PortalLimitType limit : {PortalLimitType::None, PortalLimitType::Idle, PortalLimitType::Active,
                                       PortalLimitType::Level, PortalLimitType::Job, PortalLimitType::Close,
                                       PortalLimitType::Difficulty, PortalLimitType::Task})
    {
        CAPTURE(static_cast<int32_t>(limit));
        fixture.origin().portalLimitType = {static_cast<int32_t>(limit)};
        fixture.origin().portalLimitValue = {100};
        World world = makeWorld();
        finishVictory(world);
        const Entity portal = portalTo(world, 2010102);
        CHECK(world.ecs().get<PortalStateComponent>(portal).limit == limit);
        CHECK(world.ecs().get<PortalStateComponent>(portal).limitValue == 100);
        CHECK(run(world).portalKeys == 0);
        transfer(world, 2010102);
        CHECK(run(world).portalKeys == 0);
    }
}

TEST_CASE("RoomPortalKey: scoped zero Key cost admits an unvisited destination with zero balance")
{
    PortalFixture fixture;
    fixture.origin().goodIds.clear();
    fixture.origin().portalLimitValue = {0};
    World world = makeWorld();
    finishVictory(world);
    CHECK_FALSE(room::rules::isRoomVisited(world, 2010102));
    CHECK(run(world).portalKeys == 0);
    transfer(world, 2010102);
    CHECK(run(world).portalKeys == 0);
}

TEST_CASE("RoomPortalKey: admitted paid request survives clone snapshot one-time commit and World init reset")
{
    PortalFixture fixture;
    fixture.goods().portalKey = 3;
    // 同地图换房仍保留玩家句柄与一次性提交边界。
    fixture.destination().mapKey = fixture.origin().mapKey;
    World world = makeWorld();
    collect(world, placedGoods(world));
    finishVictory(world);
    startTransfer(world, 2010102, 3);
    REQUIRE(run(world).portalKeys == 3);
    REQUIRE(run(world).releasedPlacements.size() == 1);
    REQUIRE(run(world).visitedRooms == std::vector<int32_t>{2010101});
    const Entity originalHero = hero(world);
    World cloned = world.clone();
    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    CHECK(cloned.hash() == world.hash());
    CHECK(restored.hash() == world.hash());
    for (World* branch : {&world, &cloned, &restored})
    {
        CHECK(branch->ecs().singleton<Room>().transferKeyCost == 3);
        const auto& portal = branch->ecs().get<PortalStateComponent>(portalTo(*branch, 2010102));
        CHECK(portal.limit == PortalLimitType::Key);
        CHECK(portal.limitValue == 3);
        CHECK(portal.phase == PortalPhase::Transfer);
        tick(*branch);
        REQUIRE(branch->ecs().singleton<Room>().roomId == 2010102);
        CHECK(hero(*branch) == originalHero);
        CHECK(run(*branch).portalKeys == 0);
        CHECK(branch->ecs().singleton<Room>().transferKeyCost == 0);
        CHECK(run(*branch).visitedRooms == std::vector<int32_t>{2010101});
    }
    for (int32_t frame = 0; frame < 30; ++frame)
    {
        CHECK(cloned.hash() == world.hash());
        CHECK(restored.hash() == world.hash());
        checkRng(world, cloned);
        checkRng(world, restored);
        tick(world);
        tick(cloned);
        tick(restored);
        CHECK(run(world).portalKeys == 0);
    }
    for (World* branch : {&world, &cloned, &restored})
    {
        finishVictory(*branch);
        REQUIRE(room::rules::isRoomVisited(*branch, 2010101));
        transfer(*branch, 2010101);
        CHECK(placedGoods(*branch).value == 0);
        CHECK(run(*branch).portalKeys == 0);
        CHECK(run(*branch).releasedPlacements == std::vector<RoomPlacement>{{2010101, RoomPlacementKind::Goods, 0}});
    }
    CHECK(cloned.hash() == world.hash());
    CHECK(restored.hash() == world.hash());
    checkRng(world, restored);
    const auto setup = world.setup();
    REQUIRE(world.init(setup));
    CHECK(run(world).elapsedSeconds == Fixed{});
    CHECK(run(world).usedRevives == 0);
    CHECK(run(world).portalKeys == 0);
    CHECK(run(world).visitedRooms.empty());
    CHECK(run(world).releasedPlacements.empty());
    CHECK_FALSE(world.ecs().singleton<Room>().enabled);
}

TEST_CASE("RoomPortalKey: full int32 grant is preserved and overflowing next pickup stays unaccepted")
{
    PortalFixture fixture;
    fixture.goods().portalKey = std::numeric_limits<int32_t>::max();
    World world = makeWorld();
    collect(world, placedGoods(world));
    REQUIRE(run(world).portalKeys == std::numeric_limits<int32_t>::max());
    REQUIRE(run(world).releasedPlacements.size() == 1);
    fixture.goods().portalKey = 1;
    TransformComponent position;
    position.position = {"900"_fx, {}, "130"_fx};
    const Entity overflow = room::rules::spawnGoods(world, fixture.goods().id, position, false);
    REQUIRE(world.ecs().alive(overflow));
    world.ecs().get<TransformComponent>(hero(world)).position = position.position;
    tick(world);
    CHECK(world.ecs().get<GoodsStateComponent>(overflow).phase == GoodsPhase::Idle);
    CHECK(world.ecs().get<GoodsStateComponent>(overflow).collector.value == 0);
    CHECK(run(world).portalKeys == std::numeric_limits<int32_t>::max());
    CHECK(run(world).releasedPlacements.size() == 1);
    CHECK_FALSE(world.ecs().has<RoomPlacementComponent>(overflow));
}
