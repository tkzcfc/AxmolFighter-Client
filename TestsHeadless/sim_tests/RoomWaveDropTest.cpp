#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/role/RoleSpawn.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <cstring>

using namespace mugen;
using namespace mugen::sim;
using Room = mugen::sim::RoomState;

namespace
{
void loadAssets()
{
    buff_test::loadAssets();
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
}

const conf::CopyConfig& copyRow(int32_t id)
{
    loadAssets();
    return conf::Config::instance().get<conf::CopyConfig>(id);
}

int32_t roleId(EntityRoleType type)
{
    for (const auto& row : conf::Config::instance().table<conf::battle::RoleDef>())
        if (row.roleType == static_cast<int32_t>(type) && !character_class::fromRoleId(row.id))
            return row.id;
    REQUIRE_MESSAGE(false, "A configured role of the requested type is required");
    return 0;
}

World makeWorld(int32_t copyId = 305)
{
    const auto& copy = copyRow(copyId);
    const auto& stage = conf::Config::instance().get<conf::StageConfig>(copy.stageId);
    WorldSetup setup;
    setup.seed = 314159;
    setup.copyId = copyId;
    setup.roomId = stage.roomId;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level = 1;
    player.slot = 0;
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

void tick(World& world, int32_t count = 1)
{
    for (int32_t frame = 0; frame < count; ++frame)
        world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

std::vector<Entity> enemies(const World& world)
{
    std::vector<Entity> result;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.kind == SpawnKind::Role &&
            (identity.roleType == EntityRoleType::kMonster || identity.roleType == EntityRoleType::kElite ||
             identity.roleType == EntityRoleType::kBoss) &&
            !world.ecs().has<InactiveComponent>(entity) && !world.ecs().has<DespawningComponent>(entity))
            result.push_back(entity);
    });
    return result;
}

void kill(World& world, Entity entity)
{
    health::rules::applyDelta(world, entity, -world.ecs().get<HealthComponent>(entity).hp,
                              HpCause::Hit, hero(world), {});
    REQUIRE(world.ecs().get<HealthComponent>(entity).dead);
}

void killEnemies(World& world)
{
    const auto targets = enemies(world);
    REQUIRE_FALSE(targets.empty());
    for (const Entity entity : targets)
        kill(world, entity);
}

bool recordedVictory(const World& world)
{
    const auto& states = world.ecs().singleton<Room>().recorded;
    return std::find(states.begin(), states.end(), mugen::RoomState::FightVictory) != states.end();
}

