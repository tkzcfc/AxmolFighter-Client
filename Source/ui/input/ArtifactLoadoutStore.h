#pragma once

#include "ui/input/ArtifactLoadoutData.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace gameui
{
// 原生 UTF-8 绝对路径；非法角色或不可用的可写根目录返回空串。
std::string artifactCachePath(int64_t characterId);
// 按角色读取本地神器槽位；文件缺失视为空向量，损坏值拒绝且不改写。
std::optional<std::vector<mugen::sim::ArtifactSlotSetup>> loadArtifactSlotsForCharacter(int64_t characterId);
// 仅在规范文本完整写入、关闭并替换成功后返回 true。
bool saveArtifactSlotsForCharacter(int64_t characterId, const std::vector<mugen::sim::ArtifactSlotSetup>& slots);
}  // namespace gameui
