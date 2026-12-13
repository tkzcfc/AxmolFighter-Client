#include "doctest.h"
#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/MotionPlayer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/room/RoomSpawnRules.h"

#include <algorithm>
#include <limits>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 使用有真实死亡时长的动作，避免空文件路径永不完成或缺资源立即完成掩盖时序问题。
constexpr const char* kObstacleMotion = "/mugen/motion/monster/zhangaiwu_baoxiangtong.motion";

// 在独立用例中借用一行有效配置；作用域覆盖器负责完整恢复。
template <class T>
const T& fixtureRow()
{
    buff_test::loadAssets();
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
    const auto& rows = conf::Config::instance().table<T>();
    const auto found = std::find_if(rows.begin(), rows.end(), [](const T& row) { return row.id > 0; });
    REQUIRE(found != rows.end());
    return *found;
}

// 隔离障碍判定所需配置和实体，所有覆盖随用例恢复。
class ObstacleFixture
{
public:
    // 设定独立命中规则并测量真实死亡动作时长。
    ObstacleFixture()
        : m_obstacle(fixtureRow<conf::ObstacleConfig>()),
          m_effect(fixtureRow<conf::battle::EffectDef>()),
          m_hit(fixtureRow<conf::battle::HitDef>())
    {
        const int32_t effectId = m_effect.value().id;
        const int32_t hitId = m_hit.value().id;
        m_effect.value() = conf::battle::EffectDef{};
        m_effect.value().id = effectId;
        m_effect.value().hitId = hitId;
        m_effect.value().hitTarget = static_cast<int32_t>(conf::battle::EffectHitTarget::Enemy);
        m_effect.value().autoRelease = 1;
        m_effect.value().nextEffectId = -1;
        m_effect.value().positionType = 2;
        m_effect.value().orientationX = 2;
        m_hit.value() = conf::battle::HitDef{};
        m_hit.value().id = hitId;
        m_hit.value().hitCounts = -1;
        m_hit.value().hitInterval = -1;
        m_hit.value().hitMust = 1;
        m_obstacle.value().deathDisplacementId = -1;
        m_obstacle.value().deathEffectId = -1;
        m_obstacle.value().hitCounts = 3;

        WorldSetup setup;
        setup.seed = 31;
        setup.aiEnabled = false;
        REQUIRE(world.init(setup));
        owner = buff_test::spawnActor(world, static_cast<int32_t>(EntityRoleType::kHero),
                                     static_cast<int32_t>(EntityCamp::Our),
                                     static_cast<int32_t>(EntityCamp::Enemy), 1);
        effect = world.ecs().create();
        IdentityComponent identity;
        identity.kind = SpawnKind::Effect;
        identity.camp = EntityCamp::Neutral;
        identity.roleType = EntityRoleType::kNone;
        world.ecs().add(effect, identity);
        EffectInfoComponent info;
        info.configId = effectId;
        info.owner = owner;
        world.ecs().add(effect, info);
        world.ecs().add(effect, HitTrackerComponent{});
        world.ecs().add(effect, PauseComponent{});
        world.ecs().add(effect, TransformComponent{});

        MotionPlayer player;
        REQUIRE(player.bind(kObstacleMotion));
        REQUIRE(player.play("death", {}, false));
        deathDurationMs = player.getDurationMs();
        REQUIRE(deathDurationMs > 1);
    }

    // 生成真实装配的障碍；仅把动作资源固定为可测量时长的夹具。
    Entity obstacle(int32_t hits = 3)
    {
        TransformComponent transform;
        transform.position = {"400"_fx, {}, "130"_fx};
        const Entity entity = room::rules::spawnObstacle(world, m_obstacle.value().id, transform, 1);
        REQUIRE(world.ecs().alive(entity));
        world.ecs().get<ObstacleStateComponent>(entity).hits = hits;
        world.ecs().get<MotionStateComponent>(entity).motionFile = kObstacleMotion;
        return entity;
    }

