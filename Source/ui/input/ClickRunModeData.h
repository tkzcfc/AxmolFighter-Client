#pragma once

#include "mugen/sim/input/ClickRunMode.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace gameui
{
// 正 int64 角色身份对应的存储键；非正身份返回空。
std::optional<std::string> clickRunModeStorageKey(int64_t characterId, std::string& error);
// 仅接受规范存储文本 0/1/2；2 在枚举校验前归一为 Run。
std::optional<mugen::sim::ClickRunMode> decodeClickRunModeText(std::string_view text, std::string& error);
// 仅编码 Run/WalkThenRun 为规范 0/1。
std::optional<std::string> encodeClickRunMode(mugen::sim::ClickRunMode mode, std::string& error);
}  // namespace gameui
