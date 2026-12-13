// [4.4] HitReactionSystem
// 读：角色活动与房间阻塞状态、受击阶段、剩余浮空值和角色配置
// 写：DisplacementComponent.noFloorBounce
// 消费：—
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/RoleDef.h"

namespace mugen::sim
{
// 只有浮空、下落或倒地期间耗尽配置的正浮空值才禁止反弹，离开这些状态即恢复。
void runHitReaction(World& world)
{
    world.ecs().each<RoleStateComponent, HitStateComponent, DisplacementComponent, IdentityComponent>(
        [&](Entity entity, const RoleStateComponent& state, const HitStateComponent& hit, DisplacementComponent& disp,
            const IdentityComponent& identity) {
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            if (room::rules::roleUpdatesBlocked(world, entity))
                return;
            const bool airborneHit = state.state == RoleStateId::HitUp || state.state == RoleStateId::HitDown ||
                                     state.state == RoleStateId::HitFloor;
            const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(identity.configId);
            disp.noFloorBounce =
                airborneHit && role && hit.rigidity <= Fixed{} && role->rigidity > 0;
        });
}
}  // namespace mugen::sim
