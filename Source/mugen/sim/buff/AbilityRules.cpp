#include "mugen/sim/buff/AbilityRules.h"
#include "mugen/sim/buff/BuffInternal.h"
#include <algorithm>

namespace mugen::sim::buff::rules
{
// 空身份不参与能力交付；其余身份沿用请求入口的校验顺序。
bool validRootCreator(World& world, AbilityRef creator)
{
    const bool abilityRoot = creator.holder.value != 0 || creator.serial != 0;
    if (abilityRoot && (creator.serial == 0 || !detail::findAbility(world, creator.holder, creator.serial) ||
                        world.ecs().has<DespawningComponent>(creator.holder)))
        return false;
    return true;
}

// 此前均为无回调装配，已验证的创建者仍是原序号；非活动本身不取消交付。
void registerRoot(World& world, AbilityRef creator, Entity entity)
{
    if (creator.holder.value != 0 || creator.serial != 0)
        detail::findAbility(world, creator.holder, creator.serial)->rootEffects.push_back(entity);
}

// 历史保留原有世代身份，查询不清理失效根，也不要求能力活动。
bool continueRootBirth(World& world, Entity entity, AbilityRef creator)
{
    if (!world.ecs().alive(entity) || world.ecs().has<DespawningComponent>(entity))
        return false;
    if (creator.holder.value == 0 && creator.serial == 0)
        return true;
    if (world.ecs().has<DespawningComponent>(creator.holder))
        return false;
    const auto* ability = detail::findAbility(world, creator.holder, creator.serial);
    return ability && std::find(ability->rootEffects.begin(), ability->rootEffects.end(), entity) !=
                          ability->rootEffects.end();
}
}  // namespace mugen::sim::buff::rules
