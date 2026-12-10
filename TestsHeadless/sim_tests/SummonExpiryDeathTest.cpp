#include "BuffTestSupport.h"
#include "mugen/avatar/AvatarPaths.h"
#include "mugen/avatar/MotionPlayer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/room/RoomWarning.h"

#include <algorithm>
#include <string>
#include <utility>
#include <variant>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 工厂与整帧调度共用真实配置和动作资源，不启用 AI 或房间导演。
World makeWorld()
{
    buff_test::loadAssets();
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    World world;
    WorldSetup setup;
    setup.seed = 31;
    setup.aiEnabled = false;
    REQUIRE(world.init(setup));
    return world;
}

// 选择没有出生 Buff、允许普通击倒并带真实受击/死亡动作的召唤角色。
int32_t summonRoleId()
{
    const auto& config = conf::Config::instance();
    for (const auto& row : config.table<RoleDef>())
    {
        if (row.roleType != static_cast<int32_t>(EntityRoleType::kSummon) || row.hitDisplacementId != -1 ||
            std::any_of(row.buffIds.begin(), row.buffIds.end(), [](int32_t id) { return id > 0; }))
            continue;
        const auto* spine = config.find<conf::ResSpineConfig>(row.resSpineId);
        if (!spine)
            continue;
        MotionPlayer player;
        if (player.bind(AvatarPaths::motionFileFromSpine(spine->fileName)) &&
            player.play(role::motionName(RoleStateId::Hit), {}, false) &&
            player.play(role::motionName(RoleStateId::Death), {}, false))
            return row.id;
    }
    REQUIRE_MESSAGE(false, "A summon role with hit and death motions is required");
    return 0;
}

// 生命周期组件必须由真实工厂按正寿命与归属条件装配。
Entity spawnRole(World& world, int32_t roleId, Entity owner = {}, int32_t lifetimeMs = 0,
                 EntityCamp camp = EntityCamp::Our)
{
    SpawnRequest request;
    request.kind = SpawnKind::Role;
    request.configId = roleId;
    request.owner = owner;
    request.lifetimeMs = lifetimeMs;
    request.level = 1;
    request.camp = static_cast<int32_t>(camp);
    request.position.x = owner.value == 0 ? "-1000"_fx : "1000"_fx;
    const Entity entity = life::rules::materialize(world, request, SpawnStage::Lifecycle);
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(world.ecs().get<HealthComponent>(entity).hp > Fixed{});
    return entity;
}

// 非玩家槽位的职业角色作为主人，避免房间失败或物品自动拾取影响测试。
Entity spawnOwner(World& world, EntityCamp camp = EntityCamp::Our)
{
    const auto roleId = character_class::defaultRoleId(CharacterClass::kSwordman);
    REQUIRE(roleId.has_value());
    return spawnRole(world, *roleId, {}, 0, camp);
}

// 原始正寿命足够走完击倒链；各测试只在待测边界缩短现有计时器。
Entity spawnSummon(World& world, Entity owner, int32_t lifetimeMs = 1000000)
{
    return spawnRole(world, summonRoleId(), owner, lifetimeMs);
}

// 只修改已由工厂创建的计时器，不伪造到期标记或 FSM 状态。
void armExpiry(World& world, Entity entity, Fixed remaining = kLogicDtMs)
{
    auto& summon = world.ecs().get<SummonComponent>(entity);
    REQUIRE(summon.remainingMs > Fixed{});
    summon.remainingMs = remaining;
}

