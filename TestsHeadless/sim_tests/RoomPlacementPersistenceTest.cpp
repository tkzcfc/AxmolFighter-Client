#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/AvatarPaths.h"
#include "mugen/avatar/MotionPlayer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <cstring>
#include <limits>
#include <optional>

using namespace mugen;
using namespace mugen::sim;
using Room = mugen::sim::RoomState;

namespace
{
void loadAssets()
{
    buff_test::loadAssets();
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
}

World makeWorld(int32_t roomId = 2010101, int32_t copyId = 101)
{
    loadAssets();
    WorldSetup setup;
    setup.seed = 314159;
    setup.roomId = roomId;
    setup.copyId = copyId;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.slot = 0;
    player.level = 1;
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

Entity hero(const World& world)
{
    return world.ecs().singleton<PlayerSlots>().entities.at(0);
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

void finishVictory(World& world)
{
    for (int32_t frame = 0; frame < 900 && world.ecs().singleton<Room>().state != mugen::RoomState::End; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::End);
    REQUIRE(world.ecs().singleton<Room>().victory);
    REQUIRE_FALSE(world.ecs().singleton<Room>().failure);
}

Entity placed(const World& world, RoomPlacementKind kind, uint32_t index, int32_t roomId = 2010101)
{
    Entity found;
    const RoomPlacement expected{roomId, kind, index};
    world.ecs().each<RoomPlacementComponent>([&](Entity entity, const RoomPlacementComponent& component) {
        if (component.placement == expected)
            found = entity;
    });
    return found;
}

Entity portalTo(const World& world, int32_t roomId)
{
    Entity found;
    world.ecs().each<PortalStateComponent>([&](Entity entity, const PortalStateComponent& state) {
        if (state.roomId == roomId)
            found = entity;
    });
    REQUIRE(found.value != 0);
    return found;
}

// 身体体积交叠触发准入；下一完整帧才提交 P12。
void startTransfer(World& world, int32_t target)
{
    const Entity portal = portalTo(world, target);
    REQUIRE(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
    const int32_t origin = world.ecs().singleton<Room>().roomId;
    world.ecs().get<TransformComponent>(hero(world)).position = world.ecs().get<TransformComponent>(portal).position;
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == origin);
    REQUIRE(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Transfer);
    REQUIRE(world.ecs().singleton<Room>().transferRoom == target);
}

void transfer(World& world, int32_t target)
{
    startTransfer(world, target);
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == target);
    CHECK(world.ecs().singleton<EventQueue<SpawnRequest>>().empty());
}

void returnToOrigin(World& world)
{
    finishVictory(world);
    transfer(world, 2010102);
    finishVictory(world);
    transfer(world, 2010101);
}

void collectByOverlap(World& world, Entity goods)
{
    REQUIRE(world.ecs().alive(goods));
    REQUIRE(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Idle);
    world.ecs().get<TransformComponent>(hero(world)).position = world.ecs().get<TransformComponent>(goods).position;
    tick(world);
    REQUIRE(world.ecs().alive(goods));
    REQUIRE(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Collect);
    CHECK(world.ecs().get<GoodsStateComponent>(goods).collector == hero(world));
    CHECK_FALSE(world.ecs().has<DespawningComponent>(goods));
}

void kill(World& world, Entity entity)
{
    REQUIRE(world.ecs().alive(entity));
    health::rules::applyDelta(world, entity, -world.ecs().get<HealthComponent>(entity).hp,
                              HpCause::Hit, hero(world), {});
    REQUIRE(world.ecs().get<HealthComponent>(entity).dead);
}

// 两房间、重复标识与空位全由配置边界提供，析构恢复完整行。
class PlacementFixture
{
public:
    PlacementFixture()
        : m_origin(roomRow(2010101)), m_destination(roomRow(2010102)),
          m_goods(conf::Config::instance().get<conf::GoodsConfig>(
              conf::Config::instance().goodsDropId(conf::GoodsDropRole::HpPotion)))
    {
        const int32_t portalId = m_origin.value().portalIds.at(0);
        configure(m_origin.value(), 2010102, portalId);
        configure(m_destination.value(), 2010101, portalId);
        auto& goods = m_goods.value();
        goods.buffId = -1;
        goods.specialabilityId = -1;
        goods.summonId = -1;
        goods.relativePosition = {0, 0, 0};
        m_origin.value().goodIds = {goods.id, -1, std::numeric_limits<int32_t>::max(), goods.id};
        m_origin.value().goodPos = {{600, 130}, {800, 130}, {1000, 130}, {1200, 130}};
        m_origin.value().goodVectorX = {1, -1, 1, -1};
    }

    conf::RoomConfig& origin() { return m_origin.value(); }
    conf::RoomConfig& destination() { return m_destination.value(); }
    int32_t goodsId() { return m_goods.value().id; }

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
        row.actorPosX = {300};
        row.actorPosZ = {130};
        row.actorVectorX = {1};
        row.actorBuffIds.clear();
        row.isWarning = {0, 0};
        row.portalIds = {portalId};
        row.portalPosX = {1700};
        row.portalPosZ = {130};
        row.portalDestType = {PortalTransferType::Room};
        row.portalDestRoomIds = {{target}};
        row.portalDestPosX = {{300}};
        row.portalDestPosZ = {{130}};
        row.portalDestVectorX = {{1}};
        row.portalLimitType = {1};
        row.portalLimitValue = {0};
    }

    test::ScopedConfigOverride<conf::RoomConfig> m_origin;
    test::ScopedConfigOverride<conf::RoomConfig> m_destination;
    test::ScopedConfigOverride<conf::GoodsConfig> m_goods;
};

// 真实工厂、时间轴和 P6 动作采样生成攻击框，不注入 ContactEvent。
class ObstacleAttack
{
public:
    ObstacleAttack(World& world, Entity target)
        : m_effect(conf::Config::instance().get<conf::battle::EffectDef>(920000)),
          m_hit(conf::Config::instance().get<conf::battle::HitDef>(m_effect.value().hitId)),
          m_clip(conf::Config::instance().get<conf::battle::EffectClipDef>(m_effect.value().clips.at(0)))
    {
        m_effect.value().clips = {m_clip.value().id};
        m_effect.value().autoRelease = 2;
        m_effect.value().nextEffectId = -1;
        m_effect.value().follow = 0;
        m_effect.value().buffId.clear();
        m_effect.value().specialabilityId = -1;
        m_hit.value().hitType = 0;
        m_hit.value().hitInterval = -1;
        m_hit.value().hitCounts = 1;
        const int32_t clipId = m_clip.value().id;
        m_clip.value() = conf::battle::EffectClipDef{};
        m_clip.value().id = clipId;
        m_clip.value().motion = std::string("placement-contact");
        m_clip.value().rate = "1"_fx;
        m_clip.value().loops = "-1"_fx;
        m_clip.value().displacementId = -1;
        const auto& spine = conf::Config::instance().get<conf::ResSpineConfig>(m_effect.value().resSpineId);
        const auto* originalMap = AvatarAssetCache::getInstance()->getMotionMap(
            AvatarPaths::motionFileFromSpine(spine.fileName));
        REQUIRE(originalMap != nullptr);
        m_timeline.duration = 1000;
        CombatKey key;
        key.hasBox = true;
        key.box.pos = {-100, -100, 0};
        key.box.size = {200, 200, 300};
        CombatTrack track;
        track.kind = CombatTrackKind::Attack;
        track.keys.push_back(key);
        m_timeline.tracks.push_back(track);
        MotionDef motion;
        motion.name = "placement-contact";
        motion.entries.push_back({"contact", MotionEntryType::kSpine, "contact", "placement-contact.box"});
        MotionMap attackMap;
        attackMap.defs.push_back(motion);
        REQUIRE(attackMap.bindTimelines([&](const std::string&) { return &m_timeline; }));
        m_motion.emplace(*originalMap);
        m_motion->value() = std::move(attackMap);
        SpawnRequest request;
        request.kind = SpawnKind::Effect;
        request.configId = m_effect.value().id;
        request.owner = hero(world);
        request.position = world.ecs().get<TransformComponent>(target).position;
        const Entity effect = life::rules::materialize(world, request, SpawnStage::EffectTimeline);
        REQUIRE(world.ecs().alive(effect));
    }

private:
    test::ScopedConfigOverride<conf::battle::EffectDef> m_effect;
    test::ScopedConfigOverride<conf::battle::HitDef> m_hit;
    test::ScopedConfigOverride<conf::battle::EffectClipDef> m_clip;
    CombatTimeline m_timeline;
    std::optional<test::ScopedConfigOverride<MotionMap>> m_motion;
};

void prepareObstacleMotion(World& world, Entity obstacle)
{
    REQUIRE(obstacle.value != 0);
    auto& motion = world.ecs().get<MotionStateComponent>(obstacle);
    motion.motionFile = "/mugen/motion/monster/zhangaiwu_baoxiangtong.motion";
    MotionPlayer player;
    REQUIRE(player.bind(motion.motionFile));
    REQUIRE(player.play("death", {}, false));
    REQUIRE(Fixed::fromInt(player.getDurationMs()) > kLogicDtMs * "3"_fx);
}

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

TEST_CASE("RoomPlacement: real placed key goods releases at Collect and grants one key once")
{
    loadAssets();
    const auto& room = conf::Config::instance().get<conf::RoomConfig>(2021404);
    const auto found = std::find(room.goodIds.begin(), room.goodIds.end(), 24);
    REQUIRE(found != room.goodIds.end());
    REQUIRE(conf::Config::instance().get<conf::GoodsConfig>(24).portalKey == 1);
    const auto index = static_cast<uint32_t>(found - room.goodIds.begin());
    World world = makeWorld(room.id, 0);
    const Entity goods = placed(world, RoomPlacementKind::Goods, index, room.id);
    REQUIRE(goods.value != 0);
    CHECK(run(world).releasedPlacements.empty());
    collectByOverlap(world, goods);
    CHECK(room::rules::isPlacementReleased(world, {room.id, RoomPlacementKind::Goods, index}));
    CHECK(run(world).releasedPlacements.size() == 1);
    CHECK(run(world).portalKeys == 1);
    CHECK(world.ecs().get<MotionStateComponent>(goods).motionName == "death");
    tick(world);
    CHECK(run(world).releasedPlacements.size() == 1);
    CHECK(run(world).portalKeys == 1);
}

TEST_CASE("RoomPlacement: physical walking releases only one duplicate slot through P12 revisit")
{
    PlacementFixture fixture;
    World world = makeWorld();
    const Entity first = placed(world, RoomPlacementKind::Goods, 0);
    const Entity sibling = placed(world, RoomPlacementKind::Goods, 3);
    REQUIRE(first.value != 0);
    REQUIRE(sibling.value != 0);
    CHECK(world.ecs().get<IdentityComponent>(first).configId == world.ecs().get<IdentityComponent>(sibling).configId);
    CHECK(placed(world, RoomPlacementKind::Goods, 1).value == 0);
    CHECK(placed(world, RoomPlacementKind::Goods, 2).value == 0);
    for (int32_t frame = 0; frame < 120 && world.ecs().get<GoodsStateComponent>(first).phase == GoodsPhase::Idle; ++frame)
    {
        PlayerInput input;
        input.slot = 0;
        input.direction = InputDirection::Right;
        world.tick(FrameInput{world.frame() + 1, {input}, {}, {}});
    }
    REQUIRE(world.ecs().get<GoodsStateComponent>(first).phase == GoodsPhase::Collect);
    REQUIRE(world.ecs().get<GoodsStateComponent>(sibling).phase == GoodsPhase::Idle);
    PlayerInput neutral;
    neutral.slot = 0;
    world.tick(FrameInput{world.frame() + 1, {neutral}, {}, {}});
    CHECK(run(world).releasedPlacements == std::vector<RoomPlacement>{{2010101, RoomPlacementKind::Goods, 0}});
    returnToOrigin(world);
    CHECK(placed(world, RoomPlacementKind::Goods, 0).value == 0);
    const Entity returned = placed(world, RoomPlacementKind::Goods, 3);
    REQUIRE(returned.value != 0);
    CHECK(world.ecs().get<IdentityComponent>(returned).configId == fixture.goodsId());
    CHECK(world.ecs().get<GoodsStateComponent>(returned).phase == GoodsPhase::Idle);
    CHECK(run(world).portalKeys == 0);
}

TEST_CASE("RoomPlacement: accepted Collect survives transfer before the collection animation tail")
{
    PlacementFixture fixture;
    fixture.origin().goodPos[0] = {1700, 130};
    World world = makeWorld();
    finishVictory(world);
    const Entity goods = placed(world, RoomPlacementKind::Goods, 0);
    REQUIRE(goods.value != 0);
    startTransfer(world, 2010102);
    REQUIRE(world.ecs().alive(goods));
    REQUIRE(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Collect);
    CHECK(world.ecs().get<MotionStateComponent>(goods).completedLoops == 0);
    CHECK_FALSE(world.ecs().has<DespawningComponent>(goods));
    REQUIRE(room::rules::isPlacementReleased(world, {2010101, RoomPlacementKind::Goods, 0}));
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == 2010102);
    CHECK_FALSE(world.ecs().alive(goods));
    finishVictory(world);
    transfer(world, 2010101);
    CHECK(placed(world, RoomPlacementKind::Goods, 0).value == 0);
    CHECK(placed(world, RoomPlacementKind::Goods, 3).value != 0);
    CHECK(run(world).releasedPlacements.size() == 1);
}

