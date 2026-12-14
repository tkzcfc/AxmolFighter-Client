#pragma once
#include "mugen/sim/ai/AiRules.h"
#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/Fixed.h"
#include "mugen/core/math/FixedVec3.h"
#include "mugen/core/reflect/Reflect.h"
#include <array>
#include <vector>

namespace mugen::sim
{
// 按首次受击顺序保存一个攻击者的仇恨。
struct AiThreat
{
    Entity source;  // 攻击者句柄。
    Fixed damage;   // 累计伤害。
    MG_REFLECT(AiThreat, source, damage)
};
// 单个怪物跨帧保留的决策状态。
struct AiBrainComponent
{
    // 已按难度解析的 AiDef 配置 id。
    int32_t aiId = 0;
    // 进入警戒后不再清除。
    bool alerted = false;
    // 上次启动的规则动作。
    ai::AiAction lastAction = ai::AiAction::Idle;
    // 按根分支顺序保存剩余冷却；所有槽位都参与快照和哈希。
    std::array<Fixed, conf::battle::kMaxAiBranches> ruleCooldownMs{};
    // 各自动施放槽位的剩余间隔，单位为毫秒。
    std::vector<Fixed> skillIntervalMs;
    // 换目标累计毫秒，有效嘲讽期间暂停。
    Fixed changeTargetMs;
    // 稳定顺序的仇恨记录。
    std::vector<AiThreat> threat;
    // 正在执行移动的根分支下标；-1 表示没有移动在跑。
    static_assert(conf::battle::kMaxAiBranches - 1 <= INT8_MAX);
    int8_t movingRule = -1;
    // 当前移动目标点（追击/巡逻/游走），延续移动时据此续写意图。
    FixedVec3 moveGoal;
    // 到达或目标点不可通行时进入停留阶段。
    bool moveComplete = false;
    // 已停留毫秒数，包含到达当帧。
    Fixed moveWaitMs;
    // 本次移动启动时确定的停留时限，单位为毫秒。
    Fixed moveDelayMs;
    // 当前选定的敌对目标；哨兵为自身。
    Entity target;
    // 关闭后暂停本角色的决策和计时。
    bool enabled = true;
    MG_REFLECT(AiBrainComponent, aiId, alerted, lastAction, ruleCooldownMs, skillIntervalMs, changeTargetMs,
               threat, movingRule, moveGoal, moveComplete, moveWaitMs, moveDelayMs, target, enabled)
};
}  // namespace mugen::sim