// 空输入仍走完整 kSchedule。
void tick(World& world)
{
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

// 摘要是整帧结束后保留的死亡事实旁证，不代替组件断言。
std::string roleKey(const World& world, Entity entity)
{
    const auto& identity = world.ecs().get<IdentityComponent>(entity);
    return "role:" + std::to_string(identity.configId) + '#' + std::to_string(identity.ordinal);
}

// 帧末事实队列已清空，只统计本帧保留的诊断行。
int traceCount(const World& world, const std::string& prefix)
{
    return static_cast<int>(std::count_if(world.traceLines().begin(), world.traceLines().end(),
                                          [&](const std::string& line) { return line.starts_with(prefix); }));
}

// 直接置零必须保持已有资源保护值，但不能经过它们或发出 HP/伤害事实。
void requireExpired(const World& world, Entity entity)
{
    REQUIRE(world.ecs().alive(entity));
    const auto& health = world.ecs().get<HealthComponent>(entity);
    const auto& state = world.ecs().get<RoleStateComponent>(entity);
    CHECK(world.ecs().get<SummonComponent>(entity).remainingMs == "-1"_fx);
    CHECK(health::rules::isExpiredTimedSummon(world, entity));
    CHECK(health.hp == Fixed{});
    CHECK(health.dead);
    CHECK(state.state == RoleStateId::Death);
    CHECK(state.deathRequested);
    CHECK(world.ecs().get<HitStateComponent>(entity).pendingHitDefId == 0);
    CHECK(traceCount(world, "hp " + roleKey(world, entity) + ' ') == 0);
    CHECK(traceCount(world, "dmg ") == 0);
}

// 执行真实 Buff 准入，退出作用域后恢复配置表。
int32_t admitBuff(World& world, Entity entity, buff_test::BuffDefGuard& guard, BuffDef def)
{
    REQUIRE(conf::Config::instance().find<BuffDef>(def.id) == nullptr);
    const int32_t id = guard.add(std::move(def));
    BuffContext context;
    context.applicator = entity;
    context.target = entity;
    buff::rules::admit(world, entity, id, context);
    REQUIRE(buff_test::findBuff(world, entity, id) != nullptr);
    return id;
}

// 探针允许死后触发，避免 dead 门控掩盖误调用；每个钩子留下 EP 增量，免死钩子另带治疗。
int32_t addHook(World& world, Entity entity, buff_test::BuffDefGuard& guard, TriggerPoint point, Fixed heal = {})
{
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    def.admission.addType = 1;
    def.lifecycle.executeType = 3;
    def.activation.beginOn = point;
    def.onBegin.push_back(buff_test::resourceOp(ResourceId::Ep, buff_test::constVal("1"_fx)));
    if (heal > Fixed{})
        def.onBegin.push_back(buff_test::resourceOp(ResourceId::Hp, buff_test::constVal(heal)));
    return admitBuff(world, entity, guard, std::move(def));
}

// 霸体是缓解机制的真实常驻 Buff，空中位置与重力固定以明确覆盖生命周期门控。
void holdAirborneSuperArmor(World& world, Entity entity, buff_test::BuffDefGuard& guard)
{
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    def.persistent.push_back(buff_test::flagOp(BuffFlag::SuperArmor));
    admitBuff(world, entity, guard, std::move(def));
    REQUIRE(buff_test::hasFlag(world, entity, ExtraState::SuperArmor));
    world.ecs().get<TransformComponent>(entity).position.y = "1000"_fx;
    world.ecs().get<DisplacementComponent>(entity).gravity = {};
}

// 使用实际可落地的击倒配置，HitUp/HitFloor 必须由 FSM 自然进入。
const HitDef& knockdownHit()
{
    const auto& config = conf::Config::instance();
    for (const auto& row : config.table<HitDef>())
    {
        if (row.hitType != 1 || row.displacementId <= 0)
            continue;
        const auto* displacement = config.find<conf::DisplacementConfig>(row.displacementId);
        if (displacement && (displacement->gravity != Fixed{} ||
                             (displacement->velocity.size() > 1 && displacement->velocity[1] != Fixed{})))
            return row;
    }
    REQUIRE_MESSAGE(false, "A landable knockdown hit is required");
    return config.table<HitDef>().front();
}

// 命中请求是 FSM 的输入；状态与动作只能由后续真实 tick 改变。
void queueKnockdown(World& world, Entity entity)
{
    const auto& data = knockdownHit();
    auto& hit = world.ecs().get<HitStateComponent>(entity);
    hit.pendingHitDefId = data.id;
    hit.pendingHitType = data.hitType;
    hit.pendingDisplacementId = data.displacementId;
    hit.pendingTowardX = 1;
    hit.stiffTime = Fixed::fromInt(data.stiffTime);
}

// 有界等待真实受击链，不注入期望状态或动画完成标记。
void driveHitState(World& world, Entity entity, RoleStateId expected)
{
    queueKnockdown(world, entity);
    tick(world);
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Hit);
    for (int frame = 0; frame < 480 && world.ecs().get<RoleStateComponent>(entity).state != expected; ++frame)
        tick(world);
    CAPTURE(static_cast<int>(expected));
    CAPTURE(static_cast<int>(world.ecs().get<RoleStateComponent>(entity).state));
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == expected);
    REQUIRE_FALSE(world.ecs().get<HealthComponent>(entity).dead);
}

// 实际配置的无附加减益普通攻击，用于受击族内的普通战斗死亡对照。
int32_t combatEffectId()
{
    const auto& config = conf::Config::instance();
    for (const auto& effect : config.table<EffectDef>())
    {
        const auto* hit = config.find<HitDef>(effect.hitId);
        if (hit && hit->hitType == 0 && hit->hitCondition == 0 && hit->hurtRate >= "1"_fx &&
            (hit->hitCounts == -1 || hit->hitCounts > 0) &&
            effect.hitTarget == static_cast<int32_t>(EffectHitTarget::Enemy) &&
            std::none_of(effect.debuffId.begin(), effect.debuffId.end(), [](int32_t id) { return id > 0; }))
            return effect.id;
    }
    REQUIRE_MESSAGE(false, "An ordinary damaging effect that permits airborne hits is required");
    return 0;
}

