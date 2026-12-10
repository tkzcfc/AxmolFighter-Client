#pragma once

#include "mugen/sim/WorldSetup.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gameui
{
// 正 int64 角色身份对应的本地神器槽位存储键；非正身份返回空。
std::optional<std::string> artifactSlotsStorageKey(int64_t characterId, std::string& error);
// 仅接受规范存储文本：逗号分隔的 armamentId:occupation:star 三元组（0..2 个），
// 各字段为无符号十进制、符号前缀（含 "-0"）一律非法；
// 非法文本拒绝且从不改写。配置存在性归 validateWorldSetup，此处只做形状校验。
std::optional<std::vector<mugen::sim::ArtifactSlotSetup>> decodeArtifactSlotsText(std::string_view text,
                                                                                  std::string& error);
// 仅把合法形状（0..2 个、空槽全 0、占用槽职业 1..4 星级 1..25、职业不重复）的向量
// 编码为规范十进制文本；空向量编码为空字符串。
std::optional<std::string> encodeArtifactSlots(const std::vector<mugen::sim::ArtifactSlotSetup>& slots,
                                               std::string& error);
}  // namespace gameui
