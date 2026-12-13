#pragma once
#include "mugen/sim/World.h"
#include "mugen/sim/role/RoleState.h"

namespace mugen::sim
{
namespace role::rules
{
// 走跑从待机开始，移动中只有明确的停止意图才会回到待机。
RoleStateId locomotionState(RoleStateId current, MoveMode mode);
// 战斗状态转换依次触发退出、进入回调和状态事件。换房重置单独处理。
void transition(World& world, Entity entity, RoleStateComponent& state, RoleStateId to);
// 从头循环播放待机动作。
void playIdle(MotionStateComponent& motion);
// 攻击结束时，续跑请求和当前跑动意图同时成立才恢复跑动。
void exitAttack(World& world, Entity entity, RoleStateComponent& state, SkillCastComponent& cast,
                MotionStateComponent& motion, const IntentComponent& intent);
}  // namespace role::rules
}  // namespace mugen::sim
