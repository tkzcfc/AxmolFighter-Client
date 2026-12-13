#pragma once
#include "mugen/core/math/Fixed.h"

namespace mugen::sim
{
struct RoleStateComponent;
struct HitStateComponent;
struct MotionStateComponent;
struct DisplacementComponent;

namespace hitstate::rules
{
// 锁存下落完成条件；可转倒地时返回 true，否则累计状态计时。
bool advanceHitDown(RoleStateComponent& state, HitStateComponent& hit, const MotionStateComponent& motion,
                    const DisplacementComponent& disp, Fixed dtMs);
}  // namespace hitstate::rules
}  // namespace mugen::sim
