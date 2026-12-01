#include "ui/input/KeyBindings.h"

namespace gameui
{
using mugen::sim::DirectionKey;
using mugen::sim::InputKey;

KeyBindings KeyBindings::defaults()
{
    using Key = ax::EventKeyboard::KeyCode;
    KeyBindings bindings;
    auto direction = [&](Key code, DirectionKey key) { bindings.m_bindings[code] = {true, key, InputKey::None}; };
    auto button    = [&](Key code, InputKey key) { bindings.m_bindings[code] = {false, DirectionKey::Left, key}; };
    direction(Key::KEY_LEFT_ARROW, DirectionKey::Left);
    direction(Key::KEY_RIGHT_ARROW, DirectionKey::Right);
    direction(Key::KEY_UP_ARROW, DirectionKey::Up);
    direction(Key::KEY_DOWN_ARROW, DirectionKey::Down);
    button(Key::KEY_X, InputKey::Attack);
    button(Key::KEY_C, InputKey::Jump);
    button(Key::KEY_SPACE, InputKey::Skill);
    button(Key::KEY_Z, InputKey::Dodge);
    button(Key::KEY_V, InputKey::Crazy);
    button(Key::KEY_B, InputKey::Awaken);
    button(Key::KEY_A, InputKey::Hotbar1);
    button(Key::KEY_S, InputKey::Hotbar2);
    button(Key::KEY_D, InputKey::Hotbar3);
    button(Key::KEY_F, InputKey::Hotbar4);
    button(Key::KEY_G, InputKey::Hotbar5);
    button(Key::KEY_H, InputKey::Hotbar6);
    button(Key::KEY_Q, InputKey::Hotbar7);
    button(Key::KEY_W, InputKey::Hotbar8);
    button(Key::KEY_E, InputKey::Hotbar9);
    button(Key::KEY_R, InputKey::Hotbar10);
    button(Key::KEY_T, InputKey::Hotbar11);
    button(Key::KEY_Y, InputKey::Hotbar12);
    return bindings;
}

std::optional<BoundInput> KeyBindings::find(ax::EventKeyboard::KeyCode code) const
{
    const auto it = m_bindings.find(code);
    if (it == m_bindings.end())
        return std::nullopt;
    return it->second;
}

void KeyBindings::apply(mugen::sim::InputSampler& sampler, ax::EventKeyboard::KeyCode code, bool down) const
{
    const auto bound = find(code);
    if (!bound)
        return;
    if (bound->isDirection)
        sampler.setDirectionKey(bound->direction, down);
    else
        sampler.setKey(bound->key, down);
}
}  // namespace gameui
