// [8.1] CombatSystem
// 读：身份与活动状态、特效及命中配置、命中记录、双方属性与资源、角色与施法状态、朝向、召唤归属、连击与能力列表
// 写：`HitTrackerComponent`、`HealthComponent`、`PauseComponent`、`ScheduledActions`、`HitStateComponent`、`SkillCastComponent`、`TransformComponent`、`ComboMeterComponent`、`AiBrainComponent`、`AbilityListComponent.hitCritical`、`RngState`
// 消费：`ContactEvent`(特效→角色)
// 产生：`HitEvent`、`HpEvent`、`DeathRequest`、`HitStopEvent`、`SpawnRequest`、`DespawnRequest`、`CastEvent`，同步触发 Buff 和能力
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

// 创建顺序由身份组件的遍历顺序决定，找不到的句柄排在末尾。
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

// 友方无命中行时直接允许施加效果。有命中行时检查次数与状态，但不消耗次数。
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

// 已消耗命中次数。无敌先于属性闪避，命中被无敌挡下时不抽闪避随机数。
bool beginHit(World& world, const combat::rules::HitContext& ctx, const BuffContext& hitCtx)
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

    // 在写入受击特效前被拒绝的目标保留上一次受击身份。
    if (health::rules::isDead(ecs.get<HealthComponent>(ctx.target)) ||
        ecs.has<InactiveComponent>(ctx.target) || ecs.has<DespawningComponent>(ctx.target))
        return false;
    if (ctx.effectRow->hitExtraControl.size() > 1 && ctx.effectRow->hitExtraControl[1] == 0 &&
        ecs.get<RoleStateComponent>(ctx.target).state == RoleStateId::GetUp && ctx.hit->hitMust != 1)
        return false;
    ecs.get<HitStateComponent>(ctx.target).beHitEffectId = ctx.effectId;
    buff::rules::fire(world, ctx.target, conf::battle::TriggerPoint::BeforeToBeHit, hitCtx);
    // 回调可能禁用或回收目标，此时已写入的受击身份仍保留。
    return !ecs.has<InactiveComponent>(ctx.target) && !ecs.has<DespawningComponent>(ctx.target);
}