void reachProcess(World& world)
{
    for (int32_t frame = 0; frame < 600 && world.ecs().singleton<Room>().state != mugen::RoomState::Process; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
}

void reachFirstWave(World& world)
{
    reachProcess(world);
    killEnemies(world);
    for (int32_t frame = 0; frame < 900 && world.ecs().singleton<Room>().wave == 0; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().wave == 1);
    REQUIRE(enemies(world).size() > 0);
    CHECK_FALSE(world.ecs().singleton<Room>().victory);
    CHECK_FALSE(world.ecs().singleton<Room>().failure);
    CHECK_FALSE(recordedVictory(world));
    CHECK(world.ecs().singleton<EventQueue<SpawnRequest>>().empty());
}

// 父房与模板刻意给出不同规则；只有放置数组属于模板。
class WaveFixture
{
public:
    WaveFixture()
        : m_copy(copyRow(305)),
          m_parent(conf::Config::instance().get<conf::RoomConfig>(
              conf::Config::instance().get<conf::StageConfig>(m_copy.value().stageId).roomId)),
          m_wave(conf::Config::instance().get<conf::RoomConfig>(m_parent.value().battleRuleParam.at(0))),
          m_monster(conf::Config::instance().get<conf::battle::RoleDef>(roleId(EntityRoleType::kMonster))),
          m_elite(conf::Config::instance().get<conf::battle::RoleDef>(roleId(EntityRoleType::kElite))),
          m_boss(conf::Config::instance().get<conf::battle::RoleDef>(roleId(EntityRoleType::kBoss))),
          m_guardian(conf::Config::instance().get<conf::battle::RoleDef>(5004))
    {
        m_copy.value().addLevel = 7;
        auto& parent = m_parent.value();
        auto& wave = m_wave.value();
        REQUIRE(parent.id != wave.id);
        parent.roomType = EnumRoomType::Normal;
        parent.battleRuleType = static_cast<int32_t>(EnumBattleRule::Defense);
        parent.battleRuleParam = {wave.id};
        parent.isWarning = {0, 0};
        parent.actorBuffIds.clear();
        parent.obstacleIds.clear();
        parent.goodIds.clear();
        parent.portalIds.clear();
        parent.monsterAiDifficulty = 2;
        parent.monsterLevels = {11, 22, 33};
        parent.monsterDropGoods = {{100, 0, 37}, {0, 100, 81}};
        parent.monsterIds = {5004, -1, m_monster.value().id, m_elite.value().id, m_boss.value().id};
        parent.monsterPosX = {400, 0, 700, 1000, 1300};
        parent.monsterPosZ = {130, 0, 100, 150, 200};
        parent.monsterVectorX = {1, 1, -1, 1, -1};
        wave.monsterIds = {m_monster.value().id, -1, 0, m_elite.value().id, m_boss.value().id};
        wave.monsterPosX = {750, 0, 0, 1050, 1350};
        wave.monsterPosZ = {100, 0, 0, 150, 200};
        wave.monsterVectorX = {-1, 1, 1, 1, -1};
        wave.monsterAiDifficulty = 5;
        wave.monsterLevels = {71, 72, 73};
        wave.monsterDropGoods = {{0, 0, 0}, {0, 0, 0}};
        m_guardian.value().buffIds.clear();
        m_guardian.value().timeRage.clear();
        for (auto* row : {&m_monster.value(), &m_elite.value(), &m_boss.value()})
        {
            row->buffIds.clear();
            row->timeRage.clear();
            row->deathDisplacementId = -1;
            row->deathEffectId = -1;
            row->koEffectId = -1;
            row->isPassRoom = 0;
        }
    }

    conf::RoomConfig& parent() { return m_parent.value(); }
    conf::RoomConfig& wave() { return m_wave.value(); }
    int32_t monster() { return m_monster.value().id; }

private:
    test::ScopedConfigOverride<conf::CopyConfig> m_copy;
    test::ScopedConfigOverride<conf::RoomConfig> m_parent;
    test::ScopedConfigOverride<conf::RoomConfig> m_wave;
    test::ScopedConfigOverride<conf::battle::RoleDef> m_monster;
    test::ScopedConfigOverride<conf::battle::RoleDef> m_elite;
    test::ScopedConfigOverride<conf::battle::RoleDef> m_boss;
    test::ScopedConfigOverride<conf::battle::RoleDef> m_guardian;
};

// 显式角色类型给出期待值，避免复用被测 helper 计算测试答案。
void checkFacts(const World& world, const conf::RoomConfig& placement)
{
    const auto targets = enemies(world);
    REQUIRE(targets.size() == 3);
    for (const Entity entity : targets)
    {
        const auto identity = world.ecs().get<IdentityComponent>(entity);
        int32_t level = 0;
        Fixed hp, ep;
        switch (identity.roleType)
        {
        case EntityRoleType::kMonster:
            level = 18;
            hp = "100"_fx;
            break;
        case EntityRoleType::kElite:
            level = 29;
            ep = "100"_fx;
            break;
        case EntityRoleType::kBoss:
            level = 40;
            hp = "37"_fx;
            ep = "81"_fx;
            break;
        case EntityRoleType::kNone:
        case EntityRoleType::kHero:
        case EntityRoleType::kSummon:
        case EntityRoleType::kMachine:
        case EntityRoleType::kCopperOre:
        case EntityRoleType::kSilverOre:
        case EntityRoleType::kGoldOre:
        case EntityRoleType::kAthena:
        case EntityRoleType::kMonsterMachine:
        case EntityRoleType::kCrystal:
        case EntityRoleType::kMax:
            REQUIRE_MESSAGE(false, "Only normal room enemy types belong to this fixture");
            break;
        }
        CHECK(identity.level == level);
        CHECK(identity.aiDifficulty == 2);
        CHECK(identity.born.stage == SpawnStage::Room);
        REQUIRE(world.ecs().has<DropTableComponent>(entity));
        const auto& table = world.ecs().get<DropTableComponent>(entity);
        CHECK(table.hpRate == hp);
        CHECK(table.epRate == ep);
        CHECK(table.goods.empty());
        CHECK_FALSE(world.ecs().has<RoomPlacementComponent>(entity));
        const auto found = std::find(placement.monsterIds.begin(), placement.monsterIds.end(), identity.configId);
        REQUIRE(found != placement.monsterIds.end());
        const auto index = static_cast<size_t>(found - placement.monsterIds.begin());
        const auto& transform = world.ecs().get<TransformComponent>(entity);
        CHECK(transform.position.x == Fixed::fromInt(placement.monsterPosX.at(index)));
        CHECK(transform.position.z == Fixed::fromInt(placement.monsterPosZ.at(index)));
        CHECK(transform.towardX == placement.monsterVectorX.at(index));
        CHECK(world.ecs().get<StatsComponent>(entity).base ==
              role::rules::loadAttributes(conf::Config::instance().get<conf::battle::RoleDef>(identity.configId), level));
    }
}

void checkRng(const Random& first, const Random& second)
{
    auto a = first;
    auto b = second;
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

TEST_CASE("RoomWaveDrop: initial and queued defense roles use parent difficulty levels and explicit type rates")
{
    WaveFixture fixture;
    World world = makeWorld();
    CHECK(room::rules::monsterLevelBonus(world) == 7);
    checkFacts(world, fixture.parent());
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.roleType == EntityRoleType::kAthena)
        {
            REQUIRE(world.ecs().has<DropTableComponent>(entity));
            CHECK(world.ecs().get<DropTableComponent>(entity).hpRate == Fixed{});
            CHECK(world.ecs().get<DropTableComponent>(entity).epRate == Fixed{});
        }
        if (identity.playerSlot)
            CHECK_FALSE(world.ecs().has<DropTableComponent>(entity));
    });
    reachFirstWave(world);
    checkFacts(world, fixture.wave());
    CHECK(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
    CHECK_FALSE(world.ecs().singleton<Room>().waveReady);
    CHECK(world.ecs().singleton<Room>().waveTimerMs == Fixed{});
    CHECK(world.ecs().singleton<CopyRunState>().releasedPlacements.empty());
}