TEST_CASE("RoomPlacement: same-config runtime drop has no persistence and direct APIs stay unplaced")
{
    PlacementFixture fixture;
    World world = makeWorld();
    // 等待落地时远离物品与出口，避免胜利开门后提前换房回收运行时掉落。
    world.ecs().get<TransformComponent>(hero(world)).position = {"900"_fx, {}, "130"_fx};
    SpawnRequest drop;
    drop.kind = SpawnKind::Goods;
    drop.configId = fixture.goodsId();
    drop.position = {"300"_fx, {}, "130"_fx};
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(drop);
    tick(world);
    Entity runtime;
    world.ecs().each<GoodsStateComponent>([&](Entity entity, const GoodsStateComponent&) {
        if (!world.ecs().has<RoomPlacementComponent>(entity))
            runtime = entity;
    });
    REQUIRE(runtime.value != 0);
    REQUIRE(world.ecs().get<GoodsStateComponent>(runtime).phase == GoodsPhase::Spurt);
    for (int32_t frame = 0; frame < 120 && world.ecs().get<GoodsStateComponent>(runtime).phase == GoodsPhase::Spurt; ++frame)
    {
        tick(world);
        REQUIRE(world.ecs().singleton<Room>().roomId == 2010101);
        REQUIRE(world.ecs().alive(runtime));
    }
    REQUIRE(world.ecs().get<GoodsStateComponent>(runtime).phase == GoodsPhase::Idle);
    collectByOverlap(world, runtime);
    CHECK(run(world).releasedPlacements.empty());
    TransformComponent transform;
    transform.position = {"1400"_fx, {}, "130"_fx};
    const Entity direct = room::rules::spawnGoods(world, fixture.goodsId(), transform, false);
    const Entity obstacle = room::rules::spawnObstacle(world, 16, transform, 1);
    CHECK_FALSE(world.ecs().has<RoomPlacementComponent>(direct));
    CHECK_FALSE(world.ecs().has<RoomPlacementComponent>(obstacle));
    room::rules::recordPlacementReleased(world, direct);
    room::rules::recordPlacementReleased(world, obstacle);
    CHECK(run(world).releasedPlacements.empty());
    returnToOrigin(world);
    CHECK(placed(world, RoomPlacementKind::Goods, 0).value != 0);
    CHECK(placed(world, RoomPlacementKind::Goods, 3).value != 0);
    CHECK(run(world).releasedPlacements.empty());
}

