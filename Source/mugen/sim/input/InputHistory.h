#pragma once
#include "mugen/sim/intent/IntentComponents.h"

namespace mugen::sim::input::history
{
// 追加一条历史；满了覆盖最旧的，序号始终递增。
void appendEntry(PlayerInputStateComponent& state, const InputHistoryEntry& entry);

// 按键位顺序记录按下边沿，独立于施法请求的优先级。
void appendPressed(PlayerInputStateComponent& state, InputKeyMask pressed, uint64_t frame, int32_t facing,
                   InputDirection direction);
}  // namespace mugen::sim::input::history
