#pragma once

#include "mugen/core/math/Fixed.h"
#include "mugen/core/ecs/Entity.h"
#include "mugen/conf/battle/AiTreeDef.h"
#include <cstdint>
#include <span>

namespace mugen
{
namespace conf::battle
{
struct RoleDef;
}

namespace sim
{
class World;

namespace ai
{
using AiAction = conf::battle::AiAction;

// 同次决策的条件采样，进入警戒后局部刷新目标判断。
struct AiFacts
{
    bool alerted = false;            // 决策警戒已打开。
    bool provoked = false;           // 受击、仇恨或嘲讽仍然有效。
    bool hasTarget = false;          // 目标有位置且不是自身。
    bool targetInSight = false;      // 索敌范围内能看到目标或候选者。
    bool targetOutsideChase = false; // 当前目标不在追击范围内。
    bool skillReady = false;         // 至少一个自动施放间隔已经到点，或连段技能仍在等待续接。
    AiAction lastAction = AiAction::Idle; // 上一次已经结束的动作；正在跑的移动不算。
    int32_t hpPercent = 0;                // 当前生命占上限的百分比，向零截断。
    int8_t movingRule = -1;               // 正在执行的移动规则下标；-1 表示没有移动在跑。
    bool inAttack = false;                // 角色正处于攻击状态。
};

// 只计算原始条件，取反由行为树统一处理。
bool evaluateCondition(World& world, const AiFacts& facts, const conf::battle::AiNodeDef& node);

namespace rules
{
// 按难度解析角色 AI 配置标识，列表为空时返回零。
int32_t resolveAiId(const conf::battle::RoleDef& role, int32_t aiDifficulty);
// 把每个根分支的剩余冷却减去一帧时长，不会减到零以下。
void tickRuleCooldowns(std::span<Fixed> ruleCooldownMs, Fixed dtMs);
// 单角色决策，攻击中只尝试续招，未成功时仍可续行原移动。
void updateAgent(World& world, Entity entity);
// 准备成功后才面向目标并重置实际选中普通槽的同优先级间隔；失败候选不能重置间隔。
void completeCastSelection(World& world, Entity entity, int32_t skillIndex);
// 记录命中伤害（供 Combat 调用，不写非 AI 组件）。
void addThreat(World& world, Entity entity, Entity source, Fixed damage);
// 首次决策前按难度装配怪物技能簿与大脑，难度从 1 起算，越界取最后一项。
void ensureBrain(World& world, Entity entity, int32_t aiDifficulty = 1);
}  // namespace rules
}  // namespace ai
}  // namespace sim
}  // namespace mugen