TEST_CASE("RoomPlacement: obstacle death completion releases one duplicate and drops once")
{
    PlacementFixture fixture;
    test::ScopedConfigOverride obstacleRow(conf::Config::instance().get<conf::ObstacleConfig>(16));
    obstacleRow.value().hitCounts = 1;
    obstacleRow.value().deathEffectId = -1;
    fixture.origin().goodIds.clear();
    fixture.origin().obstacleIds = {16, -1, std::numeric_limits<int32_t>::max(), 16};
    fixture.origin().obstacleLevel.assign(static_cast<size_t>(obstacleRow.value().obstacleType), 1);
    fixture.origin().obstaclePos = {{600, 130}, {800, 130}, {1000, 130}, {1200, 130}};
    fixture.origin().obstacleVectorX = {1, 1, 1, -1};
    World world = makeWorld();
    finishVictory(world);
    const Entity obstacle = placed(world, RoomPlacementKind::Obstacle, 0);
    const Entity sibling = placed(world, RoomPlacementKind::Obstacle, 3);
    REQUIRE(sibling.value != 0);
    prepareObstacleMotion(world, obstacle);
    REQUIRE(world.ecs().get<DropTableComponent>(obstacle).goods.empty());
    // 当前配置没有非空障碍掉落表；在运行时表中装入一件以观察保留和一次性结算。
    world.ecs().get<DropTableComponent>(obstacle).goods = {fixture.goodsId()};
    ObstacleAttack attack(world, obstacle);
    tick(world);
    REQUIRE(world.ecs().get<ObstacleStateComponent>(obstacle).deathStarted);
    CHECK(world.ecs().get<ObstacleStateComponent>(obstacle).hits == 0);
    CHECK(run(world).releasedPlacements.empty());
    CHECK(world.ecs().get<DropTableComponent>(obstacle).goods == std::vector<int32_t>{fixture.goodsId()});
    int32_t drops = 0;
    int32_t removals = 0;
    for (int32_t frame = 0; frame < 180; ++frame)
    {
        tick(world);
        for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
        {
            if (const auto* spawn = std::get_if<EntitySpawned>(&event.payload);
                spawn && spawn->kind == PresentEntityKind::Goods && spawn->configId == fixture.goodsId())
                ++drops;
            if (const auto* removal = std::get_if<EntityDespawned>(&event.payload);
                removal && removal->kind == PresentEntityKind::Obstacle && event.entity == obstacle)
                ++removals;
        }
        if (world.ecs().alive(obstacle))
            CHECK_FALSE(room::rules::isPlacementReleased(world, {2010101, RoomPlacementKind::Obstacle, 0}));
    }
    CHECK_FALSE(world.ecs().alive(obstacle));
    CHECK(drops == 1);
    CHECK(removals == 1);
    CHECK(world.ecs().get<ObstacleStateComponent>(sibling).hits == 1);
    CHECK(room::rules::isPlacementReleased(world, {2010101, RoomPlacementKind::Obstacle, 0}));
    CHECK_FALSE(room::rules::isPlacementReleased(world, {2010101, RoomPlacementKind::Obstacle, 3}));
    returnToOrigin(world);
    CHECK(placed(world, RoomPlacementKind::Obstacle, 0).value == 0);
    CHECK(placed(world, RoomPlacementKind::Obstacle, 3).value != 0);
    CHECK(run(world).releasedPlacements.size() == 1);
}