    conf::battle::HitDef& hit() { return m_hit.value(); }
    conf::battle::EffectDef& effectDef() { return m_effect.value(); }
    conf::ObstacleConfig& obstacleDef() { return m_obstacle.value(); }

    // 各用例拥有独立世界和攻击来源。
    World world;
    Entity owner;
    Entity effect;
    int32_t deathDurationMs = 0;

private:
    // 仅覆盖借用的行，不增加或删除共享表条目。
    test::ScopedConfigOverride<conf::ObstacleConfig> m_obstacle;
    test::ScopedConfigOverride<conf::battle::EffectDef> m_effect;
    test::ScopedConfigOverride<conf::battle::HitDef> m_hit;
};

// 显式接触不依赖测试角色的碰撞盒布局。
void contact(World& world, Entity effect, Entity obstacle, ContactPhase phase = ContactPhase::Began)
{
    world.ecs().singleton<EventQueue<ContactEvent>>().push({effect, obstacle, phase, {}});
}

// 推进真实逻辑动画与障碍死亡体，保留请求供断言观察。
void advanceDeath(World& world, int32_t dtMs)
{
    world.ecs().singleton<EventQueue<ContactEvent>>().clear();
    auto& clock = world.ecs().singleton<WorldClock>();
    ++clock.frame;
    clock.dtMs = Fixed::fromInt(dtMs);
    runAnimation(world);
    runObstacle(world);
}

// 检查障碍与特效的独立计数均未受拒绝接触影响。
void checkRejected(ObstacleFixture& fixture, Entity obstacle, int32_t hits = 3)
{
    runObstacle(fixture.world);
    CHECK(fixture.world.ecs().get<ObstacleStateComponent>(obstacle).hits == hits);
    const auto& tracker = fixture.world.ecs().get<HitTrackerComponent>(fixture.effect);
    CHECK(tracker.hitCount == 0);
    CHECK(tracker.hitTargets.empty());
    CHECK(tracker.hitInterval == Fixed{});
}
}  // namespace

TEST_CASE("obstacle lifecycle: only Our and OurFriend sources may hit")
{
    for (const auto camp : {EntityCamp::Our, EntityCamp::OurFriend, EntityCamp::Enemy,
                            EntityCamp::EnemyFriend, EntityCamp::Neutral})
    {
        CAPTURE(static_cast<uint32_t>(camp));
        ObstacleFixture f;
        const Entity obstacle = f.obstacle();
        f.world.ecs().get<IdentityComponent>(f.owner).camp = camp;
        contact(f.world, f.effect, obstacle);
        runObstacle(f.world);
        const bool accepted = camp == EntityCamp::Our || camp == EntityCamp::OurFriend;
        CHECK(f.world.ecs().get<ObstacleStateComponent>(obstacle).hits == (accepted ? 2 : 3));
        CHECK(f.world.ecs().get<HitTrackerComponent>(f.effect).hitCount == (accepted ? 1 : 0));
    }
}

TEST_CASE("obstacle lifecycle: obstacle dispatch is independent of role hitTarget filtering")
{
    ObstacleFixture f;
    const Entity obstacle = f.obstacle();
    f.effectDef().hitTarget = static_cast<int32_t>(conf::battle::EffectHitTarget::Ally);
    contact(f.world, obstacle, f.effect);
    runObstacle(f.world);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(obstacle).hits == 2);
    CHECK(f.world.ecs().get<HitTrackerComponent>(f.effect).hitCount == 1);
}

TEST_CASE("obstacle lifecycle: missing and no-hit configs reject contacts")
{
    ObstacleFixture f;
    const Entity obstacle = f.obstacle();
    SUBCASE("missing effect")
    {
        f.world.ecs().get<EffectInfoComponent>(f.effect).configId = std::numeric_limits<int32_t>::max();
    }
    SUBCASE("no hit") { f.effectDef().hitId = -1; }
    SUBCASE("zero hit reference") { f.effectDef().hitId = 0; }
    SUBCASE("missing hit") { f.effectDef().hitId = std::numeric_limits<int32_t>::max(); }
    SUBCASE("zero allowed hits") { f.hit().hitCounts = 0; }
    contact(f.world, f.effect, obstacle);
    checkRejected(f, obstacle);
}

