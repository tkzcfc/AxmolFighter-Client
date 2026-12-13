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

// 禁疗拦截整次治疗，只有正治疗量才受治疗倍率影响。
bool adjustHealing(const World& world, Entity entity, Fixed& delta, HpCause cause)
{
    if (cause == HpCause::Heal && world.ecs().has<StatusFlagsComponent>(entity) &&
        world.ecs().get<StatusFlagsComponent>(entity).noHeal > 0)
        return false;
    if (delta > Fixed{} && cause == HpCause::Heal && world.ecs().has<StatsComponent>(entity))
        delta *= Fixed::fromInt(1) +
                 world.ecs().get<StatsComponent>(entity).finalStat(conf::battle::BuffStat::HealingScale);
    return true;
}

// 护盾事件用正数记录吸收量。剩余扣减留在 delta 中，仅本次耗尽护盾才触发破盾。
bool absorbShield(World& world, Entity entity, Fixed& delta, Entity source, bool ignoreShield)
{
    auto& health = world.ecs().get<HealthComponent>(entity);
    if (delta >= Fixed{} || ignoreShield || health.shield <= Fixed{})
        return false;

    const Fixed absorb = std::min(health.shield, -delta);
    health.shield -= absorb;
    delta += absorb;
    if (absorb > Fixed{})
        world.ecs().singleton<EventQueue<HpEvent>>().push({entity, absorb, HpCause::Shield, source});
    if (health.shield > Fixed{})
        return false;
    health.shield = {};
    return true;
}

// 免死回调可能再次改血，跨回调只保留本层判断所需的值。
struct HpWrite
{
    // 破盾回调结束后、本次扣减或治疗前的生命值。
    Fixed before;
    // 非机械目标生命归零且尚未判死时，先给免死效果一次机会。
    bool beforeDeath;
};

// 破盾回调可能治疗目标或扩容组件池。重取生命与属性，按当前锁血下限修正上限。
HpWrite writeHp(World& world, Entity entity, Fixed delta, HpCause cause, Entity source, bool machine)
{
    auto& health = world.ecs().get<HealthComponent>(entity);
    if (world.ecs().has<StatsComponent>(entity))
        health.maxHp = world.ecs().get<StatsComponent>(entity).maxHp();
    const Fixed before = health.hp;
    Fixed floor{};
    if (world.ecs().has<StatsComponent>(entity))
        floor = std::max(Fixed{}, world.ecs().get<StatsComponent>(entity).finalStat(conf::battle::BuffStat::HpLock));
    const Fixed hi = std::max(health.maxHp, floor);
    const Fixed next = std::clamp(before + delta, floor, hi);
    const Fixed applied = next - before;
    if (applied != Fixed{})
    {
        health.prevHp = before;
        health.hp = next;
        world.ecs().singleton<EventQueue<HpEvent>>().push({entity, applied, cause, source});
    }
    // 即使本次没有实际增减，生命已归零的目标仍可能需要判死。
    return {before, !machine && health.hp <= Fixed{} && !health.dead};
}

// 免死回调后重新判死，返回是否通知存活目标。只比较本层基线，保留内层最后一次写入的 prevHp。
bool settleHpChange(World& world, Entity entity, Entity source, Entity effect, bool machine, Fixed before)
{
    auto& after = world.ecs().get<HealthComponent>(entity);
    if (!machine && after.hp <= Fixed{} && after.maxHp > Fixed{} && !after.dead)
    {
        after.dead = true;
        world.ecs().singleton<EventQueue<DeathRequest>>().push({entity, source, effect});
        return false;
    }
    return !after.dead && after.hp != before;
}

// 每个生命触发点都使用独立的目标上下文，允许回调同步嵌套改血。
void fireHealthTrigger(World& world, Entity entity, conf::battle::TriggerPoint point)
{
    BuffContext ctx;
    ctx.target = entity;
    buff::rules::fire(world, entity, point, ctx);
}
}  // namespace

// 破盾与免死都是同步回调。机械身份在破盾之后确定，免死判定和最终判死共用这次取值。
void applyDelta(World& world, Entity entity, Fixed delta, HpCause cause, Entity source, Entity effect, bool ignoreShield)
{
    if (!permitsReduction(world, entity, delta, cause, source, effect))
        return;
    if (!adjustHealing(world, entity, delta, cause))
        return;
    if (absorbShield(world, entity, delta, source, ignoreShield))
        fireHealthTrigger(world, entity, conf::battle::TriggerPoint::ShieldClean);

    const bool machine = world.ecs().get<IdentityComponent>(entity).roleType == EntityRoleType::kMachine;
    const HpWrite write = writeHp(world, entity, delta, cause, source, machine);
    if (write.beforeDeath)
        fireHealthTrigger(world, entity, conf::battle::TriggerPoint::BeforeDeath);
    const bool hpChanged = settleHpChange(world, entity, source, effect, machine, write.before);
    if (hpChanged)
        fireHealthTrigger(world, entity, conf::battle::TriggerPoint::HpChange);
}

// 机械单位只消耗正的受击次数；本次耗尽时记录唯一的归属死亡请求。
bool applyMachineHit(World& world, Entity entity, Entity source, Entity effect)
{
    if (world.ecs().get<IdentityComponent>(entity).roleType != EntityRoleType::kMachine)
        return false;
    auto& health = world.ecs().get<HealthComponent>(entity);
    if (health.dead || health.machineHitsRemaining <= 0)
        return false;
    --health.machineHitsRemaining;
    if (health.machineHitsRemaining != 0)
        return false;
    health.dead = true;
    world.ecs().singleton<EventQueue<DeathRequest>>().push({entity, source, effect});
    return true;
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

// 死亡标记是唯一死亡事实，生命值只表示资源。
bool isDead(const HealthComponent& health)
{
    return health.dead;
}
}  // namespace mugen::sim::health::rules
