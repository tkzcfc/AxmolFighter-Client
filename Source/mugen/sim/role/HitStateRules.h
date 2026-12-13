#pragma once
#include "mugen/core/math/Fixed.h"
#include "mugen/sim/role/RoleState.h"

namespace mugen::conf::battle
{
struct RoleDef;
}

namespace mugen::sim
{
struct RoleStateComponent;
struct HitStateComponent;
struct MotionStateComponent;
struct DisplacementComponent;

namespace hitstate::rules
{
// 追击可能占用动作结束帧，后续帧仍可从已播放圈数判断完成。
bool motionCompleted(const MotionStateComponent& motion);
// 只有配置了正浮空值的角色才会触发耗尽保护。
bool rigidityExhausted(const HitStateComponent& hit, const conf::battle::RoleDef* role);
// 英雄在攻击、待机或走跑时触发保护，直接转入下落。
bool protectionForcesFall(EntityRoleType roleType, const HitStateComponent& hit, RoleStateId state);
// 下落动作和落地都完成时返回 true，等待期间才累计状态毫秒数。
bool advanceHitDown(RoleStateComponent& state, HitStateComponent& hit, const MotionStateComponent& motion,
                    const DisplacementComponent& disp, Fixed dtMs);
}  // namespace hitstate::rules
}  // namespace mugen::sim