TEST_CASE("RoomPlacement: P12 cleanup during obstacle lethal start does not release or drop")
{
    PlacementFixture fixture;
    test::ScopedConfigOverride obstacleRow(conf::Config::instance().get<conf::ObstacleConfig>(16));
    obstacleRow.value().hitCounts = 1;
    obstacleRow.value().deathEffectId = -1;
    fixture.origin().goodIds.clear();
    fixture.origin().obstacleIds = {16};
    fixture.origin().obstacleLevel.assign(static_cast<size_t>(obstacleRow.value().obstacleType), 1);
    fixture.origin().obstaclePos = {{600, 130}};
    World world = makeWorld();
    finishVictory(world);
    const Entity obstacle = placed(world, RoomPlacementKind::Obstacle, 0);
    prepareObstacleMotion(world, obstacle);
    world.ecs().get<DropTableComponent>(obstacle).goods = {fixture.goodsId()};
    ObstacleAttack attack(world, obstacle);
    tick(world);
    REQUIRE(world.ecs().get<ObstacleStateComponent>(obstacle).deathStarted);
    REQUIRE(run(world).releasedPlacements.empty());
    startTransfer(world, 2010102);
    REQUIRE(world.ecs().alive(obstacle));
    CHECK(world.ecs().get<MotionStateComponent>(obstacle).completedLoops == 0);
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == 2010102);
    CHECK_FALSE(world.ecs().alive(obstacle));
    CHECK(run(world).releasedPlacements.empty());
    int32_t goods = 0;
    world.ecs().each<GoodsStateComponent>([&](Entity, const GoodsStateComponent&) { ++goods; });
    CHECK(goods == 0);
    finishVictory(world);
    transfer(world, 2010101);
    const Entity returned = placed(world, RoomPlacementKind::Obstacle, 0);
    REQUIRE(returned.value != 0);
    CHECK(world.ecs().get<ObstacleStateComponent>(returned).hits == 1);
    CHECK_FALSE(world.ecs().get<ObstacleStateComponent>(returned).deathStarted);
    CHECK(run(world).releasedPlacements.empty());
}