TEST_CASE("RoomWaveDrop: explicit zero parent rates materialize and suppress initial and wave potion RNG")
{
    WaveFixture fixture;
    fixture.parent().monsterDropGoods = {{0, 0, 0}, {0, 0, 0}};
    fixture.wave().monsterDropGoods = {{100, 100, 100}, {100, 100, 100}};
    World world = makeWorld();
    const auto initialRandom = world.ecs().singleton<RngState>().random;
    for (const Entity entity : enemies(world))
    {
        REQUIRE(world.ecs().has<DropTableComponent>(entity));
        CHECK(world.ecs().get<DropTableComponent>(entity).hpRate == Fixed{});
        CHECK(world.ecs().get<DropTableComponent>(entity).epRate == Fixed{});
    }
    reachFirstWave(world);
    checkRng(initialRandom, world.ecs().singleton<RngState>().random);
    for (const Entity entity : enemies(world))
    {
        REQUIRE(world.ecs().has<DropTableComponent>(entity));
        CHECK(world.ecs().get<DropTableComponent>(entity).hpRate == Fixed{});
        CHECK(world.ecs().get<DropTableComponent>(entity).epRate == Fixed{});
    }
    killEnemies(world);
    tick(world, 300);
    CHECK(enemies(world).empty());
    CHECK(world.ecs().singleton<Room>().victory);
    checkRng(initialRandom, world.ecs().singleton<RngState>().random);
    int32_t goods = 0;
    world.ecs().each<GoodsStateComponent>([&](Entity, const GoodsStateComponent&) { ++goods; });
    CHECK(goods == 0);
}

