#include "mugen/sim/combat/CombatRules.h"
#include "mugen/sim/combat/ContactRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/ai/AiRules.h"
#include "mugen/sim/base/Rng.h"
#include "mugen/sim/combat/DamageRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/BuffDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include <algorithm>
#include <utility>

namespace mugen::sim::combat::rules
{
namespace
{
// 顿帧事实记录写入的毫秒数，实际暂停帧数还取决于后续帧的时间步长。
void emitHitStop(World& world, Entity entity, Fixed freezeMs)
{
    HitStopEvent event;
    event.entity   = entity;
    event.freezeMs = freezeMs;
    world.ecs().singleton<EventQueue<HitStopEvent>>().push(event);
}
// 连击数达到分档阈值时取下一档的系数，最高档封顶。
std::pair<Fixed, Fixed> formulaMN(int32_t comboNum)
{
    constexpr size_t count = conf::kComboFormulaCombo.size();
    for (size_t i = 0; i < count; ++i)
    {
        const int32_t threshold = conf::kComboFormulaCombo[i];
        if (threshold > comboNum)
            return {conf::kComboFormulaM[i], conf::kComboFormulaN[i]};
        if (threshold <= comboNum && i == count - 1)
            return {conf::kComboFormulaM[i], conf::kComboFormulaN[i]};
    }
    return {"0"_fx, "0"_fx};
}
// 按当前经验重算评价等级：第一个大于经验的阶段阈值决定等级；封顶经验取最高等级。
void recomputeComboGrade(ComboMeterComponent& meter)
{
    for (size_t i = 0; i < conf::kComboStageExp.size(); ++i)
    {
        if (conf::kComboStageExp[i] > meter.exp)
        {
            meter.grade = static_cast<int32_t>(i + 1);
            return;
        }
    }
    meter.grade = static_cast<int32_t>(conf::kComboStageExp.size());
}
// 召唤物的连击计入仍有效的根主人。同一连击中，同一目标只奖励一次击杀经验。
void addComboFromHit(World& world, const HitContext& ctx)
{
    auto& ecs      = world.ecs();
    Entity owner   = ctx.attacker;
    if (const auto* summon = ecs.tryGet<SummonComponent>(ctx.attacker); summon && ecs.alive(summon->root))
        owner = summon->root;
    auto* meter = ecs.tryGet<ComboMeterComponent>(owner);
    if (!meter || !ctx.effectRow)
        return;
    const Fixed paramExp =
        ecs.has<StatsComponent>(owner)
            ? ecs.get<StatsComponent>(owner).finalStat(conf::battle::BuffStat::ComboExpScale)
            : Fixed::fromInt(1);
    const Fixed rawExp = ctx.effectRow->comboExp * paramExp;
    ++meter->count;
    meter->maxCount  = std::max(meter->maxCount, meter->count);
    meter->timerMs   = {};
    const auto [m, n] = formulaMN(meter->count);
    Fixed comboExp    = (rawExp + m) * n;
    Fixed specialExp;
    const bool alreadyKilled =
        std::find(meter->killedTargets.begin(), meter->killedTargets.end(), ctx.target) != meter->killedTargets.end();
    if (health::rules::isDead(ecs.get<HealthComponent>(ctx.target)) && !alreadyKilled)
    {
        specialExp = conf::kComboKillExp;
        meter->killedTargets.push_back(ctx.target);
    }
    else if (ecs.has<StatusFlagsComponent>(ctx.target) &&
             ecs.get<StatusFlagsComponent>(ctx.target).active(mugen::ExtraState::Stun))
        specialExp = conf::kComboStunExp;
    Fixed typeRate = "1"_fx;
    if (ecs.has<IdentityComponent>(ctx.target) &&
        ecs.get<IdentityComponent>(ctx.target).roleType == EntityRoleType::kBoss)
        typeRate = conf::kComboBossExpRate;
    comboExp = (comboExp + specialExp) * typeRate + meter->exp;
    if (comboExp > conf::kComboStageExp.back())
        comboExp = conf::kComboStageExp.back();
    meter->exp = comboExp;
    recomputeComboGrade(*meter);
    meter->maxGrade = std::max(meter->maxGrade, meter->grade);
}
// 首次命中记录当前生命减去最大生命比例后的阈值。
void initHitProtect(World& world, Entity target, HitStateComponent& hitState)
{
    if (!world.setup().pvp || hitState.hitProtectHp)
        return;
    const auto& health          = world.ecs().get<HealthComponent>(target);
    hitState.hitProtectHp       = std::max(Fixed{}, health.hp - health.maxHp * conf::kHitProtectHpScale);
    hitState.hitProtectTime     = Fixed::fromInt(conf::kHitProtectCleanTime);
    hitState.hitProtectExecuted = false;
}
}  // namespace

// 死亡、关闭受击、次数或间隔限制会阻止记次。无敌、闪避与姿态限制在记次后判定。
bool canHit(const World& world, const HitContext& ctx)
{
    if (!ctx.hit)
        return false;
    const auto& ecs = world.ecs();
    const auto& tracker = ecs.get<HitTrackerComponent>(ctx.effect);
    const auto& health = ecs.get<HealthComponent>(ctx.target);
    if (tracker.hitInterval > Fixed{} || (ctx.hit->hitCounts != -1 && tracker.hitCount >= ctx.hit->hitCounts))
        return false;
    if (health::rules::isDead(health) || !health.beHitEnabled)
        return false;
    if (ctx.hit->hitInterval == -1)
    {
        if (std::find(tracker.hitTargets.begin(), tracker.hitTargets.end(), ctx.target) != tracker.hitTargets.end())
            return false;
        if (ctx.hit->hitCounts != -1 && static_cast<int32_t>(tracker.hitTargets.size()) >= ctx.hit->hitCounts)
            return false;
    }
    return true;
}

// 直接命中查询同时要求路由有效和允许命中，接触减益另行判断。
bool gate(World& world, const ContactEvent& contact, HitContext& ctx)
{
    return routeContact(world, contact, ctx) && canHit(world, ctx);
}

// 同帧多个目标共享次数上限。间隔为 -1 时还需跨帧记住每个已命中目标。
void recordHit(World& world, const HitContext& ctx)
{
    auto& tracker = world.ecs().get<HitTrackerComponent>(ctx.effect);
    if (ctx.hit->hitInterval == -1)
        tracker.hitTargets.push_back(ctx.target);
    ++tracker.hitCount;
}

// 批末按特效当前配置设置间隔，避免提前挡住同批次后续目标。
void commitHitInterval(World& world, Entity effect)
{
    auto& tracker = world.ecs().get<HitTrackerComponent>(effect);
    if (world.ecs().has<EffectInfoComponent>(effect))
    {
        const auto& info = world.ecs().get<EffectInfoComponent>(effect);
        const auto* effectRow = conf::Config::instance().find<conf::battle::EffectDef>(info.configId);
        const auto* hitRow = effectRow && effectRow->hitId > 0
                                 ? conf::Config::instance().find<conf::battle::HitDef>(effectRow->hitId)
                                 : nullptr;
        if (hitRow && hitRow->hitInterval != -1)
            tracker.hitInterval = Fixed::fromInt(hitRow->hitInterval);
    }
}

// 只有 hitMust 为零才抽属性闪避，成功时先发 Miss 再由调用方触发回调。
bool resolveDodge(World& world, const HitContext& ctx)
{
    if (ctx.hit->hitMust != 0)
        return false;
    DamageInput input;
    input.attacker = &world.ecs().get<StatsComponent>(ctx.attacker);
    input.target   = &world.ecs().get<StatsComponent>(ctx.target);
    input.hit      = ctx.hit;
    if (!attributeDodge(input, rng::draw(world, rng::DrawKind::Dodge)))
        return false;
    HitEvent event;
    event.effect   = ctx.effect;
    event.target   = ctx.target;
    event.hitDefId = ctx.hit->id;
    event.effectId = ctx.effectId;
    event.result   = HitResult::Miss;
    world.ecs().singleton<EventQueue<HitEvent>>().push(event);
    return true;
}

// BeforeHit 返回后读取双方属性。每次计算先抽暴击，再抽伤害浮动。
void computeDamage(World& world, HitContext& ctx)
{
    DamageInput input;
    input.attacker     = &world.ecs().get<StatsComponent>(ctx.attacker);
    input.target       = &world.ecs().get<StatsComponent>(ctx.target);
    input.hit          = ctx.hit;
    input.standardHurt = standardHurt(world, ctx.attacker);
    input.pvp          = world.setup().pvp;
    const Fixed critDraw  = rng::draw(world, rng::DrawKind::Crit);
    const Fixed floatDraw = rng::draw(world, rng::DrawKind::DamageFloat);
    ctx.damage          = calculateDamage(input, critDraw, floatDraw, ctx.critical);
}

// 生命规则同步处理护盾、锁血和免死。合并改血后的死亡转变与机械次数耗尽的判死结果。
void applyDamage(World& world, HitContext& ctx)
{
    const bool wasDead = health::rules::isDead(world.ecs().get<HealthComponent>(ctx.target));
    health::rules::applyDelta(world, ctx.target, -ctx.damage, HpCause::Hit, ctx.attacker, ctx.effect);
    ctx.killed = ctx.killed || (!wasDead && health::rules::isDead(world.ecs().get<HealthComponent>(ctx.target)));
}

// 特效和攻击者按开关直接覆盖顿帧。目标先取消已有延迟动作，即使延迟为零也经调度表生效。
void applyHitStop(World& world, const HitContext& ctx)
{
    const Fixed freeze = Fixed::fromInt(ctx.hit->freezeTime);
    auto& ecs          = world.ecs();
    if (ctx.hit->freezeTimeControlEffect == 0)
    {
        ecs.get<PauseComponent>(ctx.effect).freezeMs = freeze;
        emitHitStop(world, ctx.effect, freeze);
    }
    if (ctx.hit->freezeTimeControlRole == 0)
    {
        ecs.get<PauseComponent>(ctx.attacker).freezeMs = freeze;
        emitHitStop(world, ctx.attacker, freeze);
    }
    if (ecs.has<PauseComponent>(ctx.target))
    {
        auto& actions = ecs.singleton<ScheduledActions>();
        actions.cancelOwner(ctx.target);
        actions.add(ctx.target, Fixed::fromInt(ctx.hit->freezeTimeDelay), freeze);
    }
}

// 非霸体目标立即更新朝向和硬直，受击状态转移留给角色状态机。
void requestHitReaction(World& world, const HitContext& ctx)
{
    auto& ecs              = world.ecs();
    const auto& roleState  = ecs.get<RoleStateComponent>(ctx.target);
    const bool inHitFamily = role::isHitState(roleState.state);
    const auto& targetIdentity = ecs.get<IdentityComponent>(ctx.target);
    const bool dead             = health::rules::isDead(ecs.get<HealthComponent>(ctx.target));
    const auto* roleRow =
        conf::Config::instance().find<conf::battle::RoleDef>(targetIdentity.configId);
    // 已在受击状态的英雄或 Boss 死亡后不再排入新请求，避免重启受击位移。
    const bool heroOrBoss = targetIdentity.roleType == EntityRoleType::kHero ||
                            targetIdentity.roleType == EntityRoleType::kBoss;
    const bool skipHitQueue = inHitFamily && dead && heroOrBoss;

    auto& hitState              = ecs.get<HitStateComponent>(ctx.target);
    const auto& effectTransform = ecs.get<TransformComponent>(ctx.effect);
    const int32_t facing        = -effectTransform.towardX;
    ecs.get<TransformComponent>(ctx.target).towardX = facing;
    ecs.get<TransformComponent>(ctx.target).vectorX = Fixed::fromInt(facing);
    // 倒地且已有硬直时保留剩余时间，角色配置的硬直覆盖值仍优先。
    const Fixed floorScale =
        Fixed::fromInt(1) + ecs.get<StatsComponent>(ctx.target).finalStat(conf::battle::BuffStat::AddFloorTime);
    if (hitState.stiffTime == Fixed{} || roleState.state != RoleStateId::HitFloor)
        hitState.stiffTime = Fixed::fromInt(ctx.hit->stiffTime) * floorScale;
    if (roleRow && roleRow->hitStiffTime != -1)
        hitState.stiffTime = Fixed::fromInt(roleRow->hitStiffTime) * floorScale;
    int32_t displacementId = -1;
    if (roleRow && roleRow->hitDisplacementId != 0)
        displacementId = (roleRow->hitDisplacementId == -1 || ctx.hit->hitType == 0) ? ctx.hit->displacementId
                                                                                        : roleRow->hitDisplacementId;
    if (!skipHitQueue)
    {
        hitState.pendingHitDefId       = ctx.hit->id;
        hitState.pendingHitType        = ctx.hit->hitType;
        hitState.pendingDisplacementId = displacementId;
        hitState.pendingTowardX        = facing;
        // 有浮空值的角色耗尽浮空值后，追击次数影响硬直和下落速度。
        if (inHitFamily && hitState.rigidity <= Fixed{} && roleRow && roleRow->rigidity > 0)
            ++hitState.hitCounts;
    }
    if (inHitFamily)
    {
        if (hitState.hitProtectHp && !hitState.hitProtectExecuted)
            hitState.hitProtectTime = Fixed::fromInt(conf::kHitProtectCleanTime);
    }
    else if (!dead)
        initHitProtect(world, ctx.target, hitState);
    if (!inHitFamily && !dead && ctx.hit->hitType != -1)
        skill::rules::forceInterrupt(world, ctx.target);
}

// 受击特效继承来源技能和交点，同目标的同种特效由生成规则决定是否复用。
void spawnHitEffects(World& world, const HitContext& ctx)
{
    for (const int32_t id : ctx.effectRow->hitEffectIds)
        if (id > 0)
            effect::rules::spawnHitEffect(world, ctx.attacker, ctx.effect, id, ctx.target,
                                          {ctx.skillId, ctx.baseSkillId, ctx.slot, 0, 0},
                                          ctx.contact);
}

// 命中事实保留公式伤害。即使全部被护盾吸收或锁血抵消，仍记录命中和暴击结果。
void emitHit(World& world, const HitContext& ctx)
{
    HitEvent hitEvent;
    hitEvent.attacker = ctx.attacker;
    hitEvent.effect   = ctx.effect;
    hitEvent.target   = ctx.target;
    hitEvent.hitDefId = ctx.hit->id;
    hitEvent.effectId = ctx.effectId;
    hitEvent.result   = HitResult::Hit;
    hitEvent.damage   = ctx.damage;
    hitEvent.critical = ctx.critical;
    hitEvent.killed   = ctx.killed;
    hitEvent.contact  = ctx.contact.point;
    world.ecs().singleton<EventQueue<HitEvent>>().push(hitEvent);
}

// 命中后按倍率回复 EP，暴气期间不回复。
void recoverEp(World& world, Entity entity, Fixed value)
{
    auto& ecs = world.ecs();
    if (!ecs.has<HealthComponent>(entity))
        return;
    if (const auto* cast = ecs.tryGet<SkillCastComponent>(entity); cast && cast->crazy)
        return;
    const Fixed scale =
        ecs.has<StatsComponent>(entity)
            ? ecs.get<StatsComponent>(entity).finalStat(conf::battle::BuffStat::EpRecoveryScale)
            : Fixed::fromInt(1);
    auto& health = ecs.get<HealthComponent>(entity);
    health.ep    = std::clamp(health.ep + value * scale, Fixed{}, health.maxEp);
}

// 命中结算：仇恨、连击评价与受击回 EP（在 AfterToBeHit 之前）。
void settleHitFeedback(World& world, const HitContext& ctx)
{
    auto& ecs = world.ecs();
    ai::rules::addThreat(world, ctx.target, ctx.attacker, ctx.damage);
    addComboFromHit(world, ctx);
    if (!ecs.has<HealthComponent>(ctx.target))
        return;
    const Fixed maxHp = ecs.get<HealthComponent>(ctx.target).maxHp;
    if (maxHp > Fixed{})
        recoverEp(world, ctx.target,
                  std::min("100"_fx * ctx.damage / maxHp, "100"_fx) * conf::kCrazyFromHurtValue);
}

// autoRelease 2/3：命中目标数达标则回收。2 关闭后继，3 保留后继给 DespawnSystem。
void expireByHitCount(World& world)
{
    world.ecs().each<LifetimeComponent, EffectInfoComponent, HitTrackerComponent>(
        [&](Entity entity, const LifetimeComponent& life, EffectInfoComponent& info, const HitTrackerComponent& tracker) {
            if (world.ecs().has<DespawningComponent>(entity))
                return;
            if (life.autoRelease != 2 && life.autoRelease != 3)
                return;
            const auto* effectRow = conf::Config::instance().find<conf::battle::EffectDef>(info.configId);
            const auto* hitRow    = effectRow && effectRow->hitId > 0
                                        ? conf::Config::instance().find<conf::battle::HitDef>(effectRow->hitId)
                                        : nullptr;
            if (!hitRow || hitRow->hitInterval != -1 || hitRow->hitCounts == -1)
                return;
            if (static_cast<int32_t>(tracker.hitTargets.size()) < hitRow->hitCounts)
                return;
            info.next = life.autoRelease == 3;
            life::rules::despawn(world, entity, DespawnReason::HitCount);
        });
}
}  // namespace mugen::sim::combat::rules