TEST_CASE("RoomPlacement: only a consumed Machine death releases its exact authored slot")
{
    bool release = false;
    SUBCASE("unreleased Machines return after transfer cleanup") {}
    SUBCASE("death releases one Machine while its duplicate returns") { release = true; }
    PlacementFixture fixture;
    const auto& roles = conf::Config::instance().table<conf::battle::RoleDef>();
    const auto machine = std::find_if(roles.begin(), roles.end(), [](const auto& row) {
        return row.roleType == static_cast<int32_t>(EntityRoleType::kMachine);
    });
    REQUIRE(machine != roles.end());
    test::ScopedConfigOverride machineRow(*machine);
    machineRow.value().isPassRoom = 0;
    machineRow.value().hitCount = 1;
    machineRow.value().buffIds.clear();
    machineRow.value().deathEffectId = -1;
    machineRow.value().koEffectId = -1;
    machineRow.value().deathDisplacementId = -1;
    fixture.origin().goodIds.clear();
    fixture.origin().monsterIds = {machine->id, -1, std::numeric_limits<int32_t>::max(), machine->id, 21881};
    fixture.origin().monsterPosX = {600, 800, 1000, 1200, 1400};
    fixture.origin().monsterPosZ = {130, 130, 130, 130, 130};
    World world = makeWorld();
    for (int32_t frame = 0; frame < 120 && !room::rules::isRoomVisited(world, 2010101); ++frame)
        tick(world);
    REQUIRE(room::rules::isRoomVisited(world, 2010101));
    const Entity first = placed(world, RoomPlacementKind::Machine, 0);
    REQUIRE(first.value != 0);
    REQUIRE(placed(world, RoomPlacementKind::Machine, 3).value != 0);
    Entity ordinary;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.kind == SpawnKind::Role && identity.configId == 21881)
            ordinary = entity;
    });
    REQUIRE(ordinary.value != 0);
    CHECK_FALSE(world.ecs().has<RoomPlacementComponent>(ordinary));
    if (release)
    {
        REQUIRE(world.ecs().get<HealthComponent>(first).machineHitsRemaining == 1);
        REQUIRE(health::rules::applyMachineHit(world, first, hero(world)));
        CHECK(world.ecs().get<HealthComponent>(first).machineHitsRemaining == 0);
        CHECK(world.ecs().get<HealthComponent>(first).dead);
        CHECK_FALSE(health::rules::applyMachineHit(world, first, hero(world)));
        CHECK(run(world).releasedPlacements.empty());
        tick(world);
        CHECK(world.ecs().get<RoleStateComponent>(first).deathAnnounced);
        REQUIRE(room::rules::isPlacementReleased(world, {2010101, RoomPlacementKind::Machine, 0}));
    }
    kill(world, ordinary);
    returnToOrigin(world);
    CHECK((placed(world, RoomPlacementKind::Machine, 0).value == 0) == release);
    CHECK(placed(world, RoomPlacementKind::Machine, 3).value != 0);
    CHECK(run(world).releasedPlacements.size() == (release ? 1 : 0));
    int32_t ordinaryCount = 0;
    world.ecs().each<IdentityComponent>([&](Entity, const IdentityComponent& identity) {
        if (identity.configId == 21881 && identity.kind == SpawnKind::Role)
            ++ordinaryCount;
    });
    CHECK(ordinaryCount == 0);
}

