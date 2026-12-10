#pragma once

#include "ui/input/ClickRunModeData.h"

#include <cstdint>
#include <optional>

namespace gameui
{
// 按角色读取方向点按走跑选项；缺键视为 Run，损坏值拒绝且不改写。
std::optional<mugen::sim::ClickRunMode> loadClickRunModeForCharacter(int64_t characterId);
// 仅写入规范 0/1；非法身份或模式拒绝且不 flush。
bool saveClickRunModeForCharacter(int64_t characterId, mugen::sim::ClickRunMode mode);
}  // namespace gameui
