#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/RoleDef.h"
#include <algorithm>

namespace mugen::sim::health::rules
{
namespace
{
// 受击限制数组的配置下标。
enum class HitRestrainPermit : size_t
{
    // 攻击方是否允许造成伤害。
    Attack = 0,
    // 受击方是否允许生命值变化。
    Hp = 1
};

// 读取角色的受击限制项；缺省值和 -1 都表示允许。
int32_t hitRestrainValue(const conf::battle::RoleDef* role, HitRestrainPermit permit)
{
    const size_t index = static_cast<size_t>(permit);
    if (!role || index >= role->hitRestrain.size() || role->hitRestrain[index] == -1)
        return 1;
    return role->hitRestrain[index];
}

// 从实体身份解析角色配置；资源变化可以没有攻击特效或角色来源。
const conf::battle::RoleDef* roleDef(World& world, Entity entity)
{
    if (entity.value == 0)
        return nullptr;
    const auto* identity = world.ecs().tryGet<IdentityComponent>(entity);
    if (!identity || identity->kind != SpawnKind::Role)
        return nullptr;
    return conf::Config::instance().find<conf::battle::RoleDef>(identity->configId);
}

// 统一处理所有会减少 HP 的战斗来源；普通 Cost 只绕过受击许可。
bool permitsReduction(World& world, Entity entity, Fixed delta, HpCause cause, Entity source, Entity effect)
{
    if (delta >= Fixed{} || cause == HpCause::Cost)
        return true;

    const auto& health = world.ecs().get<HealthComponent>(entity);
    if (!health.beHitEnabled)
        return false;

    const auto* targetRole = roleDef(world, entity);
    const int32_t hpPermit = hitRestrainValue(targetRole, HitRestrainPermit::Hp);
    if (cause != HpCause::Hit)
        return hpPermit > 0;

    const auto* sourceRole = effect.value == 0 ? nullptr : roleDef(world, source);
    const int32_t attackPermit = hitRestrainValue(sourceRole, HitRestrainPermit::Attack);
    return attackPermit * hpPermit > 0;
}
}  // namespace

// 扣血或回血。delta 为负表示扣减。ignoreShield 为真时扣血不经过护盾。
void applyDelta(World& world, Entity entity, Fixed delta, HpCause cause, Entity source, Entity effect, bool ignoreShield)
{
    auto& health = world.ecs().get<HealthComponent>(entity);
    if (!permitsReduction(world, entity, delta, cause, source, effect))
        return;
    if (cause == HpCause::Heal && world.ecs().has<StatusFlagsComponent>(entity) &&
        world.ecs().get<StatusFlagsComponent>(entity).noHeal > 0)
        return;
    if (delta > Fixed{} && cause == HpCause::Heal && world.ecs().has<StatsComponent>(entity))
        delta *= Fixed::fromInt(1) +
                 world.ecs().get<StatsComponent>(entity).finalStat(conf::battle::BuffStat::HealingScale);
    if (delta < Fixed{} && !ignoreShield && health.shield > Fixed{})
    {
        const Fixed absorb = std::min(health.shield, -delta);
        health.shield -= absorb;
        delta += absorb;
        if (absorb > Fixed{})
        {
            HpEvent shieldEvent;
            shieldEvent.entity = entity;
            shieldEvent.delta  = absorb;
            shieldEvent.cause  = HpCause::Shield;
            shieldEvent.source = source;
            world.ecs().singleton<EventQueue<HpEvent>>().push(shieldEvent);
        }
        if (health.shield <= Fixed{})
        {
            health.shield = {};
            BuffContext ctx;
            ctx.target = entity;
            buff::rules::fire(world, entity, conf::battle::TriggerPoint::ShieldClean, ctx);
        }
    }
    if (world.ecs().has<StatsComponent>(entity))
        health.maxHp = world.ecs().get<StatsComponent>(entity).maxHp();
    const Fixed before = health.hp;
    Fixed floor{};
    if (world.ecs().has<StatsComponent>(entity))
        floor = std::max(Fixed{}, world.ecs().get<StatsComponent>(entity).finalStat(conf::battle::BuffStat::HpLock));
    Fixed hi = health.maxHp;
    if (hi < floor)
        hi = floor;
    health.hp = std::clamp(before + delta, floor, hi);
    const Fixed applied = health.hp - before;
    if (applied != Fixed{})
    {
        HpEvent hpEvent;
        hpEvent.entity = entity;
        hpEvent.delta  = applied;
        hpEvent.cause  = cause;
        hpEvent.source = source;
        world.ecs().singleton<EventQueue<HpEvent>>().push(hpEvent);
    }
    if (health.hp <= Fixed{} && !health.dead)
    {
        BuffContext ctx;
        ctx.target = entity;
        buff::rules::fire(world, entity, conf::battle::TriggerPoint::BeforeDeath, ctx);
    }
    auto& after = world.ecs().get<HealthComponent>(entity);
    if (after.hp <= Fixed{} && after.maxHp > Fixed{} && !after.dead)
    {
        after.dead = true;
        DeathRequest request;
        request.entity = entity;
        request.killer = source;
        request.effect = effect;
        world.ecs().singleton<EventQueue<DeathRequest>>().push(request);
    }
    else if (!after.dead && after.hp != before)
    {
        BuffContext ctx;
        ctx.target = entity;
        buff::rules::fire(world, entity, conf::battle::TriggerPoint::HpChange, ctx);
    }
}

// 到期停表与直接判死共用入口；已有死亡请求由正常生命周期继续消费。
void expireSummon(World& world, Entity entity)
{
    auto& summon = world.ecs().get<SummonComponent>(entity);
    if (summon.remainingMs != Fixed{})
        return;
    summon.remainingMs = "-1"_fx;
    auto& health = world.ecs().get<HealthComponent>(entity);
    health.hp = {};
    if (health.dead)
        return;
    health.dead = true;
    DeathRequest request;
    request.entity = entity;
    world.ecs().singleton<EventQueue<DeathRequest>>().push(request);
}

// 负值哨兵保留到死亡体回收，供 FSM 与生命周期区分普通战斗死亡。
bool isExpiredTimedSummon(const World& world, Entity entity)
{
    const auto* summon = world.ecs().tryGet<SummonComponent>(entity);
    return summon && summon->remainingMs < Fixed{};
}

// 已打上死亡标记，或生命耗尽且具备有效上限。
bool isDead(const HealthComponent& health)
{
    return health.dead || health.isDead();
}
}  // namespace mugen::sim::health::rules
