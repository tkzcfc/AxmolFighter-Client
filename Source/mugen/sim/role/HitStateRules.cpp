#include "mugen/sim/role/HitStateRules.h"
#include "mugen/sim/anim/AnimComponents.h"
#include "mugen/sim/motion/MotionComponents.h"
#include "mugen/sim/role/RoleComponents.h"

namespace mugen::sim::hitstate::rules
{
// 动画与落地完成先后不限；转移及入场动作由状态机执行。
bool advanceHitDown(RoleStateComponent& state, HitStateComponent& hit, const MotionStateComponent& motion,
                    const DisplacementComponent& disp, Fixed dtMs)
{
    if (motion.completedThisFrame || motion.completedLoops > 0)
        hit.animationEnd = true;
    if (disp.lie)
        hit.displacementEnd = true;
    if (hit.animationEnd && hit.displacementEnd)
        return true;
    state.stateMs += dtMs;
    return false;
}
}  // namespace mugen::sim::hitstate::rules
