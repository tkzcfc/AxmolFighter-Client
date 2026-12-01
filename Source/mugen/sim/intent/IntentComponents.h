#pragma once
#include "mugen/sim/input/InputTypes.h"
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/FixedVec3.h"
#include <array>
#include <vector>

namespace mugen::sim
{
// 由按键状态生成、等待 PlayerIntentSystem 消费的一条请求：key 为 None 时是方向变化，否则是一次按键请求。
struct InputRequest
{
    // 方向变化后的方向（key 为 None 时有效）。
    InputDirection direction = InputDirection::Neutral;
    // 请求的键；None 表示这是方向请求。
    InputKey key = InputKey::None;
    MG_REFLECT(InputRequest, direction, key)
};
// 玩家控制组件：未消费请求按产生顺序保存，暂停期间保留、解冻首帧按原顺序消费（R9）。
struct PlayerControlComponent
{
    // 玩家槽位。
    uint32_t slot = 0;
    // 未消费的请求队列。
    std::vector<InputRequest> pending;
    MG_REFLECT(PlayerControlComponent, slot, pending)
};
// 输入历史容量（环形缓冲条目数）。
inline constexpr uint32_t kInputHistoryCapacity = 32;
// 输入历史条目：方向变化（key 为 None）或按键按下，附带当帧朝向，供指令识别按首步朝向换算相对方向。
struct InputHistoryEntry
{
    // 发生的逻辑帧。
    uint64_t frame = 0;
    // 方向变化后的绝对方向（key 为 None 时有效）。
    InputDirection direction = InputDirection::Neutral;
    // 按下的键；None 表示方向变化条目。
    InputKey key = InputKey::None;
    // 当帧朝向（-1 或 1）。
    int32_t facing = 1;
    MG_REFLECT(InputHistoryEntry, frame, direction, key, facing)
};
// 玩家按键状态：由 InputSystem 按帧输入更新，缺输入的帧保持不变。
struct PlayerInputStateComponent
{
    // 当前方向。
    InputDirection direction = InputDirection::Neutral;
    // 当前按住的键。
    InputKeyMask held = InputKey::None;
    // 普攻按住连发相位：0 时发请求，按住期间每帧加一并按 attackRepeatFrames 取模。
    uint32_t attackHeldFrames = 0;
    // 输入历史环形缓冲（容量 kInputHistoryCapacity）。
    std::array<InputHistoryEntry, kInputHistoryCapacity> history{};
    // 下一条写入位置。
    uint32_t historyHead = 0;
    // 已写入条目数（不超过容量）。
    uint32_t historyCount = 0;
    MG_REFLECT(PlayerInputStateComponent, direction, held, attackHeldFrames, history, historyHead, historyCount)
};
// 移动意图模式。
enum class MoveMode : uint8_t
{
    // 无移动意图。
    None = 0,
    // 停止。
    Stop,
    // 行走。
    Walk,
    // 跑动。
    Run,
    // 移动到目标点。
    MoveTo
};
// 单帧移动意图。
struct MoveIntent
{
    // 移动模式。
    MoveMode mode = MoveMode::None;
    // 方向象限。
    ControlQuadrant quadrant = ControlQuadrant::None;
    // 方向角（1/1000 度）。
    int32_t angle = 0;
    // MoveTo 的目标位置。
    FixedVec3 targetPos;
    MG_REFLECT(MoveIntent, mode, quadrant, angle, targetPos)
};
// 单条按键意图：一次按键请求，由 SkillRequestSystem 解析成施放。
struct ButtonIntent
{
    // 请求的键。
    InputKey key = InputKey::None;
    MG_REFLECT(ButtonIntent, key)
};
// 意图组件：PlayerIntent/Ai 每帧重写，供 SkillRequest / RoleFsm / Locomotion 读取。
struct IntentComponent
{
    // 移动意图。
    MoveIntent move;
    // 按键意图（施法，B2 使用）。
    std::vector<ButtonIntent> buttons;
    // 是否由 AI 自动施法。
    bool autoCast = false;
    // 目标实体。
    Entity target;
    // 已预检的技能下标；-1 表示无预约。
    int32_t presetSkillIndex = -1;
    MG_REFLECT(IntentComponent, move, buttons, autoCast, target, presetSkillIndex)
};
}  // namespace mugen::sim
