#pragma once

#include "mugen/core/reflect/Reflect.h"
#include "mugen/conf/SkillLeafId.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mugen::conf::battle
{
// 一条指令最多的步数（含结尾键）。
inline constexpr size_t kMaxCommandSteps = 8;

// 指令步骤种类。
enum class CommandStepKind : uint8_t
{
    Direction = 0,  // 方向步骤。
    Key       = 1,  // 按键步骤。
};

// 指令中的方向，横向相对角色朝向（← 编译为 Back，→ 编译为 Forward）；纵向为屏幕绝对方向。
enum class CommandDirection : uint8_t
{
    Up          = 0,  // ↑
    Down        = 1,  // ↓
    Back        = 2,  // ←（相对朝向）
    Forward     = 3,  // →（相对朝向）
    UpBack      = 4,  // ↖
    UpForward   = 5,  // ↗
    DownBack    = 6,  // ↙
    DownForward = 7,  // ↘
};

// 指令中可出现的按键。
enum class CommandKey : uint8_t
{
    Attack = 0,  // <Attack>
    Jump   = 1,  // <Jump>
    Skill  = 2,  // <Skill>
};

// 指令的一步：方向或按键。
struct CommandStep
{
    // 步骤种类。
    CommandStepKind kind = CommandStepKind::Direction;
    // 方向（kind 为 Direction 时有效）。
    CommandDirection direction = CommandDirection::Up;
    // 按键（kind 为 Key 时有效）。
    CommandKey key = CommandKey::Skill;

    bool operator==(const CommandStep&) const = default;
    MG_REFLECT(CommandStep, kind, direction, key)
};

// 由 skill_leaf.command 编译出的指令；每个写了指令的叶子一行。
struct CommandDef
{
    // 叶子 id（skill_leaf.id），即表键。
    SkillLeafId id = SkillLeafId::None;
    // 叶子关联的技能 id。
    int32_t skillId = 0;
    // 指令步骤，最后一步必为按键。
    std::vector<CommandStep> steps;
    // 指令优先级（skill_leaf.commandPriority）。
    int32_t priority = 0;

    MG_REFLECT(CommandDef, id, skillId, steps, priority)
};
}  // namespace mugen::conf::battle
