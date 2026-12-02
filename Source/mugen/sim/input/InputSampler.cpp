#include "mugen/sim/input/InputSampler.h"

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
}  // namespace

void InputSampler::setKey(InputKey key, bool down)
{
    if (hasAny(m_held, key) == down)
        return;
    if (down)
    {
        m_held |= key;
        m_pressed |= key;
    }
    else
    {
        m_held &= ~key;
        m_released |= key;
    }
}

void InputSampler::setDirectionKey(DirectionKey key, bool down)
{
    const size_t index = static_cast<size_t>(key);
    if (m_directionDown[index] == down)
        return;
    m_directionDown[index] = down;
    if (down)
        m_directionOrder[index] = ++m_pressSerial;
}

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

bool InputSampler::hasChange() const
{
    return m_pressed != InputKey::None || m_released != InputKey::None || m_held != m_lastHeld ||
           direction() != m_lastDirection;
}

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

void InputSampler::resetBaseline(InputDirection direction, InputKeyMask held)
{
    m_lastDirection = direction;
    m_lastHeld = held;
    m_pressed = InputKey::None;
    m_released = InputKey::None;
}
}  // namespace mugen::sim
