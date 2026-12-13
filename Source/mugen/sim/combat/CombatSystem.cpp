// [8.1] CombatSystem
// 读：`ContactEvent`、`EffectInfoComponent`、`HitTrackerComponent`、`HitDef`、`StatsComponent`、`StatusFlagsComponent`、`RoleStateComponent`、`SkillCastComponent`、`HealthComponent`、`IdentityComponent`、`TransformComponent`、`ComboMeterComponent`、`SummonComponent`、`AbilityListComponent`
// 写：`HitTrackerComponent`、`HealthComponent`（经 health::rules）、`PauseComponent`、`HitStateComponent`(受击请求与特效身份)、`SkillCastComponent`(强制打断)、`TransformComponent`(受击朝向)、`ComboMeterComponent`、`AiBrainComponent`(仇恨)、`AbilityListComponent.hitCritical`
// 消费：`ContactEvent`(特效→角色)
// 产生：`HitEvent`、`HpEvent`、`DeathRequest`、`HitStopEvent`、`SpawnRequest`(受击特效)、`DespawnRequest`、`CastEvent`(Cancelled)；RNG
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffInternal.h"
#include "mugen/sim/combat/CombatRules.h"
#include "mugen/sim/combat/ContactRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include <algorithm>
#include <optional>
#include <variant>
#include <vector>

