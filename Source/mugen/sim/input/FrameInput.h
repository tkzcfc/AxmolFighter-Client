#pragma once
#include "mugen/sim/input/InputTypes.h"
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/math/FixedVec3.h"
#include "mugen/core/ecs/Entity.h"
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace mugen::sim
{
// 单帧最多补发的迟到输入步数；更旧的输入只保留最终状态。
inline constexpr uint32_t kMaxLateCarryFrames = 12;
// 一个迟到来源帧的方向与边沿，按原始帧号顺序回放。
struct InputStep
{
    // 该步结束时的方向。
    InputDirection direction = InputDirection::Neutral;
    // 该步发生的按下边沿。
    InputKeyMask pressed = InputKey::None;
    // 该步发生的松开边沿。
    InputKeyMask released = InputKey::None;
    // 步骤的网络与回放字段。
    MG_REFLECT(InputStep, direction, pressed, released)
    // 回滚比较步骤的全部字段。
    bool operator==(const InputStep&) const = default;
};
// 单个玩家槽位在一帧结束时的按键状态与本帧边沿。某槽位本帧没有输入 = 状态不变（方向、按住保持，无边沿）。
// 同帧“按下又松开”= pressed 与 released 都置位、held 不置位。
struct PlayerInput
{
    // 输入所属的玩家槽位。
    uint32_t slot = 0;
    // 本帧结束时的方向。
    InputDirection direction = InputDirection::Neutral;
    // 本帧结束时按住的键。
    InputKeyMask held = InputKey::None;
    // 本帧内发生过按下的键。
    InputKeyMask pressed = InputKey::None;
    // 本帧内发生过松开的键。
    InputKeyMask released = InputKey::None;
    // 本帧主体之前补发的有序迟到输入；不进入组件或世界快照。
    std::vector<InputStep> lateSteps;
    // 参与帧输入归档的玩家字段。
    MG_REFLECT(PlayerInput, slot, direction, held, pressed, released, lateSteps)
};
// 单边沿改变电平；双边沿按前态解释为按放或松按，电平保持不变。
constexpr InputKeyMask inputHeldAfter(InputKeyMask held, InputKeyMask pressed, InputKeyMask released)
{
    return (held | (pressed & ~released)) & ~(released & ~pressed);
}
// 步骤只能按下未按住的键或松开已按住的键；双边沿的顺序由前态唯一决定。
constexpr bool isValidInputStep(const InputStep& step, InputKeyMask previousHeld)
{
    return static_cast<uint8_t>(step.direction) <= static_cast<uint8_t>(kLastInputDirection) &&
           !hasAny(step.pressed | step.released, ~InputKey::Any) &&
           !hasAny(step.pressed & ~step.released, previousHeld) &&
           !hasAny(step.released & ~step.pressed, ~previousHeld);
}
// 边界校验：方向在枚举范围内、无未知键位，且边沿与按住状态自洽
// （按下后未按住必须松开过；松开后仍按住必须重新按下过）。违反即拒绝，不修正。
inline bool isValidPlayerInput(const PlayerInput& input)
{
    if (static_cast<uint8_t>(input.direction) > static_cast<uint8_t>(kLastInputDirection))
        return false;
    const InputKeyMask unknown = ~InputKey::Any;
    if (hasAny(input.held, unknown) || hasAny(input.pressed, unknown) || hasAny(input.released, unknown))
        return false;
    if (!hasAll(input.released, input.pressed & ~input.held))
        return false;
    if (!hasAll(input.pressed, input.released & input.held))
        return false;
    if (input.lateSteps.size() > kMaxLateCarryFrames)
        return false;
    // 编解码没有世界前态：顺序传播已知电平，拒绝任意可能前态都无法满足的序列。
    InputKeyMask held = InputKey::None;
    InputKeyMask known = InputKey::None;
    for (size_t i = 0; i <= input.lateSteps.size(); ++i)
    {
        const InputStep step = i < input.lateSteps.size()
                                   ? input.lateSteps[i]
                                   : InputStep{input.direction, input.pressed, input.released};
        if (static_cast<uint8_t>(step.direction) > static_cast<uint8_t>(kLastInputDirection) ||
            hasAny(step.pressed | step.released, unknown) ||
            hasAny(step.pressed & ~step.released, held & known) ||
            hasAny(step.released & ~step.pressed, ~held & known))
            return false;
        known |= (step.pressed & ~step.released) | (step.released & ~step.pressed);
        held = inputHeldAfter(held, step.pressed, step.released);
    }
    return (held & known) == (input.held & known);
}
// 权威已知该槽位上一份提交的电平，完整校验每步以及主体的最终电平。
inline bool isValidPlayerInput(const PlayerInput& input, InputKeyMask previousHeld)
{
    if (!isValidPlayerInput(input))
        return false;
    for (const auto& step : input.lateSteps)
    {
        if (!isValidInputStep(step, previousHeld))
            return false;
        previousHeld = inputHeldAfter(previousHeld, step.pressed, step.released);
    }
    const InputStep body{input.direction, input.pressed, input.released};
    return isValidInputStep(body, previousHeld) &&
           inputHeldAfter(previousHeld, input.pressed, input.released) == input.held;
}
// 与上一份输入状态相同、没有边沿的输入；缺失帧的“状态不变”在需要显式填帧时用它表达。
inline PlayerInput unchangedInput(const PlayerInput& last)
{
    PlayerInput input;
    input.slot      = last.slot;
    input.direction = last.direction;
    input.held      = last.held;
    return input;
}
// 请求复活指定玩家槽位。
struct ReviveCommand
{
    // 要复活的玩家槽位。
    uint32_t slot = 0;
    // 参与系统命令归档的字段。
    MG_REFLECT(ReviveCommand, slot)
};
// 请求暂停或继续世界。
struct PauseCommand
{
    // 目标暂停状态。
    bool paused = true;
    // 参与系统命令归档的字段。
    MG_REFLECT(PauseCommand, paused)
};
// 请求指定时长的慢动作。
struct SlowMotionCommand
{
    // 逻辑时间缩放倍率。
    Fixed scale = Fixed::fromInt(1);
    // 缩放持续的逻辑帧数。
    uint32_t frames = 0;
    // 参与系统命令归档的字段。
    MG_REFLECT(SlowMotionCommand, scale, frames)
};
// 一帧可提交的房间级系统命令。
struct ReturnToTownCommand
{
    // 返回命令所属玩家槽位。
    uint32_t slot = 0;
    MG_REFLECT(ReturnToTownCommand, slot)
};
// 请求开始房间剧情；故事标识使用 int64_t 保留源数据宽度。
struct StoryBeginCommand
{
    // 要开始的故事标识。
    int64_t storyId = 0;
    MG_REFLECT(StoryBeginCommand, storyId)
};
// 请求继续当前房间剧情。
struct StoryResumeCommand
{
    MG_REFLECT(StoryResumeCommand)
};
// 权威帧移除当前地图成员；退队和断线的 party 归属由上层分别处理。
struct RemoveParticipantCommand
{
    // 当前活动玩家槽位；重复或无效槽位不产生效果。
    uint32_t slot = 0;
    MG_REFLECT(RemoveParticipantCommand, slot)
};
// 一帧可提交的房间级系统命令；新命令只能追加到既有变体末尾。
using SystemCommand = std::variant<ReviveCommand,
                                   PauseCommand,
                                   SlowMotionCommand,
                                   ReturnToTownCommand,
                                   StoryBeginCommand,
                                   StoryResumeCommand,
                                   RemoveParticipantCommand>;
// 保留变体编号，但未实现的命令不可进入确定性帧或命令队列。
inline bool isValidSystemCommand(const SystemCommand& command)
{
    if (command.valueless_by_exception() || std::holds_alternative<PauseCommand>(command) ||
        std::holds_alternative<SlowMotionCommand>(command))
        return false;
    const auto* story = std::get_if<StoryBeginCommand>(&command);
    return !story || story->storyId > 0;
}
// 外部控制角色在一帧内的同步状态。
struct PuppetUpdate
{
    // 需要同步的实体。
    Entity entity;
    // 目标世界坐标。
    FixedVec3 position;
    // 目标朝向，仅取 -1 或 1。
    int32_t towardX = 1;
    // 目标角色状态位。
    EntityRoleStatus status = EntityRoleStatus::None;
    // 目标动作名称。
    std::string motionName;
    // 参与帧输入归档的受控角色字段。
    MG_REFLECT(PuppetUpdate, entity, position, towardX, status, motionName)
};
// 驱动世界推进一次的完整确定性输入。
struct FrameInput
{
    // 该输入对应的逻辑帧号。
    uint64_t frame = 0;
    // 各玩家槽位本帧的输入；缺席的槽位状态不变。
    std::vector<PlayerInput> players;
    // 本帧的房间级命令。
    std::vector<SystemCommand> systemCommands;
    // 本帧的受控角色同步数据。
    std::vector<PuppetUpdate> puppetUpdates;
    // 参与回放和快照的帧字段。
    MG_REFLECT(FrameInput, frame, players, systemCommands, puppetUpdates)
};
// 所有玩家条目必须满足有界、有序步骤的边沿契约；同槽位只允许一个主体。
// 成员退场允许重复和任意 uint32 槽位，由活动槽位查询幂等忽略不存在的目标。
inline bool isValidFrameInput(const FrameInput& input)
{
    for (size_t i = 0; i < input.players.size(); ++i)
    {
        if (!isValidPlayerInput(input.players[i]))
            return false;
        for (size_t j = 0; j < i; ++j)
            if (input.players[j].slot == input.players[i].slot)
                return false;
    }
    for (const auto& command : input.systemCommands)
        if (!isValidSystemCommand(command))
            return false;
    return true;
}
}  // namespace mugen::sim