TEST_CASE("obstacle lifecycle: End and unavailable sources cannot consume durability")
{
    ObstacleFixture f;
    const Entity obstacle = f.obstacle();
    ContactPhase phase = ContactPhase::Continue;
    SUBCASE("End") { phase = ContactPhase::End; }
    SUBCASE("stale effect")
    {
        f.world.ecs().destroy(f.effect);
        f.world.ecs().flushDestroyed();
        CHECK(f.world.ecs().create() != f.effect);
    }
    SUBCASE("dead effect flag")
    {
        HealthComponent health;
        health.dead = true;
        f.world.ecs().add(f.effect, health);
    }
    SUBCASE("dead effect with positive HP")
    {
        HealthComponent health;
        health.maxHp = "1"_fx;
        health.hp = "1"_fx;
        health.dead = true;
        f.world.ecs().add(f.effect, health);
    }
    SUBCASE("despawning effect") { f.world.ecs().add(f.effect, DespawningComponent{}); }
    SUBCASE("inactive effect") { f.world.ecs().add(f.effect, InactiveComponent{}); }
    SUBCASE("missing owner") { f.world.ecs().get<EffectInfoComponent>(f.effect).owner = {}; }
    SUBCASE("stale owner")
    {
        f.world.ecs().destroy(f.owner);
        f.world.ecs().flushDestroyed();
    }
    contact(f.world, f.effect, obstacle, phase);
    if (f.world.ecs().alive(f.effect))
        checkRejected(f, obstacle);
    else
    {
        runObstacle(f.world);
        CHECK(f.world.ecs().get<ObstacleStateComponent>(obstacle).hits == 3);
    }
}

TEST_CASE("obstacle lifecycle: living zero HP effect consumes durability once")
{
    int32_t interval = -1;
    SUBCASE("deduplicated target") {}
    SUBCASE("positive interval and single-hit quota") { interval = 100; }
    ObstacleFixture f;
    const Entity obstacle = f.obstacle();
    f.hit().hitCounts = 1;
    f.hit().hitInterval = interval;
    HealthComponent health;
    health.maxHp = "1"_fx;
    f.world.ecs().add(f.effect, health);
    contact(f.world, f.effect, obstacle);
    contact(f.world, f.effect, obstacle, ContactPhase::Continue);
    runObstacle(f.world);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(obstacle).hits == 2);
    CHECK_FALSE(f.world.ecs().get<ObstacleStateComponent>(obstacle).deathStarted);
    const auto& tracker = f.world.ecs().get<HitTrackerComponent>(f.effect);
    CHECK(tracker.hitCount == 1);
    CHECK(tracker.hitTargets == (interval == -1 ? std::vector<Entity>{obstacle} : std::vector<Entity>{}));
    CHECK(tracker.hitInterval == (interval == -1 ? Fixed{} : "100"_fx));
    CHECK(f.world.ecs().get<HealthComponent>(f.effect).hp == Fixed{});
    CHECK_FALSE(f.world.ecs().get<HealthComponent>(f.effect).dead);
    runObstacle(f.world);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(obstacle).hits == 2);
    CHECK(tracker.hitCount == 1);
    CHECK(f.world.ecs().get<HealthComponent>(f.effect).hp == Fixed{});
    CHECK_FALSE(f.world.ecs().get<HealthComponent>(f.effect).dead);
}

