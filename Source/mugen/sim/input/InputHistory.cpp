#include "mugen/sim/input/InputHistory.h"
#include <array>

namespace mugen::sim::input::history
{
namespace
{
// 同一步内按键位顺序记入历史，包含不生成施法请求的预留键。
constexpr std::array<InputKey, kHotbarKeyCount + 8> kHistoryKeyOrder = {
    InputKey::Attack,  InputKey::Jump,    InputKey::Skill,    InputKey::Dodge,    InputKey::Crazy,    InputKey::Awaken,
    InputKey::Artifact1, InputKey::Artifact2,
    InputKey::Hotbar1, InputKey::Hotbar2, InputKey::Hotbar3,  InputKey::Hotbar4,  InputKey::Hotbar5,  InputKey::Hotbar6,
    InputKey::Hotbar7, InputKey::Hotbar8, InputKey::Hotbar9,  InputKey::Hotbar10, InputKey::Hotbar11, InputKey::Hotbar12,
    InputKey::Hotbar13, InputKey::Hotbar14, InputKey::Hotbar15, InputKey::Hotbar16,
};
}  // namespace

// 环形覆盖只回绕写入位置，按下序号仍单调递增。
void appendEntry(PlayerInputStateComponent& state, const InputHistoryEntry& entry)
{
    ++state.nextHistorySerial;
    state.history[state.historyHead] = entry;
    state.historyHead                = (state.historyHead + 1) % kInputHistoryCapacity;
    if (state.historyCount < kInputHistoryCapacity)
        ++state.historyCount;
}

// 同一步的按下共用方向和朝向，各自占用一条历史。
void appendPressed(PlayerInputStateComponent& state, InputKeyMask pressed, uint64_t frame, int32_t facing,
                   InputDirection direction)
{
    for (const InputKey key : kHistoryKeyOrder)
        if (hasAny(pressed, key))
            appendEntry(state, {frame, direction, key, facing});
}
}  // namespace mugen::sim::input::history
