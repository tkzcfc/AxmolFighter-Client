#pragma once
#include "mugen/sim/input/InputTypes.h"
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/math/FixedVec3.h"
#include "mugen/core/ecs/Entity.h"
#include <string>
#include <variant>
#include <vector>

namespace mugen::sim
{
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
    // 参与帧输入归档的玩家字段。
    MG_REFLECT(PlayerInput, slot, direction, held, pressed, released)
};
// 边界校验：方向在枚举范围内、无未知键位，且边沿与按住状态自洽
// （按下后未按住必须松开过；松开后仍按住必须重新按下过）。违反即拒绝，不修正。
constexpr bool isValidPlayerInput(const PlayerInput& input)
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
    return true;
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
// 房间警告展示结束后由驱动提交确认。
struct RoomWarningDone
{
    // 所属房间，拒绝过期确认。
    int32_t roomId = 0;
    MG_REFLECT(RoomWarningDone, roomId)
};
using SystemCommand =
    std::variant<ReviveCommand, PauseCommand, SlowMotionCommand, ReturnToTownCommand, RoomWarningDone>;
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
}  // namespace mugen::sim