// 只提供真实 CombatSystem 接触所需载体，不添加碰撞框或时间轴制造额外命中。
Entity queueCombatHit(World& world, Entity attacker, Entity target)
{
    const int32_t configId = combatEffectId();
    const Entity effect = world.ecs().create();
    IdentityComponent identity;
    identity.kind = SpawnKind::Effect;
    identity.configId = configId;
    identity.owner = attacker;
    identity.ordinal = world.ecs().singleton<SpawnRegistry>().next(configId);
    world.ecs().add(effect, identity);
    EffectInfoComponent info;
    info.configId = configId;
    info.owner = attacker;
    world.ecs().add(effect, info);
    world.ecs().add(effect, TransformComponent{});
    world.ecs().add(effect, HitTrackerComponent{});
    world.ecs().add(effect, PauseComponent{});
    world.ecs().singleton<EventQueue<ContactEvent>>().push({effect, target, ContactPhase::Began, {}});
    return effect;
}

// 独立的快照恢复分支，不能以 clone 代替反序列化验证。
World restore(const World& world)
{
    ByteBuffer bytes;
    world.serialize(bytes);
    bytes.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(bytes));
    REQUIRE(restored.hash() == world.hash());
    return restored;
}

// 同步输入之后逐帧核对世界、随机流与帧号。
void requireMatched(const World& expected, const World& actual)
{
    CHECK(actual.frame() == expected.frame());
    CHECK(actual.hash() == expected.hash());
    CHECK(hashCanonical(actual.ecs().singleton<RngState>()) == hashCanonical(expected.ecs().singleton<RngState>()));
}
}  // namespace

TEST_CASE("summon expiry: factory distinguishes timed summons from permanent owner links")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity timed = spawnSummon(world, owner);
    const Entity permanent = spawnSummon(world, owner, 0);
    const Entity indefinite = spawnSummon(world, owner, -1);
    const Entity unowned = spawnSummon(world, {}, 100);
    REQUIRE(world.ecs().has<SummonComponent>(timed));
    for (const Entity entity : {permanent, indefinite, unowned})
    {
        CHECK_FALSE(world.ecs().has<SummonComponent>(entity));
        CHECK_FALSE(health::rules::isExpiredTimedSummon(world, entity));
    }
    CHECK(world.ecs().get<IdentityComponent>(permanent).owner == owner);
    const uint64_t before = world.hash();
    CHECK_FALSE(health::rules::isExpiredTimedSummon(world, timed));
    CHECK_FALSE(health::rules::isExpiredTimedSummon(world, owner));
    CHECK(world.hash() == before);
    armExpiry(world, timed);
    tick(world);
    requireExpired(world, timed);
    for (const Entity entity : {permanent, indefinite, unowned})
    {
        CHECK_FALSE(world.ecs().get<HealthComponent>(entity).dead);
        CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
    }
}

TEST_CASE("summon expiry: direct entry stops the timer and queues exactly one uncredited death")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnSummon(world, owner);
    armExpiry(world, summoned, {});
    CHECK_FALSE(health::rules::isExpiredTimedSummon(world, summoned));
    health::rules::expireSummon(world, summoned);
    health::rules::expireSummon(world, summoned);
    const auto& requests = world.ecs().singleton<EventQueue<DeathRequest>>().items;
    REQUIRE(requests.size() == 1);
    CHECK(requests.front().entity == summoned);
    CHECK(requests.front().killer.value == 0);
    CHECK(requests.front().effect.value == 0);
    CHECK(world.ecs().get<HealthComponent>(summoned).hp == Fixed{});
    CHECK(world.ecs().get<HealthComponent>(summoned).dead);
    CHECK(world.ecs().get<SummonComponent>(summoned).remainingMs == "-1"_fx);
    CHECK(world.ecs().get<RoleStateComponent>(summoned).state == RoleStateId::Idle);
    CHECK(world.ecs().singleton<EventQueue<HpEvent>>().empty());
    const uint64_t before = world.hash();
    CHECK(health::rules::isExpiredTimedSummon(world, summoned));
    CHECK(world.hash() == before);
    const std::string key = roleKey(world, summoned);
    tick(world);
    requireExpired(world, summoned);
    CHECK(world.ecs().get<RoleStateComponent>(summoned).deathKiller.value == 0);
    CHECK(traceCount(world, "death " + key) == 1);
    health::rules::expireSummon(world, summoned);
    CHECK(world.ecs().singleton<EventQueue<DeathRequest>>().empty());
    tick(world);
    CHECK(traceCount(world, "death " + key) == 0);
}

