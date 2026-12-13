#pragma once
#include "mugen/core/math/Fixed.h"

namespace mugen::sim
{
// 导出战斗摘要时可固定抽样值，避免推进世界随机序列。策略由驱动持有，不进入快照和哈希。
struct DrawPolicy
{
    // 暴击抽样：101 永不暴击，0 必暴击。
    Fixed crit = Fixed::fromInt(101);
    // 伤害浮动抽样：50 对应浮动系数 1.00。
    Fixed damageFloat = Fixed::fromInt(50);
    // 属性闪避抽样：100 永不属性闪避。
    Fixed dodge = Fixed::fromInt(100);
    // Buff、技能 AI、能力等概率类抽样：0 总是通过。
    Fixed probability = Fixed::fromInt(0);
};
}  // namespace mugen::sim
