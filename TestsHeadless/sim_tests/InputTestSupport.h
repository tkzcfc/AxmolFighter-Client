#pragma once

#include "mugen/sim/input/FrameInput.h"

namespace mugen::sim::inputtest
{
// 只改方向的玩家输入（无按住、无边沿）。
inline PlayerInput dirInput(uint32_t slot, InputDirection direction)
{
    PlayerInput input;
    input.slot      = slot;
    input.direction = direction;
    return input;
}
// 同帧点按一个键（按下并松开），方向保持为 direction。
inline PlayerInput tapInput(uint32_t slot, InputKey key, InputDirection direction = InputDirection::Neutral)
{
    PlayerInput input = dirInput(slot, direction);
    input.pressed     = key;
    input.released    = key;
    return input;
}
// 只含一个玩家输入的帧输入。
inline FrameInput frameWith(uint64_t frame, const PlayerInput& player)
{
    FrameInput input;
    input.frame = frame;
    input.players.push_back(player);
    return input;
}

// 由上一帧状态随机生成下一帧合法输入：点按普攻、换方向、按住/松开装配栏 1。
template <class Rng>
PlayerInput randomNextInput(Rng& rng, const PlayerInput& last)
{
    PlayerInput input   = unchangedInput(last);
    const uint32_t roll = rng() % 100;
    if (roll < 20)
    {
        input.pressed |= InputKey::Attack;
        input.released |= InputKey::Attack;
    }
    else if (roll < 30)
    {
        if (hasAny(input.held, InputKey::Hotbar1))
        {
            input.held &= ~InputKey::Hotbar1;
            input.released |= InputKey::Hotbar1;
        }
        else
        {
            input.held |= InputKey::Hotbar1;
            input.pressed |= InputKey::Hotbar1;
        }
    }
    else if (roll < 70)
        input.direction = static_cast<InputDirection>(rng() % 9);
    else
        input.direction = InputDirection::Neutral;
    return input;
}
}  // namespace mugen::sim::inputtest