TEST_CASE("obstacle lifecycle: stale and unavailable obstacles do not register hits")
{
    ObstacleFixture f;
    const Entity obstacle = f.obstacle();
    int32_t hits = 3;
    SUBCASE("stale obstacle")
    {
        f.world.ecs().destroy(obstacle);
        f.world.ecs().flushDestroyed();
        CHECK(f.world.ecs().create() != obstacle);
    }
    SUBCASE("durability exhausted")
    {
        hits = 0;
        f.world.ecs().get<ObstacleStateComponent>(obstacle).hits = hits;
    }
    SUBCASE("death already started") { f.world.ecs().get<ObstacleStateComponent>(obstacle).deathStarted = true; }
    SUBCASE("despawning obstacle") { f.world.ecs().add(obstacle, DespawningComponent{}); }
    SUBCASE("inactive obstacle") { f.world.ecs().add(obstacle, InactiveComponent{}); }
    contact(f.world, f.effect, obstacle);
    if (f.world.ecs().alive(obstacle))
        checkRejected(f, obstacle, hits);
    else
    {
        runObstacle(f.world);
        CHECK(f.world.ecs().get<HitTrackerComponent>(f.effect).hitCount == 0);
    }
}

TEST_CASE("obstacle lifecycle: hitType minus one is tracked without reducing durability")
{
    ObstacleFixture f;
    int32_t hits = 3;
    SUBCASE("destructible") {}
    SUBCASE("indestructible") { hits = -1; }
    const Entity obstacle = f.obstacle(hits);
    f.hit().hitType = -1;
    contact(f.world, f.effect, obstacle);
    contact(f.world, f.effect, obstacle, ContactPhase::Continue);
    runObstacle(f.world);
    const auto& state = f.world.ecs().get<ObstacleStateComponent>(obstacle);
    CHECK(state.hits == hits);
    CHECK_FALSE(state.deathStarted);
    const auto& tracker = f.world.ecs().get<HitTrackerComponent>(f.effect);
    CHECK(tracker.hitCount == 1);
    REQUIRE(tracker.hitTargets.size() == 1);
    CHECK(tracker.hitTargets.front() == obstacle);
}

TEST_CASE("obstacle lifecycle: indestructible obstacles still consume effect hit limits")
{
    ObstacleFixture f;
    f.hit().hitCounts = 1;
    const Entity wall = f.obstacle(-1);
    const Entity other = f.obstacle();
    contact(f.world, f.effect, wall);
    contact(f.world, f.effect, other);
    runObstacle(f.world);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(wall).hits == -1);
    CHECK_FALSE(f.world.ecs().get<ObstacleStateComponent>(wall).deathStarted);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(other).hits == 3);
    CHECK(f.world.ecs().get<HitTrackerComponent>(f.effect).hitCount == 1);
}

TEST_CASE("obstacle lifecycle: target dedup and target count survive frame resets")
{
    ObstacleFixture f;
    f.hit().hitCounts = 2;
    const Entity first = f.obstacle();
    const Entity second = f.obstacle();
    const Entity third = f.obstacle();
    contact(f.world, f.effect, first);
    contact(f.world, first, f.effect, ContactPhase::Continue);
    runObstacle(f.world);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(first).hits == 2);
    CHECK(f.world.ecs().get<HitTrackerComponent>(f.effect).hitCount == 1);

    f.world.ecs().singleton<EventQueue<ContactEvent>>().clear();
    runPauseTick(f.world);
    contact(f.world, f.effect, first, ContactPhase::Continue);
    contact(f.world, f.effect, second);
    contact(f.world, f.effect, third);
    runObstacle(f.world);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(first).hits == 2);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(second).hits == 2);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(third).hits == 3);
    const auto& tracker = f.world.ecs().get<HitTrackerComponent>(f.effect);
    CHECK(tracker.hitCount == 1);
    CHECK(tracker.hitTargets == std::vector<Entity>{first, second});
}

