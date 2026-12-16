#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/ai/AiRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/LoadoutRules.h"

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 使用原始单 Boss 副本及其复活预算；不覆盖 AI、房间或副本配置。
World makeBossWorld(uint32_t players = 1)
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    REQUIRE(config.get<conf::RoomConfig>(2010401).monsterIds == std::vector<int32_t>{61220});
    WorldSetup setup;
    setup.seed = 31;
    setup.roomId = 2010401;
    setup.copyId = 104;
    setup.aiEnabled = true;
    for (uint32_t slot = 0; slot < players; ++slot)
    {
        auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
        player.level = 1;
        player.camp = 2;
        player.slot = slot;
        setup.players.push_back(player);
    }
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    REQUIRE(room::rules::maxRevives(world) > 0);
    return world;
}

// 配置身份定位 Boss，不依赖实体下标或生成顺序。
Entity bossIn(World& world)
{
    Entity boss;
    int32_t count = 0;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.kind == SpawnKind::Role && identity.roleType == EntityRoleType::kBoss)
        {
            boss = entity;
            ++count;
        }
    });
    REQUIRE(count == 1);
    REQUIRE(world.ecs().get<IdentityComponent>(boss).configId == 61220);
    ai::rules::ensureBrain(world, boss, world.ecs().get<IdentityComponent>(boss).aiDifficulty);
    REQUIRE(world.ecs().get<AiBrainComponent>(boss).aiId == 90820);
    REQUIRE(conf::Config::instance().getById<conf::battle::AiDef>(90820).treeId == 1);
    return boss;
}

// 每次都走完整调度，死亡、复活和 AI 的先后关系由生产 Schedule 决定。
void tickN(World& world, int32_t frames = 1)
{
    for (int32_t i = 0; i < frames; ++i)
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {}, {}, {}}));
}

// 仅延长本场技能冷却以隔离索敌和追击，避免 Boss 技能再次杀死观测对象。
void holdBossSkills(World& world, Entity boss)
{
    world.ecs().get<AiBrainComponent>(boss).skillIntervalMs = {"60000"_fx};
    for (auto& skill : world.ecs().get<SkillBookComponent>(boss).skills)
    {
        skill.cd = "60000"_fx;
        skill.aiLoadCd = "60000"_fx;
    }
}

// 等待真实房间入场与警告结束，不手工解除剧情或警告阻塞。
void enterFight(World& world, Entity boss)
{
    holdBossSkills(world, boss);
    for (int32_t i = 0; i < 600; ++i)
    {
        tickN(world);
        if (world.ecs().singleton<sim::RoomState>().state == mugen::RoomState::Process &&
            !room::rules::roleUpdatesBlocked(world, boss))
            return;
    }
    FAIL("Boss room did not enter an unblocked fight");
}

// 注入致命 HP 变化而非直接写死亡状态；完整死亡演出和房间复活准入均保留。
void killHero(World& world, Entity hero, Entity boss)
{
    const Fixed hp = world.ecs().get<HealthComponent>(hero).hp;
    REQUIRE(hp > Fixed{});
    health::rules::applyDelta(world, hero, -hp, HpCause::Hit, boss);
    tickN(world, 300);
    REQUIRE(world.ecs().get<HealthComponent>(hero).dead);
    REQUIRE(world.ecs().get<RoleStateComponent>(hero).state == RoleStateId::Death);
    REQUIRE(world.ecs().get<RoleStateComponent>(hero).deathCompleted);
    REQUIRE(world.ecs().get<RoleStateComponent>(hero).deathKiller == boss);
}

// 输入命令在房间阶段接受，下一帧 FSM 才执行复活；该帧的 AI 仍看到死亡角色。
void reviveHero(World& world, Entity hero, uint32_t slot)
{
    FrameInput input{world.frame() + 1, {}, {}, {}};
    input.systemCommands.push_back(ReviveCommand{slot});
    REQUIRE(world.tick(input));
    REQUIRE(world.ecs().get<RoleStateComponent>(hero).reviveRequested);
    REQUIRE(world.ecs().singleton<CopyRunState>().usedRevives == 1);
    REQUIRE_FALSE(world.ecs().singleton<sim::RoomState>().reviving);
    tickN(world);
    REQUIRE_FALSE(world.ecs().get<HealthComponent>(hero).dead);
    REQUIRE(world.ecs().get<HealthComponent>(hero).hp == world.ecs().get<HealthComponent>(hero).maxHp);
    REQUIRE(world.ecs().singleton<CopyRunState>().usedRevives == 1);
}

