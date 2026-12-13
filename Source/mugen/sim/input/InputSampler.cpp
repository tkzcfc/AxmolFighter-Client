#include "mugen/sim/input/InputSampler.h"

#include "mugen/core/StdC.h"

namespace mugen::sim
{
namespace
{
// 同轴两键得出的符号：后按下的一侧决定，单侧按住取该侧，都没按为 0。
int32_t axisSign(bool negativeDown, bool positiveDown, uint32_t negativeOrder, uint32_t positiveOrder)
{
    if (negativeDown && positiveDown)
        return positiveOrder >= negativeOrder ? 1 : -1;
    if (positiveDown)
        return 1;
    if (negativeDown)
        return -1;
    return 0;
}

// 同一绑定的重复按下或松开不改变槽位，多个物理键可以共用逻辑键。
template <typename Slot, typename Key>
bool setPhysicalHold(std::array<Slot, kMaxKeyboardHolds>& slots, uint32_t physicalId, Key key, bool down)
{
    if (down)
    {
        for (auto& slot : slots)
            if (slot.used && slot.physicalId == physicalId && slot.key == key)
                return false;
        for (auto& slot : slots)
        {
            if (!slot.used)
            {
                slot.used        = true;
                slot.physicalId  = physicalId;
                slot.key         = key;
                return true;
            }
        }
        MG_LOG_E("InputSampler: too many keyboard holds");
        MG_ASSERT(false && "InputSampler: too many keyboard holds");
        return false;
    }
    for (auto& slot : slots)
    {
        if (slot.used && slot.physicalId == physicalId && slot.key == key)
        {
            slot = {};
            return true;
        }
    }
    return false;
}
}  // namespace

// 按下和松开分别累积，同一采样周期的点按保留两个边沿。
void InputSampler::commitHeld(InputKeyMask nextHeld)
{
    if (nextHeld == m_held)
        return;
    const InputKeyMask gained = nextHeld & ~m_held;
    const InputKeyMask lost   = m_held & ~nextHeld;
    m_held                    = nextHeld;
    m_pressed |= gained;
    m_released |= lost;
}

// 合并所有仍被键盘占用的逻辑键。
InputKeyMask InputSampler::keyboardHeldKeys() const
{
    InputKeyMask held = InputKey::None;
    for (const auto& slot : m_keyboardKeyHolds)
        if (slot.used)
            held |= slot.key;
    return held;
}

// 同方向的最后一个物理键松开后，键盘才释放该方向。
bool InputSampler::keyboardDirectionDown(DirectionKey key) const
{
    for (const auto& slot : m_keyboardDirectionHolds)
        if (slot.used && slot.key == key)
            return true;
    return false;
}

// 另一来源重复按住同方向不会抢走对向键的优先级。
void InputSampler::refreshDirection(DirectionKey key)
{
    const size_t index = static_cast<size_t>(key);
    const bool down    = keyboardDirectionDown(key) || m_touchDirectionDown[index];
    if (m_directionDown[index] == down)
        return;
    m_directionDown[index] = down;
    if (down)
        m_directionOrder[index] = ++m_pressSerial;
}

// 触屏和键盘各自维护按住状态，任一来源按住即生效。
void InputSampler::setKey(InputKey key, bool down, InputSource source, uint32_t physicalId)
{
    if (source == InputSource::Touch)
    {
        if (hasAny(m_touchHeld, key) == down)
            return;
        if (down)
            m_touchHeld |= key;
        else
            m_touchHeld &= ~key;
    }
    else if (!setPhysicalHold(m_keyboardKeyHolds, physicalId, key, down))
        return;
    commitHeld(keyboardHeldKeys() | m_touchHeld);
}

// 只在来源状态变化时重新判定方向。
void InputSampler::setDirectionKey(DirectionKey key, bool down, InputSource source, uint32_t physicalId)
{
    if (source == InputSource::Touch)
    {
        const size_t index = static_cast<size_t>(key);
        if (m_touchDirectionDown[index] == down)
            return;
        m_touchDirectionDown[index] = down;
    }
    else if (!setPhysicalHold(m_keyboardDirectionHolds, physicalId, key, down))
        return;
    refreshDirection(key);
}

// 两轴独立裁决对向冲突，再组合为绝对方向。
InputDirection InputSampler::direction() const
{
    const auto down  = [&](DirectionKey key) { return m_directionDown[static_cast<size_t>(key)]; };
    const auto order = [&](DirectionKey key) { return m_directionOrder[static_cast<size_t>(key)]; };
    const int32_t x  = axisSign(down(DirectionKey::Left), down(DirectionKey::Right), order(DirectionKey::Left),
                                order(DirectionKey::Right));
    const int32_t y  = axisSign(down(DirectionKey::Down), down(DirectionKey::Up), order(DirectionKey::Down),
                                order(DirectionKey::Up));
    if (y > 0)
        return x > 0 ? InputDirection::UpRight : x < 0 ? InputDirection::UpLeft : InputDirection::Up;
    if (y < 0)
        return x > 0 ? InputDirection::DownRight : x < 0 ? InputDirection::DownLeft : InputDirection::Down;
    return x > 0 ? InputDirection::Right : x < 0 ? InputDirection::Left : InputDirection::Neutral;
}

// 即使最终电平相同，点按也需要发送。
bool InputSampler::hasChange() const
{
    return m_pressed != InputKey::None || m_released != InputKey::None || m_held != m_lastHeld ||
           direction() != m_lastDirection;
}

// 合并累计边沿与基线差异，重同步后仍按住的键可重新产生按下。
PlayerInput InputSampler::sample(uint32_t slot)
{
    PlayerInput input;
    input.slot      = slot;
    input.direction = direction();
    input.held      = m_held;
    input.pressed   = m_pressed | (m_held & ~m_lastHeld);
    input.released  = m_released | (m_lastHeld & ~m_held);
    m_pressed       = InputKey::None;
    m_released      = InputKey::None;
    m_lastHeld      = m_held;
    m_lastDirection = input.direction;
    return input;
}

// 快照替换发送基线，物理按键继续由输入设备维护。
void InputSampler::resetBaseline(InputDirection direction, InputKeyMask held)
{
    m_lastDirection = direction;
    m_lastHeld      = held;
    m_pressed       = InputKey::None;
    m_released      = InputKey::None;
}

// 失焦时释放全部来源，保留尚未采样的边沿。
void InputSampler::releaseAll()
{
    const InputKeyMask previousHeld = m_held;
    m_keyboardKeyHolds              = {};
    m_keyboardDirectionHolds        = {};
    m_touchHeld                     = InputKey::None;
    m_touchDirectionDown            = {};
    m_directionDown                 = {};
    m_directionOrder                = {};
    m_held                          = InputKey::None;
    m_released |= previousHeld;
}
}  // namespace mugen::sim