namespace mugen::sim
{
namespace
{
// 暴击只在攻击者命中结束的同步回调中有效；嵌套命中恢复外层值。
class HitCriticalScope
{
public:
    // 保存当前层的值，不将暴击写成可延迟重放的事件历史。
    HitCriticalScope(World& world, Entity holder, bool critical) : m_world(world), m_holder(holder)
    {
        if (auto* list = m_world.ecs().tryGet<AbilityListComponent>(m_holder))
        {
            m_previous = list->hitCritical;
            list->hitCritical = critical;
        }
    }
    // 回调可能删除或扩容列表，恢复时重新验证持有者世代。
    ~HitCriticalScope()
    {
        if (m_previous)
            if (auto* list = m_world.ecs().tryGet<AbilityListComponent>(m_holder))
                list->hitCritical = *m_previous;
    }
    HitCriticalScope(const HitCriticalScope&) = delete;
    HitCriticalScope& operator=(const HitCriticalScope&) = delete;

private:
    // 本次同步分派所属的世界。
    World& m_world;
    // 保留持有者世代，不保留组件地址。
    Entity m_holder;
    // 缺少列表时不建立作用域；存在时保存外层暴击值。
    std::optional<bool> m_previous;
};

// 实体创建序（each 的遍历序），供 R5 排序。
size_t creationRank(const std::vector<Entity>& created, Entity entity)
{
    const auto it = std::find(created.begin(), created.end(), entity);
    return it == created.end() ? created.size() : static_cast<size_t>(it - created.begin());
}
// 首次命中记录当前生命减去最大生命比例后的阈值。
void initHitProtect(World& world, Entity target)
{
    if (!world.setup().pvp || !world.ecs().has<HitStateComponent>(target))
        return;
    auto& hitState = world.ecs().get<HitStateComponent>(target);
    if (hitState.hitProtectHp)
        return;
    const auto& health          = world.ecs().get<HealthComponent>(target);
    hitState.hitProtectHp       = std::max(Fixed{}, health.hp - health.maxHp * conf::kHitProtectHpScale);
    hitState.hitProtectTime     = Fixed::fromInt(conf::kHitProtectCleanTime);
    hitState.hitProtectExecuted = false;
}

// 施加特效在友方命中时选择的正面 Buff，并触发同阵营命中事件。
void applyFriendlyEffect(World& world, const combat::rules::HitContext& ctx, const BuffContext& hitCtx,
                         const BuffContext& effectBuff)
{
    const auto* row = ctx.effectRow;
    const auto admit = [&](Entity entity, const std::vector<int32_t>& ids, const BuffContext& context) {
        for (const int32_t id : ids)
            if (id > 0)
                buff::rules::admit(world, entity, id, context);
    };
    if (ctx.target == ctx.attacker)
        admit(ctx.attacker, row->buffId, effectBuff);
    else if (const auto* all = std::get_if<int32_t>(&row->buffAllId); all)
    {
        if (*all > 0)
            buff::rules::admit(world, ctx.target, *all, effectBuff);
    }
    else
        admit(ctx.target, *std::get_if<std::vector<int32_t>>(&row->buffAllId), effectBuff);

    if (row->specialabilityId > 0)
    {
        buff::rules::admitAbility(world, ctx.attacker, row->specialabilityId, ctx.attacker);
        buff::rules::fireAbility(world, ctx.attacker, row->specialabilityId, conf::battle::TriggerPoint::BeforeHit);
        buff::rules::fireAbility(world, ctx.attacker, row->specialabilityId, conf::battle::TriggerPoint::AfterHit);
    }
    if (ctx.target != ctx.attacker && row->specialabilityAllId > 0)
    {
        buff::rules::admitAbility(world, ctx.target, row->specialabilityAllId, ctx.attacker);
        buff::rules::fireAbility(world, ctx.target, row->specialabilityAllId, conf::battle::TriggerPoint::BeforeHit);
        buff::rules::fireAbility(world, ctx.target, row->specialabilityAllId, conf::battle::TriggerPoint::AfterHit);
    }
    if (ctx.target != ctx.attacker)
    {
        BuffContext targetContext = hitCtx;
        targetContext.target      = ctx.attacker;
        buff::rules::fire(world, ctx.target, conf::battle::TriggerPoint::BeforeHit, targetContext);
        buff::rules::fire(world, ctx.target, conf::battle::TriggerPoint::AfterHit, targetContext);
    }
}

// Ally / All 的友方接触只走正面效果；AllyHit 对友方仍走伤害管线。
bool skipHostilePipeline(const combat::rules::HitContext& ctx)
{
    const auto hitTarget = static_cast<conf::battle::EffectHitTarget>(ctx.effectRow->hitTarget);
    return ctx.friendly && hitTarget != conf::battle::EffectHitTarget::AllyHit;
}

// 友方正面效果保留原有的无副作用状态门控，不进入敌对受击与预算记录。
bool canApplyFriendly(const World& world, const combat::rules::HitContext& ctx)
{
    if (!ctx.hit)
        return true;
    if (!combat::rules::canHit(world, ctx))
        return false;
    const auto& ecs = world.ecs();
    const RoleStateId state = ecs.get<RoleStateComponent>(ctx.target).state;
    if (ctx.effectRow->hitExtraControl.size() > 1 && ctx.effectRow->hitExtraControl[1] == 0 &&
        state == RoleStateId::GetUp && ctx.hit->hitMust != 1)
        return false;
    if (ctx.hit->hitType == -1)
        return true;
    if (state == RoleStateId::Death || state == RoleStateId::GetUp || state == RoleStateId::Wake)
        return false;
    const bool floor = state == RoleStateId::HitFloor && ecs.get<TransformComponent>(ctx.target).position.y == Fixed{};
    const bool air = state == RoleStateId::HitUp || state == RoleStateId::HitDown;
    return !((ctx.hit->hitCondition == 0 || ctx.hit->hitCondition == 2) && floor) &&
           !((ctx.hit->hitCondition == 1 || ctx.hit->hitCondition == 2) && air);
}

// 预算已记录；接收方拒绝只停止命中，不决定独立的接触减益尾段。
bool resolveHit(World& world, combat::rules::HitContext& ctx, BuffContext& hitCtx, const BuffContext& effectBuff,
                EffectCreatorKind creatorKind)
{
    auto& ecs = world.ecs();
    const bool invincible = ecs.has<StatusFlagsComponent>(ctx.target) &&
                            ecs.get<StatusFlagsComponent>(ctx.target).active(mugen::ExtraState::Invincible);
    const bool invincibleGate = invincible && !ctx.effectRow->hitExtraControl.empty() &&
                                ctx.effectRow->hitExtraControl.front() == 0 && ctx.hit->hitMust != 1;
    if (invincibleGate)
    {
        const bool dodging = skill::rules::isDodging(world, ctx.target);
        HitEvent event;
        event.effect = ctx.effect;
        event.target = ctx.target;
        event.attacker = ctx.attacker;
        event.hitDefId = ctx.hit->id;
        event.effectId = ctx.effectId;
        event.result = dodging ? HitResult::Evade : HitResult::NoDamage;
        ecs.singleton<EventQueue<HitEvent>>().push(event);
        if (dodging)
            buff::rules::fire(world, ctx.target, conf::battle::TriggerPoint::EvadeSuccess, hitCtx);
        return false;
    }
    if (combat::rules::resolveDodge(world, ctx))
    {
        buff::rules::fire(world, ctx.target, conf::battle::TriggerPoint::AttackMiss, hitCtx);
        return false;
    }

    // 起身保护和同步后的死亡/逻辑禁用拒绝保留上一次受击身份。
    if (health::rules::isDead(ecs.get<HealthComponent>(ctx.target)) ||
        ecs.has<InactiveComponent>(ctx.target) || ecs.has<DespawningComponent>(ctx.target))
        return false;
    if (ctx.effectRow->hitExtraControl.size() > 1 && ctx.effectRow->hitExtraControl[1] == 0 &&
        ecs.get<RoleStateComponent>(ctx.target).state == RoleStateId::GetUp && ctx.hit->hitMust != 1)
        return false;
    ecs.get<HitStateComponent>(ctx.target).beHitEffectId = ctx.effectId;
    buff::rules::fire(world, ctx.target, conf::battle::TriggerPoint::BeforeToBeHit, hitCtx);
    if (ecs.has<InactiveComponent>(ctx.target) || ecs.has<DespawningComponent>(ctx.target))
        return false;
    // 无伤害命中早于后置状态、机械次数和命中条件；不执行伤害结束钩子。
    if (ctx.hit->hitType == -1)
    {
        if (ctx.friendly)
            applyFriendlyEffect(world, ctx, hitCtx, effectBuff);
        combat::rules::spawnHitEffects(world, ctx);
        return true;
    }
    const RoleStateId state = ecs.get<RoleStateComponent>(ctx.target).state;
    if (state == RoleStateId::Death || state == RoleStateId::GetUp || state == RoleStateId::Wake)
        return false;
    if (ecs.get<IdentityComponent>(ctx.target).roleType == EntityRoleType::kMachine)
    {
        if (ecs.get<HealthComponent>(ctx.target).machineHitsRemaining <= 0)
            return false;
        // 返回值只表示本次耗尽判死；非终末命中也继续正常伤害。
        ctx.killed = health::rules::applyMachineHit(world, ctx.target, ctx.attacker, ctx.effect);
    }
    else
    {
        const bool floor = state == RoleStateId::HitFloor &&
                           ecs.get<TransformComponent>(ctx.target).position.y == Fixed{};
        const bool air = state == RoleStateId::HitUp || state == RoleStateId::HitDown;
        if ((ctx.hit->hitCondition == 0 || ctx.hit->hitCondition == 2) && floor)
            return false;
        if ((ctx.hit->hitCondition == 1 || ctx.hit->hitCondition == 2) && air)
            return false;
    }

    buff::rules::fire(world, ctx.attacker, conf::battle::TriggerPoint::BeforeHit, hitCtx);
    combat::rules::computeDamage(world, ctx);
    combat::rules::applyDamage(world, ctx);
    hitCtx.damage = ctx.damage;
    hitCtx.critical = ctx.critical;
    const bool superArmor = ecs.has<StatusFlagsComponent>(ctx.target) &&
                            ecs.get<StatusFlagsComponent>(ctx.target).active(mugen::ExtraState::SuperArmor);
    if (!superArmor)
    {
        combat::rules::applyHitStop(world, ctx);
        combat::rules::requestHitReaction(world, ctx);
    }
    else if (!health::rules::isDead(ecs.get<HealthComponent>(ctx.target)))
        initHitProtect(world, ctx.target);
    combat::rules::settleHitFeedback(world, ctx);
    hitCtx.targetDead = health::rules::isDead(ecs.get<HealthComponent>(ctx.target));
    if (!hitCtx.targetDead)
    {
        buff::rules::fire(world, ctx.target, conf::battle::TriggerPoint::AfterToBeHit, hitCtx);
        // 回调也可能造成死亡；只有完成存活受击结束的角色清除身份。
        if (!health::rules::isDead(ecs.get<HealthComponent>(ctx.target)))
            ecs.get<HitStateComponent>(ctx.target).beHitEffectId = 0;
    }
    const EntityRoleType targetRoleType = ecs.get<IdentityComponent>(ctx.target).roleType;
    combat::rules::recoverEp(world, ctx.attacker,
                            ctx.effectRow->energy * (targetRoleType == EntityRoleType::kBoss ? "1.5"_fx : "1"_fx));
    {
        HitCriticalScope critical(world, ctx.attacker, ctx.critical);
        buff::detail::fireHitEnded(world, ctx.attacker, hitCtx, creatorKind != EffectCreatorKind::Capability);
    }
    if (ctx.friendly && !skill::rules::isDodging(world, ctx.target))
        applyFriendlyEffect(world, ctx, hitCtx, effectBuff);
    combat::rules::emitHit(world, ctx);
    combat::rules::spawnHitEffects(world, ctx);
    return true;
}
}  // namespace

// 系统 CombatSystem：8.1 行，见 DESIGN.md §6.6。只收集并按 R5 排序接触，逐个走完命中微管线。
void runCombat(World& world)
{
    std::vector<Entity> created;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent&) { created.push_back(entity); });
    auto contacts = world.ecs().singleton<EventQueue<ContactEvent>>().items;
    std::stable_sort(contacts.begin(), contacts.end(), [&](const ContactEvent& a, const ContactEvent& b) {
        const size_t attacker = creationRank(created, a.a);
        const size_t other    = creationRank(created, b.a);
        if (attacker != other)
            return attacker < other;
        return creationRank(created, a.b) < creationRank(created, b.b);
    });

    std::vector<Entity> hitEffects;
    for (const ContactEvent& contact : contacts)
    {
        if (contact.phase == ContactPhase::End)
            continue;
        combat::rules::HitContext ctx;
        if (!combat::rules::routeContact(world, contact, ctx))
            continue;
        const EffectCreatorKind creatorKind = world.ecs().get<EffectInfoComponent>(ctx.effect).creatorKind;
        BuffContext hitCtx;
        hitCtx.applicator = ctx.attacker;
        hitCtx.target     = ctx.target;
        hitCtx.skillId    = ctx.baseSkillId > 0 ? ctx.baseSkillId : ctx.skillId;
        hitCtx.boundSkill = hitCtx.skillId;
        hitCtx.effectId   = ctx.effectId;
        // 准入只捕获特效来源的基础技能；事件技能及伤害仍由命中上下文独立传递。
        BuffContext effectBuff;
        effectBuff.applicator = ctx.attacker;
        effectBuff.target = ctx.target;
        effectBuff.frontSkillId = ctx.baseSkillId > 0 ? ctx.baseSkillId : 0;
        effectBuff.effectId = ctx.effectId;
        // Ally / All 的友方接触不记命中次数，也不进入伤害间隔。
        if (skipHostilePipeline(ctx))
        {
            if (canApplyFriendly(world, ctx))
                applyFriendlyEffect(world, ctx, hitCtx, effectBuff);
            continue;
        }
        if (combat::rules::canHit(world, ctx))
        {
            combat::rules::recordHit(world, ctx);
            hitEffects.push_back(ctx.effect);
            resolveHit(world, ctx, hitCtx, effectBuff, creatorKind);
        }
        // 伤害失败仍尝试接触减益；命中打断 Dodge 后应读取尾段的当前状态。
        if (!ctx.friendly && !skill::rules::isDodging(world, ctx.target))
        {
            for (const int32_t id : ctx.effectRow->debuffId)
                if (id > 0)
                    buff::rules::admit(world, ctx.target, id, effectBuff);
        }
    }
    // 帧末统一提交命中间隔（旧实现同帧多目标都能命中）。
    for (const Entity effect : hitEffects)
        combat::rules::commitHitInterval(world, effect);
}
}  // namespace mugen::sim