// 在包含 Boss 的同一可行走矩形内选远点，横向留出半径余量；纵深允许角色贴边。
void placeFarAway(World& world, Entity hero, Entity boss)
{
    const auto origin = world.ecs().get<TransformComponent>(boss).position;
    const auto heroRadius = world.ecs().get<HitboxesComponent>(hero).radius;
    const auto bossRadius = world.ecs().get<HitboxesComponent>(boss).radius;
    const auto radius = heroRadius > bossRadius ? heroRadius : bossRadius;
    const auto margin = radius + "1"_fx;
    Fixed distance;
    FixedVec3 chosen = origin;
    for (const auto& range : world.ecs().singleton<MapRegion>().moveRanges)
    {
        if (range.width <= margin * "2"_fx || origin.z < range.y + radius ||
            origin.z > range.y + range.height - radius || origin.x < range.x + bossRadius ||
            origin.x > range.x + range.width - bossRadius)
            continue;
        for (const Fixed x : {range.x + margin, range.x + range.width - margin})
        {
            const Fixed dx = x - origin.x;
            const Fixed absolute = dx < Fixed{} ? -dx : dx;
            if (absolute > distance)
            {
                distance = absolute;
                chosen = {x, Fixed{}, origin.z};
            }
        }
    }
    REQUIRE(distance > "500"_fx);
    world.ecs().get<TransformComponent>(hero).position = chosen;
}

// 边界用例只执行真实选目标与周期结算；空 Attack 状态隔离施法和移动的副作用。
void isolateTargetDecision(World& world, Entity boss)
{
    world.ecs().get<RoleStateComponent>(boss).state = RoleStateId::Attack;
    world.ecs().get<SkillCastComponent>(boss).skill = kNoSkill;
}
}  // namespace

TEST_CASE("ai target recovery: single boss reacquires a revived hero without new damage")
{
    World world = makeBossWorld();
    const Entity boss = bossIn(world);
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    enterFight(world, boss);
    world.ecs().get<TransformComponent>(hero).position = world.ecs().get<TransformComponent>(boss).position;
    world.ecs().get<TransformComponent>(hero).position.x += "10"_fx;
    tickN(world);
    REQUIRE(world.ecs().get<AiBrainComponent>(boss).alerted);
    REQUIRE(world.ecs().get<AiBrainComponent>(boss).target == hero);

    killHero(world, hero, boss);
    REQUIRE(world.ecs().singleton<sim::RoomState>().reviving);
    REQUIRE(world.ecs().get<AiBrainComponent>(boss).target == boss);
    REQUIRE(world.ecs().get<AiBrainComponent>(boss).alerted);
    REQUIRE(world.ecs().get<AiBrainComponent>(boss).threat.empty());
    placeFarAway(world, hero, boss);
    const Fixed bossHp = world.ecs().get<HealthComponent>(boss).hp;
    reviveHero(world, hero, 0);
    // AI 先于复活 FSM 执行，此时仍是无目标哨兵；下一帧必须立即重选，不能等十秒仇恨。
    REQUIRE(world.ecs().get<AiBrainComponent>(boss).target == boss);
    REQUIRE_FALSE(room::rules::roleUpdatesBlocked(world, boss));
    const auto before = world.ecs().get<TransformComponent>(boss).position;
    tickN(world);
    CHECK(world.ecs().get<AiBrainComponent>(boss).target == hero);
    CHECK(world.ecs().get<IntentComponent>(boss).target == hero);
    CHECK(world.ecs().get<IntentComponent>(boss).move.mode == MoveMode::Walk);
    CHECK(world.ecs().get<AiBrainComponent>(boss).lastAction == ai::AiAction::Chase);
    // Idle→Walk 的 FSM 转换帧清速度，Locomotion 在 state != prev 时保留该速度；后续完整帧才驱动追击。
    const auto firstState = world.ecs().get<RoleStateComponent>(boss).state;
    const auto firstPrevious = world.ecs().get<RoleStateComponent>(boss).prev;
    const auto firstX = world.ecs().get<TransformComponent>(boss).position.x;
    int32_t movementWaitFrames = 0;
    while (world.ecs().get<TransformComponent>(boss).position.x == before.x && movementWaitFrames < 3)
    {
        tickN(world);
        ++movementWaitFrames;
    }
    const auto after = world.ecs().get<TransformComponent>(boss).position;
    INFO("movement wait frames=" << movementWaitFrames << ", first state=" << static_cast<int32_t>(firstState)
         << ", first previous=" << static_cast<int32_t>(firstPrevious) << ", before x=" << before.x.toInt()
         << ", first x=" << firstX.toInt() << ", after x=" << after.x.toInt()
         << ", hero x=" << world.ecs().get<TransformComponent>(hero).position.x.toInt());
    CHECK(after.x != before.x);
    const auto towardHero = world.ecs().get<TransformComponent>(hero).position.x - before.x;
    CHECK((after.x - before.x) * towardHero > Fixed{});
    CHECK_FALSE(world.ecs().get<DisplacementComponent>(boss).wall);
    CHECK(world.ecs().get<AiBrainComponent>(boss).target == hero);
    CHECK(world.ecs().get<AiBrainComponent>(boss).threat.empty());
    CHECK(world.ecs().get<HealthComponent>(boss).hp == bossHp);
}