TEST_CASE("RoomPlacement: exact pure queries and idempotent release survive clone snapshot and RNG continuation")
{
    PlacementFixture fixture;
    World world = makeWorld();
    finishVictory(world);
    const Entity goods = placed(world, RoomPlacementKind::Goods, 0);
    collectByOverlap(world, goods);
    const auto hash = world.hash();
    for (int32_t query = 0; query < 4; ++query)
    {
        CHECK(room::rules::isPlacementReleased(world, {2010101, RoomPlacementKind::Goods, 0}));
        CHECK_FALSE(room::rules::isPlacementReleased(world, {2010102, RoomPlacementKind::Goods, 0}));
        CHECK_FALSE(room::rules::isPlacementReleased(world, {2010101, RoomPlacementKind::Obstacle, 0}));
        CHECK_FALSE(room::rules::isPlacementReleased(world, {2010101, RoomPlacementKind::Machine, 0}));
        CHECK_FALSE(room::rules::isPlacementReleased(world, {2010101, RoomPlacementKind::Goods, 3}));
        room::rules::recordPlacementReleased(world, goods);
        CHECK(world.hash() == hash);
    }
    World cloned = world.clone();
    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    REQUIRE(cloned.hash() == hash);
    REQUIRE(restored.hash() == hash);
    for (World* branch : {&world, &cloned, &restored})
        returnToOrigin(*branch);
    for (int32_t frame = 0; frame < 30; ++frame)
    {
        CHECK(cloned.hash() == world.hash());
        CHECK(restored.hash() == world.hash());
        checkRng(world, cloned);
        checkRng(world, restored);
        tick(world);
        tick(cloned);
        tick(restored);
    }
    CHECK(restored.hash() == world.hash());
    CHECK(run(restored).releasedPlacements == std::vector<RoomPlacement>{{2010101, RoomPlacementKind::Goods, 0}});
    CHECK(placed(restored, RoomPlacementKind::Goods, 0).value == 0);
    CHECK(placed(restored, RoomPlacementKind::Goods, 3).value != 0);
}
