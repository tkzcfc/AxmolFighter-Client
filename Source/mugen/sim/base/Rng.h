#pragma once
#include "mugen/core/math/Fixed.h"
#include <cstdint>

namespace mugen::sim
{
class World;
namespace rng
{
// 各种抽样共用世界随机序列，实际消耗顺序取决于命中判定和同步触发路径。
enum class DrawKind : uint8_t
{
    // 属性闪避，返回 0–100。
    Dodge = 0,
    // 暴击。
    Crit,
    // 计算伤害时紧接暴击抽样的伤害浮动。
    DamageFloat,
    // Buff 准入概率。
    BuffProbability,
    // 技能 AI 概率。
    SkillAiProb,
    // 能力触发概率。
    AbilityProb,
    // 加权分支选择。
    Choice,
    // AI 重选目标。
    AiTarget,
    // AI 游走偏移。
    AiWander,
    // AI 规则概率。
    AiChance
};
// 百分比抽样取整数 0–100，含两端。指定 DrawPolicy 时直接用覆盖值，不消耗 RngState。
Fixed draw(World& world, DrawKind kind);
// 整数均匀抽样 [min,max]；DrawPolicy 存在时固定取 min（对应摘要 choice=first）。
int32_t drawN(World& world, DrawKind kind, int32_t min, int32_t max);
// 定点抽样区间为 [min,max)，上下界相等或指定 DrawPolicy 时直接取 min。
Fixed drawF(World& world, DrawKind kind, Fixed min, Fixed max);
}  // namespace rng
}  // namespace mugen::sim
