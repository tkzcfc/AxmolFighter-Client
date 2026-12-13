#include "mugen/sim/base/Rng.h"
#include "mugen/sim/World.h"

namespace mugen::sim::rng
{
namespace
{
// 百分比抽样按用途取覆盖值，技能 AI 与 Buff、能力共用概率值，怪物 AI 决策固定取零。
Fixed policyValue(const DrawPolicy& policy, DrawKind kind)
{
    switch (kind)
    {
    case DrawKind::Dodge:
        return policy.dodge;
    case DrawKind::Crit:
        return policy.crit;
    case DrawKind::DamageFloat:
        return policy.damageFloat;
    case DrawKind::BuffProbability:
    case DrawKind::SkillAiProb:
    case DrawKind::AbilityProb:
        return policy.probability;
    case DrawKind::Choice:
    case DrawKind::AiTarget:
    case DrawKind::AiWander:
    case DrawKind::AiChance:
        return {};
    }
    return {};
}
}  // namespace

// 策略存在时直接返回覆盖值；否则消耗一次本场随机数。
Fixed draw(World& world, DrawKind kind)
{
    if (const DrawPolicy* policy = world.drawPolicy())
        return policyValue(*policy, kind);
    return Fixed::fromInt(world.ecs().singleton<RngState>().random.randomN(0, 100));
}

// 整数抽样包含上界。固定策略或上下界相等时不推进随机序列。
int32_t drawN(World& world, DrawKind kind, int32_t min, int32_t max)
{
    if (world.drawPolicy())
        return min;
    return world.ecs().singleton<RngState>().random.randomN(min, max);
}

// 定点抽样在区间非空时排除上界，固定策略始终取下界。
Fixed drawF(World& world, DrawKind kind, Fixed min, Fixed max)
{
    if (world.drawPolicy())
        return min;
    return world.ecs().singleton<RngState>().random.randomF(min, max);
}
}  // namespace mugen::sim::rng
