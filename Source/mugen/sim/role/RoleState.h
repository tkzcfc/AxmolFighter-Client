#pragma once
#include "mugen/conf/GameDef.h"

namespace mugen::sim
{
// 角色同一时刻只处于一种行为状态。
enum class RoleStateId : uint8_t
{
    Idle = 0,
    Walk,
    Run,
    Patrol,
    Chase,
    Alert,
    Finding,
    Jostled,
    Attack,
    Hit,
    HitSwitch,
    HitUp,
    HitDown,
    HitFloor,
    GetUp,
    Wake,
    Death,
    Revive,
    Puppet
};
namespace role
{
// 条件判定和摘要共用状态位。移动、攻击和受击也带有待机位。
inline EntityRoleStatus statusBits(RoleStateId state)
{
    using S = RoleStateId;
    using B = EntityRoleStatus;
    switch (state)
    {
    case S::Idle:
        return B::Idle;
    case S::Walk:
        return B::Walk | B::Idle;
    case S::Run:
        return B::Run | B::Idle;
    case S::Patrol:
        return B::Patrol | B::Idle;
    case S::Chase:
        return B::Chase | B::Idle;
    case S::Alert:
        return B::Alert | B::Idle;
    case S::Finding:
        return B::Finding | B::Idle;
    case S::Jostled:
        return B::Jostled | B::Idle;
    case S::Attack:
        return B::Attack | B::Idle;
    case S::Hit:
        return B::Hit | B::Idle;
    case S::HitSwitch:
        return B::HitSwitch | B::Idle;
    case S::HitUp:
        return B::HitUp | B::Idle;
    case S::HitDown:
        return B::HitDown | B::Idle;
    case S::HitFloor:
        return B::HitFloor | B::Idle;
    case S::GetUp:
        return B::GetUp | B::Idle;
    case S::Wake:
        return B::Wake | B::Idle;
    case S::Death:
        return B::Death;
    case S::Revive:
        return B::Revive;
    case S::Puppet:
        return B::Controlled;
    }
    return B::Idle;
}
// 仅接受完整匹配的状态位组合，未匹配时返回待机。
inline RoleStateId stateFromStatus(EntityRoleStatus status)
{
    for (uint8_t index = 0; index <= static_cast<uint8_t>(RoleStateId::Puppet); ++index)
    {
        const auto state = static_cast<RoleStateId>(index);
        if (statusBits(state) == status)
            return state;
    }
    return RoleStateId::Idle;
}
// 动作资源中跑动使用 walk，行走和挤开使用 running。
inline const char* motionName(RoleStateId state)
{
    switch (state)
    {
    case RoleStateId::Run:
        return "walk";
    case RoleStateId::Walk:
    case RoleStateId::Jostled:
        return "running";
    case RoleStateId::Idle:
    case RoleStateId::Wake:
    case RoleStateId::Revive:
        return "stand";
    case RoleStateId::Patrol:
    case RoleStateId::Chase:
    case RoleStateId::Alert:
    case RoleStateId::Finding:
        return "running";
    case RoleStateId::Death:
        return "death";
    case RoleStateId::GetUp:
        return "getup";
    case RoleStateId::HitFloor:
        return "toground";
    case RoleStateId::HitDown:
        return "flydown";
    case RoleStateId::HitUp:
        return "flyup";
    case RoleStateId::HitSwitch:
        return "hitswitch";
    case RoleStateId::Hit:
        return "hit";
    case RoleStateId::Attack:
    case RoleStateId::Puppet:
    default:
        return "stand";
    }
}
// 受击族包含起身和醒来，死亡请求由各阶段自行处理。
inline bool isHitState(RoleStateId state)
{
    switch (state)
    {
    case RoleStateId::Hit:
    case RoleStateId::HitSwitch:
    case RoleStateId::HitUp:
    case RoleStateId::HitDown:
    case RoleStateId::HitFloor:
    case RoleStateId::GetUp:
    case RoleStateId::Wake:
        return true;
    default:
        return false;
    }
}
// 起身和醒来期间不能靠施法挣脱。
inline bool isCanBreak(RoleStateId state)
{
    switch (state)
    {
    case RoleStateId::Hit:
    case RoleStateId::HitSwitch:
    case RoleStateId::HitUp:
    case RoleStateId::HitDown:
    case RoleStateId::HitFloor:
        return true;
    default:
        return false;
    }
}
// 起身仍算受击，醒来已不算受击。
inline bool isTobeHit(RoleStateId state)
{
    return isCanBreak(state) || state == RoleStateId::GetUp;
}
// 走跑和 AI 自主移动共用移动控制，挤开由位移曲线驱动。
inline bool isMoveState(RoleStateId state)
{
    switch (state)
    {
    case RoleStateId::Patrol:
    case RoleStateId::Chase:
    case RoleStateId::Alert:
    case RoleStateId::Run:
    case RoleStateId::Walk:
    case RoleStateId::Finding:
        return true;
    default:
        return false;
    }
}
}  // namespace role
}  // namespace mugen::sim