TEST_CASE("obstacle lifecycle: interval hits share one frame limit and resume after cooldown")
{
    ObstacleFixture f;
    f.hit().hitCounts = 2;
    f.hit().hitInterval = 100;
    const Entity first = f.obstacle();
    const Entity second = f.obstacle();
    const Entity third = f.obstacle();
    contact(f.world, f.effect, first);
    contact(f.world, f.effect, second);
    contact(f.world, f.effect, third);
    runObstacle(f.world);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(first).hits == 2);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(second).hits == 2);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(third).hits == 3);
    const auto& tracker = f.world.ecs().get<HitTrackerComponent>(f.effect);
    CHECK(tracker.hitCount == 2);
    CHECK(tracker.hitTargets.empty());
    CHECK(tracker.hitInterval == "100"_fx);

    f.world.ecs().singleton<EventQueue<ContactEvent>>().clear();
    f.world.ecs().singleton<WorldClock>().dtMs = "50"_fx;
    runPauseTick(f.world);
    contact(f.world, f.effect, first, ContactPhase::Continue);
    runObstacle(f.world);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(first).hits == 2);
    CHECK(tracker.hitCount == 0);
    CHECK(tracker.hitInterval == "50"_fx);

    runPauseTick(f.world);
    contact(f.world, f.effect, third);
    runObstacle(f.world);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(first).hits == 1);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(third).hits == 2);
    CHECK(tracker.hitCount == 2);
    CHECK(tracker.hitInterval == "100"_fx);
}

TEST_CASE("obstacle lifecycle: repeated same-frame interval contacts stop at death")
{
    ObstacleFixture f;
    f.hit().hitInterval = 100;
    const Entity obstacle = f.obstacle(2);
    contact(f.world, f.effect, obstacle);
    contact(f.world, obstacle, f.effect, ContactPhase::Continue);
    contact(f.world, f.effect, obstacle, ContactPhase::Continue);
    runObstacle(f.world);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(obstacle).hits == 0);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(obstacle).deathStarted);
    CHECK(f.world.ecs().get<HitTrackerComponent>(f.effect).hitCount == 2);
    CHECK_FALSE(f.world.ecs().has<DespawningComponent>(obstacle));
}

TEST_CASE("obstacle lifecycle: sampled overlaps respect birth frames and existing contacts")
{
    ObstacleFixture f;
    f.hit().hitInterval = 100;
    ++f.world.ecs().singleton<WorldClock>().frame;
    const Entity obstacle = f.obstacle();
    f.world.ecs().get<IdentityComponent>(obstacle).born.frame = 0;
    HitboxesComponent boxes;
    boxes.attack = f.world.ecs().get<HitboxesComponent>(obstacle).damage;
    f.world.ecs().add(f.effect, boxes);
    int32_t accepted = 1;
    SUBCASE("geometry admits a missing neutral contact") {}
    SUBCASE("existing Began is not duplicated") { contact(f.world, f.effect, obstacle); }
    SUBCASE("existing Continue is not duplicated")
    {
        contact(f.world, obstacle, f.effect, ContactPhase::Continue);
    }
    SUBCASE("End is not recreated from geometry")
    {
        accepted = 0;
        contact(f.world, f.effect, obstacle, ContactPhase::End);
    }
    SUBCASE("effect born this frame")
    {
        accepted = 0;
        f.world.ecs().get<IdentityComponent>(f.effect).born.frame = f.world.frame();
    }
    SUBCASE("obstacle born this frame")
    {
        accepted = 0;
        f.world.ecs().get<IdentityComponent>(obstacle).born.frame = f.world.frame();
    }
    SUBCASE("enemy owner")
    {
        accepted = 0;
        f.world.ecs().get<IdentityComponent>(f.owner).camp = EntityCamp::Enemy;
    }
    SUBCASE("no positive height overlap")
    {
        accepted = 0;
        const auto& damage = f.world.ecs().get<HitboxesComponent>(obstacle).damage.front();
        f.world.ecs().get<HitboxesComponent>(f.effect).attack.front().pos.z = damage.pos.z + damage.size.z;
    }
    runObstacle(f.world);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(obstacle).hits == 3 - accepted);
    CHECK(f.world.ecs().get<HitTrackerComponent>(f.effect).hitCount == accepted);
}

