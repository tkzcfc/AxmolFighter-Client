#include "mugen/sim/combat/DamageRules.h"
#include "mugen/sim/World.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/ReflectedConfig.h"
#include <algorithm>

namespace mugen::sim::combat::rules
{
// 召唤物的标准伤害递归取最终主人，其它角色按自身类型计算。
Fixed standardHurt(const World& world, Entity attacker)
{
    const auto& ecs      = world.ecs();
    const auto* identity = ecs.tryGet<IdentityComponent>(attacker);
    if (!identity)
        return {};

    if (identity->roleType == static_cast<int32_t>(mugen::EntityRoleType::kSummon))
    {
        // 自身归属的召唤物没有标准伤害；失效主人由递归查询返回零。
        if (identity->rootOwner == attacker)
            return {};
        return standardHurt(world, identity->rootOwner);
    }

    const auto* stats = ecs.tryGet<StatsComponent>(attacker);
    if (!stats)
        return {};
    const bool hero     = identity->roleType == static_cast<int32_t>(mugen::EntityRoleType::kHero);
    const int32_t level = hero ? identity->level : std::max(1, identity->level / 10);
    const auto* row     = conf::Config::instance().find<conf::SkillHurtConfig>(level);
    if (!row)
        return {};
    const auto stat = hero ? StatId::Atk : StatId::BaseDamage;
    return stats->value(static_cast<int32_t>(stat)) + Fixed::fromInt(hero ? row->hurt : row->monsterHurt);
}
}  // namespace mugen::sim::combat::rules
