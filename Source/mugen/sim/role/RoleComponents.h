#pragma once
#include "mugen/sim/role/RoleState.h"
#include "mugen/core/ecs/Entity.h"
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/math/FixedVec3.h"
#include <optional>
#include <vector>

namespace mugen::sim
{
// 角色行为、状态计时和待处理请求。换房时单独重置。
struct RoleStateComponent
{
    // 当前状态。
    RoleStateId state = RoleStateId::Idle;
    // 本次推进前采样的状态，用于识别移动过渡帧。
    RoleStateId prev = RoleStateId::Idle;
    // 进入当前状态后累计的毫秒。
    Fixed stateMs;
    // 已请求死亡，受击族等待各自的死亡出口。
    bool deathRequested = false;
    // 进入死亡后才可消费的复活请求。
    bool reviveRequested = false;
    // 本次死亡是否已宣告。
    bool deathAnnounced = false;
    // 本次死亡记录的击杀者。
    Entity deathKiller;
    // 木偶同步指定的目标状态。
    RoleStateId puppetState = RoleStateId::Idle;
    // 木偶同步请求尚未处理。
    bool puppetRequested = false;
    // 连续移动秒数（只计跑）。
    Fixed movedSec;
    // 连续站立秒数。
    Fixed standingSec;
    // 死亡演出是否已完成。
    bool deathCompleted = false;
    // 挤开曲线标识保留到动作退出，-1 表示无挤开。
    int32_t jostleDisplacementId = -1;
    MG_REFLECT(RoleStateComponent, state, prev, stateMs, deathRequested, reviveRequested, deathAnnounced,
               deathKiller, puppetState, puppetRequested, movedSec, standingSec, deathCompleted,
               jostleDisplacementId)
};
// 限时狂暴到期后只触发一次配置中的 Buff 列表。
struct TimeRageComponent
{
    // 距离狂暴触发剩余的秒数。
    Fixed remainingSec;
    // 到期时按配置顺序准入的 Buff。
    std::vector<int32_t> buffIds;
    // 是否已经完成一次触发。
    bool triggered = false;
    MG_REFLECT(TimeRageComponent, remainingSec, buffIds, triggered)
};
// 当前受击与待处理追击分开保存，死亡动作也使用完成标记。
struct HitStateComponent
{
    // 剩余浮空值。
    Fixed rigidity;
    // 浮空值耗尽后每次受击增加的下落速度系数。
    Fixed weight;
    // 浮空值耗尽后按受击次数缩短硬直的系数。
    Fixed fatigue;
    // 首次受击从一次算起，浮空值耗尽后追击递增。
    int32_t hitCounts = 1;
    // 硬直时长（毫秒），满足保护条件时每次比较都会扣除疲劳。
    Fixed stiffTime;
    // 待处理的受击配置标识，零表示无请求。
    int32_t pendingHitDefId = 0;
    // 待处理的击退、击倒或击飞类型。
    int32_t pendingHitType = -1;
    // 按角色覆盖规则选出的首次受击位移。
    int32_t pendingDisplacementId = -1;
    // 命中时确定的受击者朝向。
    int32_t pendingTowardX = 1;
    // 当前受击配置标识。
    int32_t hitDefId = 0;
    // 0 击退，1 击倒，2 击飞，-1 无受击。
    int32_t hitType = -1;
    // 当前受击或死亡位移标识，-1 表示无位移。
    int32_t displacementId = -1;
    // 当前阶段已收到动作完成标记。
    bool animationEnd = false;
    // 当前阶段的位移结束条件已满足。
    bool displacementEnd = false;
    // 受击或倒地硬直累计时间（毫秒）。
    Fixed hitTimeMs;
    // 当前受击采用的朝向。
    int32_t towardX = 1;
    // 已切换受击或死亡状态，解冻首帧补做动作和位移。
    bool enterPending = false;
    // 是否已执行受击保护。
    bool hitProtectExecuted = false;
    // 受击保护的生命阈值。
    std::optional<Fixed> hitProtectHp;
    // 受击保护清理倒计时（毫秒）。
    Fixed hitProtectTime;
    // 受击特效配置标识；0 表示无。
    int32_t beHitEffectId = 0;
    MG_REFLECT(HitStateComponent, rigidity, weight, fatigue, hitCounts, stiffTime, pendingHitDefId,
               pendingHitType, pendingDisplacementId, pendingTowardX, hitDefId, hitType, displacementId,
               animationEnd, displacementEnd, hitTimeMs, towardX, enterPending, hitProtectExecuted, hitProtectHp,
               hitProtectTime, beHitEffectId)
};
}  // namespace mugen::sim
