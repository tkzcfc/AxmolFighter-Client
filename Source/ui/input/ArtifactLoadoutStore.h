#pragma once

#include "ui/input/ArtifactLoadoutData.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace gameui
{
// 按角色读取本地神器槽位；缺键视为空向量，损坏值拒绝且不改写。
std::optional<std::vector<mugen::sim::ArtifactSlotSetup>> loadArtifactSlotsForCharacter(int64_t characterId);
// 仅写入规范文本；非法身份或形状拒绝且不 flush。
bool saveArtifactSlotsForCharacter(int64_t characterId, const std::vector<mugen::sim::ArtifactSlotSetup>& slots);
}  // namespace gameui
