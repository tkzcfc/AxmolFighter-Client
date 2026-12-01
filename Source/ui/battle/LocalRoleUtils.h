#pragma once

#include <cstdint>
#include <optional>

namespace gameui
{

// 根据当前会话的职业解析本地玩家的角色配置 id。
std::optional<int32_t> resolveLocalPlayerRoleId();

}  // namespace gameui
