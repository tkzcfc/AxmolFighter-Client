#include "mugen/sim/input/InputHistory.h"
#include <array>

namespace mugen::sim::input::history
{
namespace
{
// 历史记录的键顺序：全部合法单键。
constexpr std::array<InputKey, 20> kHistoryKeyOrder = {
    InputKey::Attack,  InputKey::Jump,    InputKey::Skill,    InputKey::Dodge,    InputKey::Crazy,    InputKey::Awaken,
    InputKey::Artifact1, InputKey::Artifact2,
    InputKey::Hotbar1, InputKey::Hotbar2, InputKey::Hotbar3,  InputKey::Hotbar4,  InputKey::Hotbar5,  InputKey::Hotbar6,
    InputKey::Hotbar7, InputKey::Hotbar8, InputKey::Hotbar9,  InputKey::Hotbar10, InputKey::Hotbar11, InputKey::Hotbar12,
};
}  // namespace

void appendEntry(PlayerInputStateComponent& state, const InputHistoryEntry& entry)
{
    ++state.nextHistorySerial;
    state.history[state.historyHead] = entry;
    state.historyHead                = (state.historyHead + 1) % kInputHistoryCapacity;
    if (state.historyCount < kInputHistoryCapacity)
        ++state.historyCount;
}

void appendPressed(PlayerInputStateComponent& state, InputKeyMask pressed, uint64_t frame, int32_t facing,
                   InputDirection direction)
{
    for (const InputKey key : kHistoryKeyOrder)
        if (hasAny(pressed, key))
            appendEntry(state, {frame, direction, key, facing});
}
}  // namespace mugen::sim::input::history