TEST_CASE("obstacle lifecycle: role and obstacle hits use the same tracker budget")
{
    ObstacleFixture f;
    f.hit().hitType = -1;
    f.hit().hitCounts = 2;
    SUBCASE("interval window") { f.hit().hitInterval = 100; }
    SUBCASE("deduplicated targets") { f.hit().hitInterval = -1; }
    const Entity enemy = buff_test::spawnActor(f.world, static_cast<int32_t>(EntityRoleType::kMonster),
                                              static_cast<int32_t>(EntityCamp::Enemy),
                                              static_cast<int32_t>(EntityCamp::Our), 1);
    f.world.ecs().add(enemy, HitStateComponent{});
    const Entity first = f.obstacle();
    const Entity second = f.obstacle();
    contact(f.world, f.effect, enemy);
    contact(f.world, f.effect, first);
    contact(f.world, f.effect, second);
    runCombat(f.world);
    REQUIRE(f.world.ecs().get<HitTrackerComponent>(f.effect).hitCount == 1);
    runObstacle(f.world);
    const auto& tracker = f.world.ecs().get<HitTrackerComponent>(f.effect);
    CHECK(tracker.hitCount == 2);
    if (f.hit().hitInterval == -1)
        CHECK(tracker.hitTargets == std::vector<Entity>{enemy, first});
    else
        CHECK(tracker.hitInterval == "100"_fx);
}

TEST_CASE("obstacle lifecycle: death waits for real animation then emits effect and drops once")
{
    ObstacleFixture f;
    f.obstacleDef().deathEffectId = f.effectDef().id;
    const Entity obstacle = f.obstacle(1);
    const int32_t goodsId = fixtureRow<conf::GoodsConfig>().id;
    f.world.ecs().get<DropTableComponent>(obstacle).goods = {goodsId, goodsId};
    auto& motion = f.world.ecs().get<MotionStateComponent>(obstacle);
    motion.entryId = "stale-entry";
    motion.timeMs = "9999"_fx;
    motion.rate = "7"_fx;
    motion.completedLoops = 5;
    motion.completedThisFrame = true;
    contact(f.world, f.effect, obstacle);
    contact(f.world, f.effect, obstacle);
    runObstacle(f.world);
    CHECK(f.world.ecs().alive(obstacle));
    CHECK_FALSE(f.world.ecs().has<DespawningComponent>(obstacle));
    CHECK_FALSE(f.world.ecs().has<DisplacementComponent>(obstacle));
    CHECK(motion.motionFile == kObstacleMotion);
    CHECK(motion.motionName == "death");
    CHECK(motion.entryId.empty());
    CHECK_FALSE(motion.loop);
    CHECK(motion.playing);
    CHECK(motion.rate == "1"_fx);
    CHECK(motion.timeMs == Fixed{});
    CHECK(motion.completedLoops == 0);
    CHECK_FALSE(motion.completedThisFrame);
    CHECK(f.world.ecs().singleton<EventQueue<SpawnRequest>>().empty());
    CHECK(f.world.ecs().singleton<EventQueue<DespawnRequest>>().empty());

    advanceDeath(f.world, f.deathDurationMs - 1);
    CHECK(motion.timeMs == Fixed::fromInt(f.deathDurationMs - 1));
    CHECK_FALSE(f.world.ecs().has<DespawningComponent>(obstacle));
    CHECK(f.world.ecs().singleton<EventQueue<SpawnRequest>>().empty());
    advanceDeath(f.world, 1);
    CHECK(motion.completedLoops == 1);
    CHECK(f.world.ecs().has<DespawningComponent>(obstacle));
    CHECK(f.world.ecs().get<ObstacleStateComponent>(obstacle).timeMs == Fixed::fromInt(f.deathDurationMs));
    const auto& requests = f.world.ecs().singleton<EventQueue<DespawnRequest>>().items;
    REQUIRE(requests.size() == 1);
    CHECK(requests.front().entity == obstacle);
    CHECK(requests.front().reason == DespawnReason::DeathEnd);
    const auto& spawns = f.world.ecs().singleton<EventQueue<SpawnRequest>>().items;
    REQUIRE(spawns.size() == 3);
    CHECK(spawns[0].kind == SpawnKind::Effect);
    CHECK(spawns[0].configId == f.effectDef().id);
    CHECK(spawns[0].owner == obstacle);
    for (size_t i = 1; i < spawns.size(); ++i)
    {
        CHECK(spawns[i].kind == SpawnKind::Goods);
        CHECK(spawns[i].configId == goodsId);
        const auto& position = f.world.ecs().get<TransformComponent>(obstacle).position;
        CHECK(spawns[i].position.x == position.x);
        CHECK(spawns[i].position.y == position.y);
        CHECK(spawns[i].position.z == position.z);
    }
    contact(f.world, f.effect, obstacle);
    runObstacle(f.world);
    CHECK(spawns.size() == 3);
    CHECK(requests.size() == 1);
    runSpawnFlushCombat(f.world);
    CHECK(f.world.ecs().singleton<EventQueue<SpawnEvent>>().size() == 3);
    runDespawn(f.world);
    CHECK(f.world.ecs().singleton<EventQueue<DespawnEvent>>().size() == 1);
    runObstacle(f.world);
    CHECK(f.world.ecs().singleton<EventQueue<SpawnRequest>>().empty());
    f.world.ecs().flushDestroyed();
    CHECK_FALSE(f.world.ecs().alive(obstacle));
}

