#include "mugen/sim/combat/ContactRules.h"
#include "mugen/sim/combat/CombatRules.h"
#include "mugen/sim/World.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"

namespace mugen::sim::combat::rules
{
// 先检查特效、目标和特效主人能否参与，再按主人阵营与目标类型确定接触路线。
bool routeContact(World& world, const ContactEvent& contact, HitContext& ctx)
{
    const Entity effect = contact.a;
    const Entity target = contact.b;
    auto& ecs           = world.ecs();
    if (!ecs.alive(effect) || ecs.has<DespawningComponent>(effect) || ecs.has<InactiveComponent>(effect) ||
        !ecs.has<EffectInfoComponent>(effect))
        return false;
    if (!ecs.alive(target) || ecs.has<DespawningComponent>(target) || ecs.has<InactiveComponent>(target) ||
        !ecs.has<HealthComponent>(target))
        return false;
    const auto& effectInfo = ecs.get<EffectInfoComponent>(effect);
    const auto* effectRow  = conf::Config::instance().find<conf::battle::EffectDef>(effectInfo.configId);
    if (!effectRow)
        return false;
    const auto* hitRow = effectRow->hitId > 0
                             ? conf::Config::instance().find<conf::battle::HitDef>(effectRow->hitId)
                             : nullptr;
    if (!ecs.alive(effectInfo.owner) || ecs.has<DespawningComponent>(effectInfo.owner) ||
        ecs.has<InactiveComponent>(effectInfo.owner) || !ecs.has<StatsComponent>(effectInfo.owner))
        return false;
    const auto& ownerIdentity  = ecs.get<IdentityComponent>(effectInfo.owner);
    const auto& targetIdentity = ecs.get<IdentityComponent>(target);
    if (targetIdentity.kind != SpawnKind::Role)
        return false;
    const bool hostile = hasAll(ownerIdentity.hostileMask, targetIdentity.camp);
    const bool friendly = ownerIdentity.camp == targetIdentity.camp;
    const auto hitTarget = static_cast<conf::battle::EffectHitTarget>(effectRow->hitTarget);
    if (hitTarget != conf::battle::EffectHitTarget::All && hitTarget != conf::battle::EffectHitTarget::Enemy &&
        hitTarget != conf::battle::EffectHitTarget::Ally && hitTarget != conf::battle::EffectHitTarget::AllyHit)
        return false;
    if (hitTarget == conf::battle::EffectHitTarget::Enemy && !hostile)
        return false;
    if ((hitTarget == conf::battle::EffectHitTarget::Ally || hitTarget == conf::battle::EffectHitTarget::AllyHit) &&
        !friendly)
        return false;
    if (hitTarget == conf::battle::EffectHitTarget::All && !hostile && !friendly)
        return false;

    // 缺少命中行仍可施加接触 Buff。伤害结算另行检查命中许可。
    ctx.contact     = contact;
    ctx.effect      = effect;
    ctx.target      = target;
    ctx.attacker    = effectInfo.owner;
    ctx.effectId    = effectInfo.configId;
    ctx.skillId     = effectInfo.skillId;
    ctx.baseSkillId = effectInfo.baseSkillId;
    ctx.slot        = effectInfo.slot;
    ctx.friendly    = friendly;
    ctx.hit         = hitRow;
    ctx.effectRow   = effectRow;
    return true;
}
}  // namespace mugen::sim::combat::rules
