#pragma once

#include "mugen/sim/input/FrameInput.h"
#include "mugen/sim/input/InputTypes.h"

#include <array>
#include <cstdint>

namespace mugen::sim
{
// 客户端的 4 个方向键（物理方向键或虚拟摇杆）。
enum class DirectionKey : uint8_t
{
    Left,   // 左。
    Right,  // 右。
    Up,     // 上。
    Down,   // 下。
};
// 方向键个数。
inline constexpr size_t kDirectionKeyCount = 4;

// 输入来源：同一逻辑键可由多个来源同时按住，松开一侧不影响另一侧。
enum class InputSource : uint8_t
{
    Keyboard,  // 键盘；同一逻辑键上的多个物理键按住合并。
    Touch,     // 触屏按钮与虚拟摇杆。
};

// 单个采样器同时记录的键盘物理按住上限（默认整套键位 22 个）。
inline constexpr size_t kMaxKeyboardHolds = 32;

// 客户端输入采样器：记录逻辑键与方向键的按下/松开，每帧产出带边沿的 PlayerInput。
// 只采样状态，不解释（连发、连招、事件码都由 sim 负责）。本地、联网、城镇三处共用。
// 每帧只保留采样时的最终方向；帧内方向往返不会进入指令历史，因此方向指令需跨采样帧输入。
class InputSampler
{
public:
    // 更新一个逻辑键的按住状态；状态变化时记录边沿。键盘按 physicalId 聚合，触屏按来源聚合。
    void setKey(InputKey key, bool down, InputSource source = InputSource::Keyboard, uint32_t physicalId = 0);
    // 更新一个方向键的按住状态；同轴两键同时按住时后按下的一侧生效。
    void setDirectionKey(DirectionKey key, bool down, InputSource source = InputSource::Keyboard,
                         uint32_t physicalId = 0);
    // 该方向键当前是否按住（所有来源的并集）。
    bool isDirectionKeyDown(DirectionKey key) const { return m_directionDown[static_cast<size_t>(key)]; }
    // 当前状态与上次采样不同，或本帧有边沿。
    bool hasChange() const;
    // 产出本帧输入（当前状态 + 自上次采样以来的边沿）并清空边沿。
    PlayerInput sample(uint32_t slot);
    // 快照重同步后只重置发送基线，保留物理电平，丢弃旧采样边沿。
    void resetBaseline(InputDirection direction, InputKeyMask held);
    // 焦点丢失或进入后台：清空所有来源的按住，方向归 Neutral，已按住的键记为松开边沿。
    void releaseAll();
    // 由方向键当前状态得出的方向。
    InputDirection direction() const;

private:
    struct KeyboardKeyHold
    {
        // 物理键标识（引擎键码或测试用整数）。
        uint32_t physicalId = 0;
        // 该物理键绑定的逻辑键。
        InputKey key = InputKey::None;
        // 槽位是否占用。
        bool used = false;
    };
    struct KeyboardDirectionHold
    {
        // 物理键标识。
        uint32_t physicalId = 0;
        // 该物理键绑定的方向。
        DirectionKey key = DirectionKey::Left;
        // 槽位是否占用。
        bool used = false;
    };

    void commitHeld(InputKeyMask nextHeld);
    void refreshDirection(DirectionKey key);
    InputKeyMask keyboardHeldKeys() const;
    bool keyboardDirectionDown(DirectionKey key) const;

    // 当前按住的逻辑键（所有来源的并集）。
    InputKeyMask m_held = InputKey::None;
    // 触屏当前按住的逻辑键。
    InputKeyMask m_touchHeld = InputKey::None;
    // 自上次采样以来按下过的逻辑键。
    InputKeyMask m_pressed = InputKey::None;
    // 自上次采样以来松开过的逻辑键。
    InputKeyMask m_released = InputKey::None;
    // 上次采样时的按住状态。
    InputKeyMask m_lastHeld = InputKey::None;
    // 上次采样时的方向。
    InputDirection m_lastDirection = InputDirection::Neutral;
    // 4 个方向键是否按住（所有来源的并集）。
    std::array<bool, kDirectionKeyCount> m_directionDown{};
    // 触屏 4 个方向键是否按住。
    std::array<bool, kDirectionKeyCount> m_touchDirectionDown{};
    // 4 个方向键的按下序号，同轴对向键同时按住时序号更大的一侧生效。
    std::array<uint32_t, kDirectionKeyCount> m_directionOrder{};
    // 键盘逻辑键的物理按住槽。
    std::array<KeyboardKeyHold, kMaxKeyboardHolds> m_keyboardKeyHolds{};
    // 键盘方向键的物理按住槽。
    std::array<KeyboardDirectionHold, kMaxKeyboardHolds> m_keyboardDirectionHolds{};
    // 方向键按下序号计数，只在本实例上递增。
    uint32_t m_pressSerial = 0;
};
}  // namespace mugen::sim