TEST_CASE("obstacle lifecycle: completed death animation waits only for an existing displacement")
{
    ObstacleFixture f;
    const Entity obstacle = f.obstacle(1);
    DisplacementComponent displacement;
    displacement.curveId = 42;
    f.world.ecs().add(obstacle, displacement);
    contact(f.world, f.effect, obstacle);
    runObstacle(f.world);
    CHECK_FALSE(f.world.ecs().get<ObstacleStateComponent>(obstacle).displacementEnd);
    advanceDeath(f.world, f.deathDurationMs);
    REQUIRE(f.world.ecs().get<MotionStateComponent>(obstacle).completedLoops == 1);
    CHECK_FALSE(f.world.ecs().has<DespawningComponent>(obstacle));
    f.world.ecs().get<MotionStateComponent>(obstacle).completedThisFrame = false;
    SUBCASE("brake") { f.world.ecs().get<DisplacementComponent>(obstacle).brake = true; }
    SUBCASE("lie") { f.world.ecs().get<DisplacementComponent>(obstacle).lie = true; }
    runObstacle(f.world);
    CHECK(f.world.ecs().get<ObstacleStateComponent>(obstacle).displacementEnd);
    CHECK(f.world.ecs().has<DespawningComponent>(obstacle));
}

TEST_CASE("obstacle lifecycle: snapshot and clone continue death and drops identically")
{
    ObstacleFixture f;
    f.obstacleDef().deathEffectId = f.effectDef().id;
    const Entity obstacle = f.obstacle(1);
    f.world.ecs().get<DropTableComponent>(obstacle).goods = {fixtureRow<conf::GoodsConfig>().id};
    contact(f.world, f.effect, obstacle);
    runObstacle(f.world);
    advanceDeath(f.world, f.deathDurationMs - 1);
    REQUIRE_FALSE(f.world.ecs().has<DespawningComponent>(obstacle));
    ByteBuffer snapshot;
    f.world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    World cloned = f.world.clone();
    CHECK(restored.hash() == f.world.hash());
    CHECK(cloned.hash() == f.world.hash());

    for (int32_t frame = 0; frame < 5; ++frame)
    {
        FrameInput input;
        input.frame = f.world.frame() + 1;
        f.world.tick(input);
        restored.tick(input);
        cloned.tick(input);
        CHECK(restored.hash() == f.world.hash());
        CHECK(cloned.hash() == f.world.hash());
        CHECK_FALSE(f.world.ecs().alive(obstacle));
        int32_t goodsCount = 0;
        f.world.ecs().each<GoodsStateComponent>([&](Entity, const GoodsStateComponent&) { ++goodsCount; });
        CHECK(goodsCount == 1);
        if (frame == 0)
        {
            int32_t deathEffectCount = 0;
            f.world.ecs().each<EffectInfoComponent>([&](Entity, const EffectInfoComponent& info) {
                if (info.owner == obstacle)
                    ++deathEffectCount;
            });
            CHECK(deathEffectCount == 1);
        }
    }
}