TEST_CASE("ai target recovery: revival preserves another living player's locked target")
{
    World world = makeBossWorld(2);
    const Entity boss = bossIn(world);
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    const Entity other = world.ecs().singleton<PlayerSlots>().entities.at(1);
    enterFight(world, boss);
    // 指定已存在的合法锁定目标，检查队友死亡复活不会强制抢走该目标。
    world.ecs().get<AiBrainComponent>(boss).alerted = true;
    world.ecs().get<AiBrainComponent>(boss).target = other;
    killHero(world, hero, boss);
    REQUIRE(world.ecs().get<AiBrainComponent>(boss).target == other);
    reviveHero(world, hero, 0);
    tickN(world);
    CHECK(world.ecs().get<AiBrainComponent>(boss).target == other);
    CHECK(world.ecs().get<IntentComponent>(boss).target == other);
    CHECK(world.ecs().get<AiBrainComponent>(boss).threat.empty());
}

TEST_CASE("ai target recovery: absent and stale targets reacquire an eligible enemy")
{
    World world = makeBossWorld();
    const Entity boss = bossIn(world);
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    isolateTargetDecision(world, boss);
    auto& brain = world.ecs().get<AiBrainComponent>(boss);
    brain.alerted = true;
    SUBCASE("self sentinel") { brain.target = boss; }
    SUBCASE("empty handle") { brain.target = {}; }
    SUBCASE("recycled handle")
    {
        const Entity stale = world.ecs().create();
        world.ecs().destroy(stale);
        world.ecs().flushDestroyed();
        brain.target = stale;
    }
    // AI 使用阵营组，不能因攻击掩码为空而缩小原有候选范围。
    world.ecs().get<IdentityComponent>(boss).hostileMask = kNoCamp;
    ai::rules::updateAgent(world, boss);
    CHECK(brain.target == hero);
    CHECK(world.ecs().get<IntentComponent>(boss).target == hero);
}

TEST_CASE("ai target recovery: ordinary selection and threat reject ineligible roles")
{
    World world = makeBossWorld(2);
    const Entity boss = bossIn(world);
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    const Entity other = world.ecs().singleton<PlayerSlots>().entities.at(1);
    isolateTargetDecision(world, boss);
    world.ecs().get<IdentityComponent>(boss).camp = EntityCamp::Enemy;
    world.ecs().get<IdentityComponent>(hero).camp = EntityCamp::Our;
    world.ecs().get<TransformComponent>(hero).position = world.ecs().get<TransformComponent>(boss).position;
    world.ecs().get<TransformComponent>(other).position = world.ecs().get<TransformComponent>(boss).position;
    SUBCASE("death flag") { world.ecs().get<HealthComponent>(hero).dead = true; }
    SUBCASE("death state") { world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Death; }
    SUBCASE("hit disabled") { world.ecs().get<HealthComponent>(hero).beHitEnabled = false; }
    SUBCASE("stealth") { world.ecs().get<StatusFlagsComponent>(hero).add(ExtraState::Stealth); }
    SUBCASE("same camp") { world.ecs().get<IdentityComponent>(hero).camp = EntityCamp::Enemy; }
    SUBCASE("same camp group") { world.ecs().get<IdentityComponent>(hero).camp = EntityCamp::EnemyFriend; }
    SUBCASE("inactive") { world.ecs().add(hero, InactiveComponent{}); }
    SUBCASE("despawning") { world.ecs().add(hero, DespawningComponent{}); }
    SUBCASE("missing identity") { world.ecs().remove<IdentityComponent>(hero); }
    SUBCASE("non-role identity") { world.ecs().get<IdentityComponent>(hero).kind = SpawnKind::Effect; }
    SUBCASE("missing health") { world.ecs().remove<HealthComponent>(hero); }
    auto& brain = world.ecs().get<AiBrainComponent>(boss);
    // 两种警戒状态都必须舍弃旧目标，重新选择另一名有效敌人。
    for (const bool alerted : {true, false})
    {
        brain.alerted = alerted;
        brain.target = hero;
        ai::rules::updateAgent(world, boss);
        CHECK(brain.target == other);
        CHECK(world.ecs().get<IntentComponent>(boss).target == other);
    }
    // 保留有效锁定后进入十秒结算；自身及无效来源即使权重更高也不能抢走目标。
    brain.alerted = true;
    brain.target = other;
    brain.changeTargetMs = "10000"_fx - world.ecs().singleton<WorldClock>().dtMs;
    ai::rules::addThreat(world, boss, other, "10"_fx);
    ai::rules::addThreat(world, boss, hero, "100"_fx);
    ai::rules::addThreat(world, boss, boss, "200"_fx);
    ai::rules::updateAgent(world, boss);
    CHECK(brain.target == other);
    CHECK(world.ecs().get<IntentComponent>(boss).target == other);
    CHECK(brain.threat.empty());
    CHECK(brain.changeTargetMs == Fixed{});
}