// BeforeToBeHit 返回后重新读取状态。机械目标消耗次数，其他目标检查倒地与浮空。
bool prepareDamage(World& world, combat::rules::HitContext& ctx)
{
    auto& ecs = world.ecs();
    const RoleStateId state = ecs.get<RoleStateComponent>(ctx.target).state;
    if (state == RoleStateId::Death || state == RoleStateId::GetUp || state == RoleStateId::Wake)
        return false;
    if (ecs.get<IdentityComponent>(ctx.target).roleType == EntityRoleType::kMachine)
    {
        if (ecs.get<HealthComponent>(ctx.target).machineHitsRemaining <= 0)
            return false;
        // 次数耗尽时立即判死，本次仍继续计算伤害。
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

    return true;
}

// 改血及其同步回调结束后才判断霸体。霸体跳过顿帧和受击动作，仍结算仇恨、连击和回能。
void applyHitResponse(World& world, const combat::rules::HitContext& ctx)
{
    auto& ecs = world.ecs();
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
}

// 攻击者收到的是受击结束回调前的死亡状态。回调后的存活检查只决定是否清除受击身份。
void finishHit(World& world, const combat::rules::HitContext& ctx, BuffContext& hitCtx, EffectCreatorKind creatorKind)
{
    auto& ecs = world.ecs();
    hitCtx.targetDead = health::rules::isDead(ecs.get<HealthComponent>(ctx.target));
    if (!hitCtx.targetDead)
    {
        buff::rules::fire(world, ctx.target, conf::battle::TriggerPoint::AfterToBeHit, hitCtx);
        if (!health::rules::isDead(ecs.get<HealthComponent>(ctx.target)))
            ecs.get<HitStateComponent>(ctx.target).beHitEffectId = 0;
    }
    const EntityRoleType targetRoleType = ecs.get<IdentityComponent>(ctx.target).roleType;
    combat::rules::recoverEp(world, ctx.attacker,
                            ctx.effectRow->energy * (targetRoleType == EntityRoleType::kBoss ? "1.5"_fx : "1"_fx));
    {
        // 能力创建的特效只抑制能力的 AfterHit，普通 Buff 仍在暴击作用域内触发。
        HitCriticalScope critical(world, ctx.attacker, ctx.critical);
        buff::detail::fireHitEnded(world, ctx.attacker, hitCtx, creatorKind != EffectCreatorKind::Capability);
    }
}

// 单次命中的早退只结束受击处理，接触减益由外层独立判定。
void resolveHit(World& world, combat::rules::HitContext& ctx, BuffContext& hitCtx, const BuffContext& effectBuff,
                EffectCreatorKind creatorKind)
{
    if (!beginHit(world, ctx, hitCtx))
        return;
    // 无伤害类型只附加友方效果和受击特效，不扣机械次数，也不触发伤害结束回调。
    if (ctx.hit->hitType == -1)
    {
        if (ctx.friendly)
            applyFriendlyEffect(world, ctx, hitCtx, effectBuff);
        combat::rules::spawnHitEffects(world, ctx);
        return;
    }
    if (!prepareDamage(world, ctx))
        return;

    buff::rules::fire(world, ctx.attacker, conf::battle::TriggerPoint::BeforeHit, hitCtx);
    combat::rules::computeDamage(world, ctx);
    combat::rules::applyDamage(world, ctx);
    hitCtx.damage   = ctx.damage;
    hitCtx.critical = ctx.critical;
    applyHitResponse(world, ctx);
    finishHit(world, ctx, hitCtx, creatorKind);
    if (ctx.friendly && !skill::rules::isDodging(world, ctx.target))
        applyFriendlyEffect(world, ctx, hitCtx, effectBuff);
    combat::rules::emitHit(world, ctx);
    combat::rules::spawnHitEffects(world, ctx);
}

// 只排序副本，保留其他接触消费者看到的队列。排序键是攻击特效和目标的创建顺序。
std::vector<ContactEvent> orderedContacts(World& world)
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

    return contacts;
}

// 一批接触共享特效的命中间隔，次数和目标记录则立即对下一次接触生效。
class CombatPass
{
public:
    // 批次只借用当前世界，跨帧记录由特效组件持有。
    explicit CombatPass(World& world) : m_world(world) {}

    // 等所有目标结算完再提交间隔，同一特效命中多次就按原顺序提交多次。
    void run(const std::vector<ContactEvent>& contacts)
    {
        for (const ContactEvent& contact : contacts)
            resolveContact(contact);
        for (const Entity effect : m_hitEffects)
            combat::rules::commitHitInterval(m_world, effect);
    }

private:
    // 路由通过后立即固定创建者类型，后续同步回调可能改变特效状态。
    void resolveContact(const ContactEvent& contact)
    {
        if (contact.phase == ContactPhase::End)
            return;
        World& world = m_world;
        combat::rules::HitContext ctx;
        if (!combat::rules::routeContact(world, contact, ctx))
            return;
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
            return;
        }
        if (combat::rules::canHit(world, ctx))
        {
            combat::rules::recordHit(world, ctx);
            m_hitEffects.push_back(ctx.effect);
            resolveHit(world, ctx, hitCtx, effectBuff, creatorKind);
        }
        // 未通过 canHit 也能施加接触减益。受击可能打断闪避，必须在这里重新判断。
        if (!ctx.friendly && !skill::rules::isDodging(world, ctx.target))
        {
            for (const int32_t id : ctx.effectRow->debuffId)
                if (id > 0)
                    buff::rules::admit(world, ctx.target, id, effectBuff);
        }
    }

    // 同步回调和命中记录所属的世界。
    World& m_world;
    // 已消耗次数、待提交间隔的特效，包含无敌或闪避挡下的命中。
    std::vector<Entity> m_hitEffects;
};
}  // namespace

// 在触发任何命中回调前固定本批接触及顺序。
void runCombat(World& world)
{
    const auto contacts = orderedContacts(world);
    CombatPass(world).run(contacts);
}
}  // namespace mugen::sim
