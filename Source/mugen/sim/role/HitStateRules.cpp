#include "mugen/sim/role/HitStateRules.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/sim/anim/AnimComponents.h"
#include "mugen/sim/motion/MotionComponents.h"
#include "mugen/sim/role/RoleComponents.h"

namespace mugen::sim::hitstate::rules
{
// 完成标记仅持续一帧，播放圈数可跨帧保留。
bool motionCompleted(const MotionStateComponent& motion)
{
    return motion.completedThisFrame || motion.completedLoops > 0;
}

// 浮空值恰好降到零也会触发保护。
bool rigidityExhausted(const HitStateComponent& hit, const conf::battle::RoleDef* role)
{
    return role && hit.rigidity <= Fixed{} && Fixed::fromInt(role->rigidity) > Fixed{};
}

// 受击中的保护由受击阶段自行处理，其他移动状态也不强制下落。
bool protectionForcesFall(EntityRoleType roleType, const HitStateComponent& hit, RoleStateId state)
{
    return roleType == EntityRoleType::kHero && hit.hitProtectExecuted &&
           (state == RoleStateId::Attack || state == RoleStateId::Idle || state == RoleStateId::Walk || state == RoleStateId::Run);
}

// 动作完成和落地可分帧到达，状态机在追击处理后才检查两者。
bool advanceHitDown(RoleStateComponent& state, HitStateComponent& hit, const MotionStateComponent& motion,
                    const DisplacementComponent& disp, Fixed dtMs)
{
    if (motionCompleted(motion))
        hit.animationEnd = true;
    if (disp.lie)
        hit.displacementEnd = true;
    if (hit.animationEnd && hit.displacementEnd)
        return true;
    state.stateMs += dtMs;
    return false;
}
}  // namespace mugen::sim::hitstate::rules