TEST_CASE("ai target recovery: an eligible existing target keeps its lock without threat")
{
    World world = makeBossWorld(2);
    const Entity boss = bossIn(world);
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    const Entity other = world.ecs().singleton<PlayerSlots>().entities.at(1);
    isolateTargetDecision(world, boss);
    const auto position = world.ecs().get<TransformComponent>(boss).position;
    world.ecs().get<TransformComponent>(hero).position = position;
    world.ecs().get<TransformComponent>(other).position = position;
    auto& brain = world.ecs().get<AiBrainComponent>(boss);
    SUBCASE("alerted") { brain.alerted = true; }
    SUBCASE("unalerted in sight") { brain.alerted = false; }
    // 较早生成的有效候选者也不能抢走已经合法锁定的后生成角色。
    brain.target = other;
    ai::rules::updateAgent(world, boss);
    CHECK(brain.target == other);
    CHECK(world.ecs().get<IntentComponent>(boss).target == other);
    CHECK(brain.threat.empty());
}

TEST_CASE("ai target recovery: valid threat retains the ten second strict weight switch")
{
    World world = makeBossWorld(2);
    const Entity boss = bossIn(world);
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    const Entity other = world.ecs().singleton<PlayerSlots>().entities.at(1);
    isolateTargetDecision(world, boss);
    auto& brain = world.ecs().get<AiBrainComponent>(boss);
    brain.alerted = true;
    brain.target = hero;
    Fixed damage = "20"_fx;
    SUBCASE("higher weight switches") {}
    SUBCASE("equal weight keeps the lock") { damage = "10"_fx; }
    ai::rules::addThreat(world, boss, hero, "10"_fx);
    ai::rules::addThreat(world, boss, other, damage);
    ai::rules::updateAgent(world, boss);
    CHECK(brain.target == hero);
    CHECK(brain.threat.size() == 2);
    brain.changeTargetMs = "10000"_fx - world.ecs().singleton<WorldClock>().dtMs;
    ai::rules::updateAgent(world, boss);
    CHECK(brain.target == (damage > "10"_fx ? other : hero));
    CHECK(brain.threat.empty());
    CHECK(brain.changeTargetMs == Fixed{});
    // 周期结算发生在当帧 Intent 之后，新的目标从下一次决策开始生效。
    CHECK(world.ecs().get<IntentComponent>(boss).target == hero);
    ai::rules::updateAgent(world, boss);
    CHECK(world.ecs().get<IntentComponent>(boss).target == brain.target);
}

TEST_CASE("ai target recovery: living taunt keeps priority and freezes the threat timer")
{
    World world = makeBossWorld(2);
    const Entity boss = bossIn(world);
    const Entity taunt = world.ecs().singleton<PlayerSlots>().entities.at(0);
    const Entity other = world.ecs().singleton<PlayerSlots>().entities.at(1);
    isolateTargetDecision(world, boss);
    // 嘲讽仍按原存活契约覆盖普通资格，不把普通索敌规则扩展到 Buff 嘲讽。
    world.ecs().get<IdentityComponent>(taunt).camp = world.ecs().get<IdentityComponent>(boss).camp;
    world.ecs().get<HealthComponent>(taunt).beHitEnabled = false;
    world.ecs().get<StatusFlagsComponent>(taunt).add(ExtraState::Stealth);
    world.ecs().get<TauntTableComponent>(boss).entries.push_back({taunt, "1"_fx});
    auto& brain = world.ecs().get<AiBrainComponent>(boss);
    brain.alerted = true;
    brain.target = other;
    brain.changeTargetMs = "9999"_fx;
    ai::rules::addThreat(world, boss, other, "100"_fx);
    ai::rules::updateAgent(world, boss);
    CHECK(brain.target == taunt);
    CHECK(world.ecs().get<IntentComponent>(boss).target == taunt);
    CHECK(brain.changeTargetMs == "9999"_fx);
    CHECK(brain.threat.size() == 1);
}