TEST_CASE("RoomWaveDrop: seeded real wave death rolls both parent potions once with runtime metadata absent")
{
    WaveFixture fixture;
    fixture.parent().monsterIds = {5004, fixture.monster()};
    fixture.parent().monsterPosX = {400, 1000};
    fixture.parent().monsterPosZ = {130, 130};
    fixture.parent().monsterDropGoods = {{100, 0, 0}, {100, 0, 0}};
    fixture.wave().monsterIds = {fixture.monster()};
    fixture.wave().monsterPosX = {1000};
    fixture.wave().monsterPosZ = {130};
    World world = makeWorld();
    reachFirstWave(world);
    auto expectedRandom = world.ecs().singleton<RngState>().random;
    expectedRandom.randomF(Fixed{}, "100"_fx);
    expectedRandom.randomF(Fixed{}, "100"_fx);
    for (int32_t goods = 0; goods < 2; ++goods)
    {
        expectedRandom.randomF("-0.3"_fx, "0.3"_fx);
        expectedRandom.randomF("-0.16"_fx, "0.16"_fx);
    }
    const Entity target = enemies(world).at(0);
    kill(world, target);
    const int32_t hpId = conf::Config::instance().goodsDropId(conf::GoodsDropRole::HpPotion);
    const int32_t epId = conf::Config::instance().goodsDropId(conf::GoodsDropRole::EpPotion);
    int32_t hpDrops = 0, epDrops = 0, removals = 0;
    for (int32_t frame = 0; frame < 300; ++frame)
    {
        tick(world);
        for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
        {
            if (const auto* spawn = std::get_if<EntitySpawned>(&event.payload);
                spawn && spawn->kind == PresentEntityKind::Goods)
            {
                hpDrops += spawn->configId == hpId;
                epDrops += spawn->configId == epId;
                CHECK_FALSE(world.ecs().has<RoomPlacementComponent>(event.entity));
                CHECK_FALSE(world.ecs().has<DropTableComponent>(event.entity));
            }
            if (std::holds_alternative<EntityDespawned>(event.payload) && event.entity == target)
                ++removals;
        }
    }
    CHECK_FALSE(world.ecs().alive(target));
    CHECK(hpDrops == 1);
    CHECK(epDrops == 1);
    CHECK(removals == 1);
    checkRng(expectedRandom, world.ecs().singleton<RngState>().random);
    CHECK(world.ecs().singleton<CopyRunState>().releasedPlacements.empty());
}