TEST_CASE("summon expiry: lifetime boundary bypasses shields and damage hooks while Cost stays mitigated")
{
    for (const Fixed remaining : {kLogicDtMs - Fixed::fromRaw(1), kLogicDtMs, kLogicDtMs + Fixed::fromRaw(1)})
    {
        CAPTURE(remaining.raw);
        World world = makeWorld();
        const Entity owner = spawnOwner(world);
        const Entity summoned = spawnSummon(world, owner);
        buff_test::BuffDefGuard buffs;
        const Fixed hp = world.ecs().get<HealthComponent>(summoned).hp;
        auto shield = buff_test::makeBuff(buff_test::nextBuffId());
        BuffOp op;
        op.kind = BuffOpKind::Shield;
        op.value = buff_test::constVal(hp * "2"_fx);
        shield.persistent.push_back(op);
        admitBuff(world, summoned, buffs, std::move(shield));
        for (const auto point : {TriggerPoint::ShieldClean, TriggerPoint::HpChange, TriggerPoint::BeforeDeath,
                                 TriggerPoint::BeforeToBeHit, TriggerPoint::AfterToBeHit,
                                 TriggerPoint::BeforeHit, TriggerPoint::AfterHit})
            addHook(world, summoned, buffs, point);
        addHook(world, owner, buffs, TriggerPoint::BeforeHit);
        addHook(world, owner, buffs, TriggerPoint::AfterHit);
        World control = world.clone();
        health::rules::applyDelta(control, summoned, -hp, HpCause::Cost, owner);
        CHECK(control.ecs().get<HealthComponent>(summoned).hp == hp);
        CHECK(control.ecs().get<HealthComponent>(summoned).shield == hp);
        CHECK_FALSE(control.ecs().get<HealthComponent>(summoned).dead);
        REQUIRE(control.ecs().singleton<EventQueue<HpEvent>>().items.size() == 1);
        CHECK(control.ecs().singleton<EventQueue<HpEvent>>().items.front().cause == HpCause::Shield);
        world.ecs().get<HealthComponent>(summoned).beHitEnabled = false;
        armExpiry(world, summoned, remaining);
        tick(world);
        if (remaining > kLogicDtMs)
        {
            CHECK_FALSE(world.ecs().get<HealthComponent>(summoned).dead);
            CHECK(world.ecs().get<SummonComponent>(summoned).remainingMs == Fixed::fromRaw(1));
            tick(world);
        }
        requireExpired(world, summoned);
        CHECK(world.ecs().get<HealthComponent>(summoned).shield == hp * "2"_fx);
        CHECK(world.ecs().get<HealthComponent>(summoned).ep == Fixed{});
        CHECK(world.ecs().get<HealthComponent>(owner).ep == Fixed{});
    }
}

TEST_CASE("summon expiry: HP lock cannot rescue a timed summon and still clamps ordinary Cost")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnSummon(world, owner);
    buff_test::BuffDefGuard buffs;
    const Fixed hp = world.ecs().get<HealthComponent>(summoned).hp;
    auto lock = buff_test::makeBuff(buff_test::nextBuffId());
    BuffOp op;
    op.kind = BuffOpKind::HpLock;
    op.value = buff_test::constVal(hp / "2"_fx);
    lock.persistent.push_back(op);
    admitBuff(world, summoned, buffs, std::move(lock));
    addHook(world, summoned, buffs, TriggerPoint::HpChange);
    World control = world.clone();
    health::rules::applyDelta(control, summoned, -hp * "3"_fx, HpCause::Cost, owner);
    CHECK(control.ecs().get<HealthComponent>(summoned).hp == hp / "2"_fx);
    CHECK(control.ecs().get<HealthComponent>(summoned).ep == "1"_fx);
    CHECK_FALSE(control.ecs().get<HealthComponent>(summoned).dead);
    armExpiry(world, summoned);
    tick(world);
    requireExpired(world, summoned);
    CHECK(world.ecs().get<StatsComponent>(summoned).finalStat(BuffStat::HpLock) == hp / "2"_fx);
    CHECK(world.ecs().get<HealthComponent>(summoned).ep == Fixed{});
}

TEST_CASE("summon expiry: BeforeDeath healing and HP change hooks are bypassed")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnSummon(world, owner);
    buff_test::BuffDefGuard buffs;
    const Fixed hp = world.ecs().get<HealthComponent>(summoned).hp;
    const int32_t rescue = addHook(world, summoned, buffs, TriggerPoint::BeforeDeath, hp);
    addHook(world, summoned, buffs, TriggerPoint::HpChange);
    World control = world.clone();
    health::rules::applyDelta(control, summoned, -hp, HpCause::Cost, owner);
    CHECK(control.ecs().get<HealthComponent>(summoned).hp == hp);
    CHECK(control.ecs().get<HealthComponent>(summoned).ep > Fixed{});
    CHECK_FALSE(control.ecs().get<HealthComponent>(summoned).dead);
    CHECK(control.ecs().singleton<EventQueue<DeathRequest>>().empty());
    armExpiry(world, summoned);
    tick(world);
    requireExpired(world, summoned);
    REQUIRE(buff_test::findBuff(world, summoned, rescue) != nullptr);
    CHECK_FALSE(buff_test::findBuff(world, summoned, rescue)->active);
    CHECK(world.ecs().get<HealthComponent>(summoned).ep == Fixed{});
}

