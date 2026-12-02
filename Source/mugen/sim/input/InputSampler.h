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

// 客户端输入采样器：记录逻辑键与方向键的按下/松开，每帧产出带边沿的 PlayerInput。
// 只采样状态，不解释（连发、连招、事件码都由 sim 负责）。本地、联网、城镇三处共用。
class InputSampler
{
public:
    // 更新一个逻辑键的按住状态；状态变化时记录边沿。
    void setKey(InputKey key, bool down);
    // 更新一个方向键的按住状态；同轴两键同时按住时后按下的一侧生效。
    void setDirectionKey(DirectionKey key, bool down);
    // 该方向键当前是否按住。
    bool isDirectionKeyDown(DirectionKey key) const { return m_directionDown[static_cast<size_t>(key)]; }
    // 当前状态与上次采样不同，或本帧有边沿。
    bool hasChange() const;
    // 产出本帧输入（当前状态 + 自上次采样以来的边沿）并清空边沿。
    PlayerInput sample(uint32_t slot);
    // 快照重同步后只重置发送基线，保留物理电平，丢弃旧采样边沿。
    void resetBaseline(InputDirection direction, InputKeyMask held);
    // 由方向键当前状态得出的方向。
    InputDirection direction() const;

private:
    // 当前按住的逻辑键。
    InputKeyMask m_held = InputKey::None;
    // 自上次采样以来按下过的逻辑键。
    InputKeyMask m_pressed = InputKey::None;
    // 自上次采样以来松开过的逻辑键。
    InputKeyMask m_released = InputKey::None;
    // 上次采样时的按住状态。
    InputKeyMask m_lastHeld = InputKey::None;
    // 上次采样时的方向。
    InputDirection m_lastDirection = InputDirection::Neutral;
    // 4 个方向键是否按住。
    std::array<bool, kDirectionKeyCount> m_directionDown{};
    // 4 个方向键的按下序号，同轴对向键同时按住时序号更大的一侧生效。
    std::array<uint32_t, kDirectionKeyCount> m_directionOrder{};
    // 方向键按下序号计数，只在本实例上递增。
    uint32_t m_pressSerial = 0;
};
}  // namespace mugen::sim