TEST_CASE("RoomWaveDrop: P12 entry preserves retained role tables and absent runtime metadata")
{
    loadAssets();
    auto& config = conf::Config::instance();
    test::ScopedConfigOverride origin(config.get<conf::RoomConfig>(2010101));
    test::ScopedConfigOverride destination(config.get<conf::RoomConfig>(2010102));
    test::ScopedConfigOverride retainedRow(config.get<conf::battle::RoleDef>(roleId(EntityRoleType::kSummon)));
    retainedRow.value().isPassRoom = 1;
    retainedRow.value().buffIds.clear();
    retainedRow.value().timeRage.clear();
    origin.value().battleRuleType = static_cast<int32_t>(EnumBattleRule::None);
    origin.value().isWarning = {0, 0};
    origin.value().obstacleIds.clear();
    origin.value().goodIds.clear();
    destination.value().monsterDropGoods = {{93, 94, 95}, {96, 97, 98}};
    World world = makeWorld(101);
    RoleSpawnParams params;
    params.roleId = retainedRow.value().id;
    params.camp = static_cast<int32_t>(EntityCamp::OurFriend);
    params.level = 1;
    params.position = {"400"_fx, {}, "130"_fx};
    params.dropRates = RoomMonsterDropRates{"17"_fx, "43"_fx};
    role::rules::spawnRole(world, params);
    params.dropRates.reset();
    role::rules::spawnRole(world, params);
    tick(world);
    std::vector<Entity> retained;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.configId == params.roleId && identity.kind == SpawnKind::Role)
            retained.push_back(entity);
    });
    REQUIRE(retained.size() == 2);
    const int32_t goodsId = config.goodsDropId(conf::GoodsDropRole::HpPotion);
    world.ecs().get<DropTableComponent>(retained[0]).goods = {goodsId, goodsId};
    REQUIRE_FALSE(world.ecs().has<DropTableComponent>(retained[1]));
    reachProcess(world);
    killEnemies(world);
    for (int32_t frame = 0; frame < 900 && world.ecs().singleton<Room>().state != mugen::RoomState::End; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().victory);
    Entity portal;
    world.ecs().each<PortalStateComponent>([&](Entity entity, const PortalStateComponent& state) {
        if (state.roomId == destination.value().id)
            portal = entity;
    });
    REQUIRE(portal.value != 0);
    REQUIRE(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
    world.ecs().get<TransformComponent>(hero(world)).position = world.ecs().get<TransformComponent>(portal).position;
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().transferRoom == destination.value().id);
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == destination.value().id);
    REQUIRE(world.ecs().alive(retained[0]));
    REQUIRE(world.ecs().alive(retained[1]));
    const auto& table = world.ecs().get<DropTableComponent>(retained[0]);
    CHECK(table.hpRate == "17"_fx);
    CHECK(table.epRate == "43"_fx);
    CHECK(table.goods == std::vector<int32_t>{goodsId, goodsId});
    CHECK_FALSE(world.ecs().has<DropTableComponent>(retained[1]));
    CHECK_FALSE(world.ecs().has<RoomPlacementComponent>(retained[0]));
    CHECK_FALSE(world.ecs().has<RoomPlacementComponent>(retained[1]));
    CHECK(world.ecs().get<IdentityComponent>(retained[0]).level == 1);
}

TEST_CASE("RoomWaveDrop: snapshot and clone continue defense countdown materialization and drops with identical RNG")
{
    WaveFixture fixture;
    World world = makeWorld();
    reachProcess(world);
    killEnemies(world);
    for (int32_t frame = 0; frame < 600 && world.ecs().singleton<Room>().waveTimerMs == Fixed{}; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().waveTimerMs > Fixed{});
    REQUIRE(world.ecs().singleton<Room>().wave == 0);
    World cloned = world.clone();
    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    REQUIRE(cloned.hash() == world.hash());
    REQUIRE(restored.hash() == world.hash());
    bool sawWave = false;
    for (int32_t frame = 0; frame < 400; ++frame)
    {
        const bool waveActive = world.ecs().singleton<Room>().wave == 1;
        if (waveActive && !sawWave)
        {
            checkFacts(world, fixture.wave());
            checkFacts(cloned, fixture.wave());
            checkFacts(restored, fixture.wave());
            for (World* branch : {&world, &cloned, &restored})
                killEnemies(*branch);
            sawWave = true;
        }
        tick(world);
        tick(cloned);
        tick(restored);
        CHECK(cloned.hash() == world.hash());
        CHECK(restored.hash() == world.hash());
        checkRng(world.ecs().singleton<RngState>().random, cloned.ecs().singleton<RngState>().random);
        checkRng(world.ecs().singleton<RngState>().random, restored.ecs().singleton<RngState>().random);
    }
    CHECK(sawWave);
    CHECK(world.ecs().singleton<Room>().victory);
    CHECK(enemies(world).empty());
}