TEST_CASE("summon expiry: pending hit HitUp and HitFloor yield immediately to Death")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnSummon(world, owner);
    RoleStateId previous = RoleStateId::Idle;
    SUBCASE("pending initial hit") { queueKnockdown(world, summoned); }
    SUBCASE("HitUp with a pending followup")
    {
        driveHitState(world, summoned, RoleStateId::HitUp);
        previous = RoleStateId::HitUp;
        queueKnockdown(world, summoned);
    }
    SUBCASE("HitFloor with a pending followup")
    {
        driveHitState(world, summoned, RoleStateId::HitFloor);
        previous = RoleStateId::HitFloor;
        queueKnockdown(world, summoned);
    }
    const Fixed rate = world.ecs().get<MotionStateComponent>(summoned).rate;
    const std::string key = roleKey(world, summoned);
    armExpiry(world, summoned);
    tick(world);
    requireExpired(world, summoned);
    CHECK(world.ecs().get<RoleStateComponent>(summoned).prev == previous);
    CHECK(world.ecs().get<HitStateComponent>(summoned).displacementId == -1);
    CHECK_FALSE(world.ecs().get<HitStateComponent>(summoned).enterPending);
    CHECK(world.ecs().get<MotionStateComponent>(summoned).motionName == role::motionName(RoleStateId::Death));
    CHECK(world.ecs().get<MotionStateComponent>(summoned).rate == rate);
    CHECK(traceCount(world, "disp+ " + key + ' ') == 0);
}

TEST_CASE("summon expiry: hitstop replaces a deferred hit enter and freezes Death animation until resume")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnSummon(world, owner);
    queueKnockdown(world, summoned);
    world.ecs().get<PauseComponent>(summoned).freezeMs = kLogicDtMs * "4"_fx;
    tick(world);
    REQUIRE(world.ecs().get<RoleStateComponent>(summoned).state == RoleStateId::Hit);
    REQUIRE(world.ecs().get<HitStateComponent>(summoned).enterPending);
    const uint64_t motion = hashCanonical(world.ecs().get<MotionStateComponent>(summoned));
    const Fixed elapsed = world.ecs().get<DisplacementComponent>(summoned).elapsedMs;
    armExpiry(world, summoned);
    for (int frame = 0; frame < 2; ++frame)
    {
        tick(world);
        requireExpired(world, summoned);
        CHECK(world.ecs().get<PauseComponent>(summoned).paused);
        CHECK(world.ecs().get<HitStateComponent>(summoned).enterPending);
        CHECK(world.ecs().get<RoleStateComponent>(summoned).stateMs == Fixed{});
        CHECK(hashCanonical(world.ecs().get<MotionStateComponent>(summoned)) == motion);
        CHECK(world.ecs().get<DisplacementComponent>(summoned).elapsedMs == elapsed);
    }
    tick(world);
    CHECK_FALSE(world.ecs().get<PauseComponent>(summoned).paused);
    CHECK_FALSE(world.ecs().get<HitStateComponent>(summoned).enterPending);
    CHECK(world.ecs().get<HitStateComponent>(summoned).displacementId == -1);
    CHECK(world.ecs().get<MotionStateComponent>(summoned).motionName == role::motionName(RoleStateId::Death));
    CHECK(world.ecs().get<RoleStateComponent>(summoned).stateMs == Fixed{});
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(summoned).stateMs == kLogicDtMs);
}

TEST_CASE("summon expiry: airborne superarmor accepts expiry requests and the already-dead scan")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnSummon(world, owner);
    buff_test::BuffDefGuard buffs;
    holdAirborneSuperArmor(world, summoned, buffs);
    SUBCASE("new expiry request") {}
    SUBCASE("ordinary death was deferred before lifetime expiry")
    {
        const Fixed hp = world.ecs().get<HealthComponent>(summoned).hp;
        health::rules::applyDelta(world, summoned, -hp, HpCause::Cost, owner);
        tick(world);
        REQUIRE(world.ecs().get<HealthComponent>(summoned).dead);
        REQUIRE_FALSE(world.ecs().get<RoleStateComponent>(summoned).deathRequested);
        REQUIRE(world.ecs().get<RoleStateComponent>(summoned).state == RoleStateId::Idle);
        REQUIRE(world.ecs().singleton<EventQueue<DeathRequest>>().empty());
    }
    armExpiry(world, summoned);
    tick(world);
    requireExpired(world, summoned);
    CHECK(world.ecs().get<TransformComponent>(summoned).position.y > Fixed{});
    CHECK(buff_test::hasFlag(world, summoned, ExtraState::SuperArmor));
    CHECK(world.ecs().get<RoleStateComponent>(summoned).deathAnnounced);
    CHECK(world.ecs().get<HitStateComponent>(summoned).displacementId == -1);
}

