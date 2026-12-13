#pragma once
// 施法查询只读战斗状态，准备与提交负责消耗资源和触发事件。
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/battle/AiDef.h"

namespace mugen::sim::skill::rules
{
// 指令未命中时的按键条目，含跑动普攻和冲刺续段。
std::optional<SkillEntryKey> resolvePlayerKeyEntry(const World& world, Entity entity, InputKey key);
// 仅取指定目标的空间条件，不使用 AI 意图、冷却、次数或概率。
bool skillAiInRange(const conf::battle::SkillAiDef& row, const FixedVec3& delta, Fixed tolerance);
// 只提取必需的横向条件，纵深尚未对齐时也能查询追击上限。
std::optional<Fixed> skillAiMaxGap(const conf::battle::SkillAiDef& row, Fixed tolerance);
}  // namespace mugen::sim::skill::rules
