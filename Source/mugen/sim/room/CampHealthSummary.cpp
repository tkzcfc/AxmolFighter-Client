#include "CampHealthSummary.h"
#include "mugen/sim/World.h"

namespace mugen::sim::room
{
// 保持创建顺序的定点加法，并在全部累加后按阵营顺序相除。
CampHealthSummary queryCampHealthSummary(const World& world)
{
    CampHealthSummary summary;
    world.ecs().each<IdentityComponent, RoleStateComponent, HealthComponent>(
        [&](Entity entity, const IdentityComponent& identity, const RoleStateComponent&, const HealthComponent& health) {
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            if (identity.roleType != EntityRoleType::kHero || !identity.playerSlot.has_value())
                return;
            const int32_t camp = static_cast<int32_t>(identity.camp);
            summary.hpSum[camp] += health.hp;
            summary.maxHpSum[camp] += health.maxHp;
        });
    for (const auto& [camp, hp] : summary.hpSum)
        summary.ratios[camp] = summary.maxHpSum[camp] > Fixed{} ? hp / summary.maxHpSum[camp] : Fixed{};
    return summary;
}
}  // namespace mugen::sim::room
