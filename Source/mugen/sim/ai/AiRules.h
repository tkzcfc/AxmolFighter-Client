#pragma once

#include "mugen/core/math/Fixed.h"
#include "mugen/core/ecs/Entity.h"
#include <array>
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
// 怪物条件表使用的原子判断。ChancePercent 必须是一行的最后一项。
enum class AiCondition : uint8_t
{
    Always,             // 恒真。
    Alerted,            // 决策已进入警戒。
    Provoked,           // 正在受击、持有仇恨或被嘲讽。
    HasTarget,          // 已锁定有位置的其他实体。
    TargetInSight,      // 当前目标或候选者落在索敌范围。
    TargetOutsideChase, // 当前目标落在追击范围外。
    SkillReady,         // 自动施放间隔已经结束，或连段技能仍在等待续接。
    LastActionIs,       // 上次动作等于 value 中的 AiAction。
    HpBelowPercent,     // 生命百分比严格低于 value。
    ChancePercent,      // 闭区间 [1, 100] 的随机数不超过 value。
};
// 一条规则中的单个判断。
struct AiTest
{
    AiCondition kind = AiCondition::Always; // 判断种类。
    bool negate = false;                    // 为真时取反本项结果。
    int32_t value = 0;                      // 阈值、概率或动作编号，含义由 kind 决定。
};
// 规则命中后要执行的动作。
enum class AiAction : uint8_t
{
    Idle,            // 待机。
    CastWakeSkill,   // 进入警戒时尝试的技能。
    CastIdleSkill,   // 槽位待机技能。
    CastBestSkill,   // 按优先级选择普通技能。
    Chase,           // 追击到目标近侧。
    Patrol,          // 未警戒巡逻。
    Wander,          // 警戒范围内游走。
};
// 按顺序匹配的一行条件、动作和冷却配置。
struct AiRule
{
    std::array<AiTest, 3> tests{}; // 最多三项判断，有效个数由 testCount 给出。
    uint8_t testCount = 0;         // 本行实际参与判断的项数。
    AiAction action = AiAction::Idle; // 命中后执行的动作。
    bool setsAlert = false;           // 命中后是否把警戒置为已警戒。
    int32_t cooldownMs = 0;           // 动作尝试前写入的冷却毫秒，失败也保留。
};
// 组装一行规则；未计入 testCount 的项不参与判断。
constexpr AiRule makeRule(AiTest first, AiTest second, AiTest third, uint8_t count, AiAction action,
                          bool setsAlert = false)
{
    AiRule rule;
    rule.tests     = std::array<AiTest, 3>{first, second, third};
    rule.testCount = count;
    rule.action    = action;
    rule.setsAlert = setsAlert;
    return rule;
}
// 怪物默认条件表，按优先级从高到低排列。
inline constexpr std::array<AiRule, 8> kMonsterRules = {
    makeRule({AiCondition::Alerted, true}, {AiCondition::Provoked}, {}, 2, AiAction::CastWakeSkill, true),
    makeRule({AiCondition::Alerted, true}, {AiCondition::TargetInSight}, {}, 2, AiAction::CastWakeSkill, true),
    makeRule({AiCondition::Alerted, true},
             {AiCondition::LastActionIs, false, static_cast<int32_t>(AiAction::Patrol)},
             {},
             2,
             AiAction::CastIdleSkill),
    makeRule({AiCondition::Alerted, true}, {}, {}, 1, AiAction::Patrol),
    makeRule({AiCondition::Alerted}, {AiCondition::HasTarget}, {AiCondition::SkillReady}, 3, AiAction::CastBestSkill),
    makeRule({AiCondition::Alerted}, {AiCondition::HasTarget}, {AiCondition::TargetOutsideChase}, 3, AiAction::Chase),
    makeRule({AiCondition::Alerted}, {AiCondition::HasTarget}, {}, 2, AiAction::Wander),
    makeRule({AiCondition::Always}, {}, {}, 1, AiAction::Idle),
};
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

namespace rules
{
// 按难度解析角色 AI 配置标识，列表为空时返回零。
int32_t resolveAiId(const conf::battle::RoleDef& role, int32_t aiDifficulty);
// 返回第一条命中且未在冷却的规则下标；攻击中或没有更高优先级可抢占时返回 -1。
int8_t pickRule(World& world, const AiFacts& facts, std::span<const AiRule> rules,
                std::span<const Fixed> ruleCooldownMs);
// 把每行剩余冷却减去一帧时长，不会减到零以下。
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