TEST_CASE("summon expiry: ordinary airborne superarmor deaths retain their deferral")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    int32_t lifetime = 1000000;
    SUBCASE("unexpired timed summon") {}
    SUBCASE("permanent owner link") { lifetime = 0; }
    const Entity summoned = spawnSummon(world, owner, lifetime);
    buff_test::BuffDefGuard buffs;
    holdAirborneSuperArmor(world, summoned, buffs);
    health::rules::applyDelta(world, summoned, -world.ecs().get<HealthComponent>(summoned).hp, HpCause::Cost, owner);
    for (int frame = 0; frame < 3; ++frame)
    {
        tick(world);
        CHECK_FALSE(health::rules::isExpiredTimedSummon(world, summoned));
        CHECK(world.ecs().get<HealthComponent>(summoned).dead);
        CHECK_FALSE(world.ecs().get<RoleStateComponent>(summoned).deathRequested);
        CHECK(world.ecs().get<RoleStateComponent>(summoned).state == RoleStateId::Idle);
    }
    world.ecs().get<TransformComponent>(summoned).position.y = {};
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(summoned).deathRequested);
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(summoned).state == RoleStateId::Death);
}

TEST_CASE("summon expiry: Boss warning still gates the timer and autonomous FSM")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnSummon(world, owner);
    armExpiry(world, summoned);
    bool expiredBeforeWarning = false;
    SUBCASE("timer remains armed") {}
    SUBCASE("already expired request waits for autonomous FSM")
    {
        armExpiry(world, summoned, {});
        health::rules::expireSummon(world, summoned);
        expiredBeforeWarning = true;
    }
    auto& warning = world.ecs().singleton<sim::RoomState>().warning;
    warning.phase = BossWarningPhase::BossBlocking;
    warning.startFrame = world.frame();
    warning.durationFrames = 2;
    const uint64_t motion = hashCanonical(world.ecs().get<MotionStateComponent>(summoned));
    for (int frame = 0; frame < 2; ++frame)
    {
        tick(world);
        REQUIRE(room::rules::roleUpdatesBlocked(world, summoned));
        CHECK(world.ecs().get<RoleStateComponent>(summoned).state == RoleStateId::Idle);
        CHECK(hashCanonical(world.ecs().get<MotionStateComponent>(summoned)) == motion);
        CHECK(world.ecs().get<SummonComponent>(summoned).remainingMs ==
              (expiredBeforeWarning ? "-1"_fx : kLogicDtMs));
        CHECK(world.ecs().get<HealthComponent>(summoned).dead == expiredBeforeWarning);
    }
    tick(world);
    requireExpired(world, summoned);
    CHECK(world.ecs().get<HitStateComponent>(summoned).displacementId == -1);
}

TEST_CASE("summon expiry: ordinary combat death of an unexpired timed summon keeps hit-family recovery")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnSummon(world, owner);
    const Entity attacker = spawnOwner(world, EntityCamp::Enemy);
    driveHitState(world, summoned, RoleStateId::HitUp);
    const auto& attackerIdentity = world.ecs().get<IdentityComponent>(attacker);
    const auto targetIdentity = world.ecs().get<IdentityComponent>(summoned);
    const auto* targetRole = conf::Config::instance().find<RoleDef>(targetIdentity.configId);
    REQUIRE(attackerIdentity.camp == EntityCamp::Enemy);
    REQUIRE(targetIdentity.camp == EntityCamp::Our);
    REQUIRE(hasAll(attackerIdentity.hostileMask, targetIdentity.camp));
    REQUIRE(targetRole != nullptr);
    REQUIRE_FALSE(targetRole->hitRestrain.empty());
    CHECK((targetRole->hitRestrain.size() < 2 || targetRole->hitRestrain[1] == -1 ||
           targetRole->hitRestrain[1] > 0));
    REQUIRE(world.ecs().get<SummonComponent>(summoned).remainingMs > Fixed{});
    CHECK_FALSE(health::rules::isExpiredTimedSummon(world, summoned));
    world.ecs().get<HealthComponent>(summoned).hp = "1"_fx;
    world.ecs().get<PauseComponent>(summoned).freezeMs = "1000"_fx;
    world.ecs().get<StatsComponent>(attacker).base[static_cast<size_t>(StatId::Atk)] = "100000"_fx;
    world.ecs().get<StatsComponent>(attacker).base[static_cast<size_t>(StatId::Matk)] = "100000"_fx;
    DrawPolicy policy;
    world.setDrawPolicy(&policy);
    const Entity effect = queueCombatHit(world, attacker, summoned);
    const auto& effectIdentity = world.ecs().get<IdentityComponent>(effect);
    const auto& effectDef = conf::Config::instance().get<EffectDef>(effectIdentity.configId);
    const auto* hitDef = conf::Config::instance().find<HitDef>(effectDef.hitId);
    CAPTURE(targetIdentity.configId);
    CAPTURE(effectDef.id);
    CAPTURE(effectDef.hitId);
    REQUIRE(effectDef.hitTarget == static_cast<int32_t>(EffectHitTarget::Enemy));
    REQUIRE(hitDef != nullptr);
    CHECK(hitDef->hitType == 0);
    CHECK(hitDef->hitCondition == 0);
    CHECK(hitDef->hitMust == 0);
    CHECK((hitDef->hitCounts == -1 || hitDef->hitCounts > 0));
    CHECK(hitDef->hurtRate >= "1"_fx);
    const std::string effectKey = "fx:" + std::to_string(effectDef.id) + '#' + std::to_string(effectIdentity.ordinal);
    REQUIRE_FALSE(world.ecs().get<RoleStateComponent>(summoned).deathRequested);
    REQUIRE(world.ecs().get<RoleStateComponent>(summoned).deathKiller.value == 0);
    tick(world);
    CHECK(world.ecs().get<HitTrackerComponent>(effect).hitCount == 1);
    CHECK(traceCount(world, "hit " + effectKey + ' ' + roleKey(world, summoned) + ' ') == 1);
    CHECK(traceCount(world, "dmg " + roleKey(world, attacker) + ' ' + roleKey(world, summoned) + ' ') == 1);
    REQUIRE(world.ecs().get<HealthComponent>(summoned).dead);
    CHECK(world.ecs().get<HealthComponent>(summoned).hp == Fixed{});
    CHECK(world.ecs().get<SummonComponent>(summoned).remainingMs > Fixed{});
    CHECK_FALSE(health::rules::isExpiredTimedSummon(world, summoned));
    REQUIRE(world.ecs().get<RoleStateComponent>(summoned).state == RoleStateId::HitUp);
    CHECK(world.ecs().get<RoleStateComponent>(summoned).deathRequested);
    CHECK(world.ecs().get<RoleStateComponent>(summoned).deathKiller == attacker);
    CHECK_FALSE(world.ecs().get<RoleStateComponent>(summoned).deathAnnounced);
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(summoned).state != RoleStateId::Death);
    bool sawDown = false;
    bool sawFloor = false;
    for (int frame = 0; frame < 480; ++frame)
    {
        const auto state = world.ecs().get<RoleStateComponent>(summoned).state;
        CHECK(world.ecs().get<SummonComponent>(summoned).remainingMs > Fixed{});
        sawDown = sawDown || state == RoleStateId::HitDown;
        sawFloor = sawFloor || state == RoleStateId::HitFloor;
        if (state == RoleStateId::Death)
            break;
        tick(world);
    }
    CHECK(sawDown);
    CHECK(sawFloor);
    CHECK(world.ecs().get<RoleStateComponent>(summoned).state == RoleStateId::Death);
    CHECK(world.ecs().get<RoleStateComponent>(summoned).deathKiller == attacker);
    CHECK_FALSE(health::rules::isExpiredTimedSummon(world, summoned));
}

