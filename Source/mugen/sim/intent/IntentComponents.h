#pragma once
#include "mugen/sim/input/ClickRunMode.h"
#include "mugen/sim/input/InputTypes.h"
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/Fixed.h"
#include "mugen/core/math/FixedVec3.h"
#include <array>
#include <cstdint>
#include <vector>

namespace mugen::sim
{
// 按键请求的来源边沿。
enum class KeyEdge : uint8_t
{
    Pressed  = 0,  // 本帧按下（含同帧点按）；只有按下边沿能触发指令识别。
    Held     = 1,  // 按住期间的重复请求（普攻连发、其他键每帧）。
    Released = 2,  // 本帧松开；只用于 HoldRelease 技能切到松开段。
};
// 由按键状态生成、等待 PlayerIntentSystem 消费的一条请求：key 为 None 时是方向变化，否则是一次按键请求。
struct InputRequest
{
    // 方向变化后的方向（key 为 None 时有效）。
    InputDirection direction = InputDirection::Neutral;
    // 请求的键；None 表示这是方向请求。
    InputKey key = InputKey::None;
    // 按键请求的边沿（key 为 None 时无意义）。
    KeyEdge edge = KeyEdge::Pressed;
    // 按下条目在历史中的单调序号；冻结后仍定位原按下边沿，0 表示没有历史。
    uint64_t historySerial = 0;
    MG_REFLECT(InputRequest, direction, key, edge, historySerial)
};
// 玩家控制组件：帧内请求保持顺序，暂停期间仅保留最后一次施法预输入。
struct PlayerControlComponent
{
    // 玩家槽位。
    uint32_t slot = 0;
    // 本帧请求；PlayerIntentSystem 每帧排空，不跨暂停帧积累。
    std::vector<InputRequest> requests;
    // 暂停期间最新施法请求；key 为 None 表示空。
    InputRequest pending;
    // 暂停期间松开的键，保证已开始的蓄力在恢复时收到松开。
    InputKeyMask pendingReleases = InputKey::None;
    // 暂停期间方向发生过变化；恢复时使用输入状态的最终方向。
    bool pendingDirection = false;
    // 方向点按走跑选项；当前不驱动移动。
    ClickRunMode clickMode = ClickRunMode::Run;
    MG_REFLECT(PlayerControlComponent, slot, requests, pending, pendingReleases, pendingDirection, clickMode)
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
    // 下一条历史序号；不随环形缓冲覆盖归零，同帧不同按键也能分别消费。
    uint64_t nextHistorySerial = 1;
    // 移动间隔毫秒。
    Fixed moveIntervalMs;
    // 最近一次移动横向符号。
    int8_t lastMoveSide = 0;
    // 是否处于跑步。
    bool inRunning = false;
    MG_REFLECT(PlayerInputStateComponent, direction, held, attackHeldFrames, history, historyHead, historyCount,
               nextHistorySerial, moveIntervalMs, lastMoveSide, inRunning)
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
    // 请求的边沿；AI 生成的请求一律为 Pressed。
    KeyEdge edge = KeyEdge::Pressed;
    // 原始按下边沿的历史序号。
    uint64_t historySerial = 0;
    MG_REFLECT(ButtonIntent, key, edge, historySerial)
};
// 施法来源：玩家按键、指令与 AI 共用施法规则，仅 AI 直发检查 SkillAi。
enum class CastSource : uint8_t
{
    // 玩家按键本义。
    PlayerKey = 0,
    // AI 直接选择技能。
    AiDirect = 1,
    // 玩家输入历史匹配的指令。
    Command = 2,
};
// 普通技能槽的候选上限；怪物 AI 配置在建立大脑时校验，不能截断低优先级技能。
inline constexpr size_t kAiCastCandidateCapacity = 32;
// 意图组件：PlayerIntent/Ai 每帧重写，供 SkillRequest / RoleFsm / Locomotion 读取。
struct IntentComponent
{
    // 移动意图。
    MoveIntent move;
    // 交给施法系统按顺序消费的按键请求。
    std::vector<ButtonIntent> buttons;
    // 施法请求来源，决定是否检查 SkillAi 和采用输入方向列。
    CastSource castSource = CastSource::PlayerKey;
    // 目标实体。
    Entity target;
    // 玩家直发请求的技能下标；-1 表示无预约。
    int32_t presetSkillIndex = -1;
    // AI 已准备成功的技能簿下标放在首项；选择阶段按优先级依次尝试失败候选。
    std::array<int32_t, kAiCastCandidateCapacity> aiCastCandidates{};
    // 已准备请求数（0 或 1）；由 SkillRequest 在同帧提交并消费。
    uint32_t aiCastCandidateCount = 0;
    MG_REFLECT(IntentComponent, move, buttons, castSource, target, presetSkillIndex, aiCastCandidates, aiCastCandidateCount)
};
}  // namespace mugen::sim