TEST_CASE("summon expiry: clone and snapshot preserve one bound bye pulse drop and death cleanup")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnRole(world, 310348, owner, 1000000);
    buff_test::BuffDefGuard buffs;
    buff_test::AbilityDefGuard abilities;
    AbilityDef ability;
    ability.id = buff_test::nextAbilityId();
    ability.status = LowerStatus::Lowered;
    ability.probability = "100"_fx;
    const int32_t abilityId = abilities.add(std::move(ability));
    auto pulse = buff_test::makeBuff(buff_test::nextBuffId());
    pulse.admission.subType = -1;
    pulse.admission.target = 1;
    pulse.onEnter.push_back(buff_test::resourceOp(ResourceId::Ep, buff_test::constVal("1"_fx)));
    const int32_t pulseId = buffs.add(std::move(pulse));
    auto listener = buff_test::makeBuff(buff_test::nextBuffId());
    BuffOp onDeath;
    onDeath.kind = BuffOpKind::OnSummonDeath;
    onDeath.i0 = abilityId;
    onDeath.ids = {pulseId};
    listener.persistent.push_back(onDeath);
    const int32_t listenerId = admitBuff(world, owner, buffs, std::move(listener));
    REQUIRE(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial ==
            buff_test::findBuff(world, owner, listenerId)->serial);
    auto link = buff_test::makeBuff(buff_test::nextBuffId());
    link.persistent.push_back(buff_test::statOp(BuffStat::AvoidHurt, buff_test::constVal("0.2"_fx)));
    BuffOp lock;
    lock.kind = BuffOpKind::HpLock;
    lock.value = buff_test::constVal("10"_fx);
    link.persistent.push_back(lock);
    BuffOp abilityOp;
    abilityOp.kind = BuffOpKind::Ability;
    abilityOp.i0 = abilityId;
    link.persistent.push_back(abilityOp);
    BuffOp summonLink;
    summonLink.kind = BuffOpKind::SummonLink;
    summonLink.summonRoleId = 310348;
    link.persistent.push_back(summonLink);
    const int32_t linkId = admitBuff(world, owner, buffs, std::move(link));
    const uint32_t linkSerial = buff_test::findBuff(world, owner, linkId)->serial;
    REQUIRE(buff_test::findBuff(world, owner, linkId)->boundSummon == summoned);
    REQUIRE_FALSE(buff_test::findBuff(world, owner, linkId)->summonByeFired);
    REQUIRE(world.ecs().get<BuffListComponent>(summoned).summonDeathHook.holder == owner);
    REQUIRE(world.ecs().get<BuffListComponent>(summoned).summonDeathHook.serial == linkSerial);
    const int32_t goodsId = conf::Config::instance().goodsDropId(conf::GoodsDropRole::HpPotion);
    REQUIRE(conf::Config::instance().find<conf::GoodsConfig>(goodsId) != nullptr);
    DropTableComponent drops;
    drops.goods = {goodsId};
    world.ecs().add(summoned, drops);
    armExpiry(world, summoned, kLogicDtMs + Fixed::fromRaw(1));
    world.ecs().get<PauseComponent>(summoned).freezeMs = kLogicDtMs * "4"_fx;
    const std::string key = roleKey(world, summoned);
    const uint64_t initialRng = hashCanonical(world.ecs().singleton<RngState>());
    World cloned = world.clone();
    World restored = restore(world);
    requireMatched(world, cloned);
    int deaths = 0;
    int despawns = 0;
    int completions = 0;
    int goodsSpawns = 0;
    int pulses = 0;
    int afterDespawn = 0;
    const std::string pulseTrace = "buff + " + roleKey(world, owner) + ' ' + std::to_string(pulseId);
    for (int frame = 0; frame < 600 && afterDespawn < 20; ++frame)
    {
        const FrameInput input{world.frame() + 1, {}, {}, {}};
        world.tick(input);
        cloned.tick(input);
        restored.tick(input);
        requireMatched(world, cloned);
        requireMatched(world, restored);
        deaths += traceCount(world, "death " + key);
        pulses += static_cast<int>(std::count(world.traceLines().begin(), world.traceLines().end(), pulseTrace));
        for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
        {
            if (event.entity == summoned)
            {
                despawns += std::holds_alternative<EntityDespawned>(event.payload) ? 1 : 0;
                completions += std::holds_alternative<RoleDeath>(event.payload) ? 1 : 0;
            }
            if (const auto* spawned = std::get_if<EntitySpawned>(&event.payload))
                goodsSpawns += spawned->kind == PresentEntityKind::Goods && spawned->configId == goodsId ? 1 : 0;
        }
        if (frame == 0)
        {
            REQUIRE(world.ecs().alive(summoned));
            CHECK(world.ecs().get<SummonComponent>(summoned).remainingMs == Fixed::fromRaw(1));
            CHECK_FALSE(world.ecs().get<HealthComponent>(summoned).dead);
        }
        if (frame == 1)
        {
            requireExpired(world, summoned);
            CHECK(world.ecs().get<HitStateComponent>(summoned).enterPending);
            // 再从到期且尚未 enter 的快照续跑，覆盖负哨兵与延迟动作的恢复。
            cloned = world.clone();
            restored = restore(world);
        }
        if (frame >= 1)
        {
            REQUIRE(world.ecs().alive(owner));
            CHECK(world.ecs().get<HealthComponent>(owner).ep == "1"_fx);
            REQUIRE(buff_test::findBuff(world, owner, linkId) != nullptr);
            CHECK(buff_test::findBuff(world, owner, linkId)->boundSummon == summoned);
            CHECK(buff_test::findBuff(world, owner, linkId)->summonByeFired);
            CHECK(buff_test::statSum(world, owner, static_cast<int32_t>(BuffStat::AvoidHurt)) == Fixed{});
            CHECK(buff_test::statSum(world, owner, static_cast<int32_t>(BuffStat::HpLock)) == Fixed{});
        }
        if (frame >= 1 && frame <= 3)
        {
            for (World* branch : {&world, &cloned, &restored})
            {
                REQUIRE(branch->ecs().alive(summoned));
                REQUIRE(branch->ecs().has<SummonComponent>(summoned));
                health::rules::expireSummon(*branch, summoned);
            }
            requireMatched(world, cloned);
            requireMatched(world, restored);
        }
        if (!world.ecs().alive(summoned))
            ++afterDespawn;
    }
    CHECK(afterDespawn == 20);
    CHECK(deaths == 1);
    CHECK(despawns == 1);
    CHECK(completions == 1);
    CHECK(goodsSpawns == 1);
    CHECK(pulses == 1);
    REQUIRE(world.ecs().alive(owner));
    CHECK(world.ecs().get<HealthComponent>(owner).ep == "1"_fx);
    CHECK(buff_test::stackOf(world, owner, pulseId) == 1);
    CHECK(hashCanonical(world.ecs().singleton<RngState>()) != initialRng);
    for (World* branch : {&world, &cloned, &restored})
    {
        REQUIRE(buff_test::findBuff(*branch, owner, linkId) != nullptr);
        CHECK(buff_test::findBuff(*branch, owner, linkId)->boundSummon == summoned);
        CHECK(buff_test::findBuff(*branch, owner, linkId)->summonByeFired);
        buff::rules::remove(*branch, owner, linkId);
        CHECK(buff_test::findBuff(*branch, owner, linkId) == nullptr);
        CHECK(branch->ecs().get<HealthComponent>(owner).ep == "1"_fx);
    }
    requireMatched(world, cloned);
    requireMatched(world, restored);
}
