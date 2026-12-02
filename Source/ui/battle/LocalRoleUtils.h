#pragma once

#include "mugen/sim/WorldSetup.h"

#include <cstdint>
#include <optional>

namespace gameui
{

// 根据当前会话的职业解析本地玩家的角色配置 id。
std::optional<int32_t> resolveLocalPlayerRoleId();
// 按创角职业构造预加载用的玩家装配：默认装配；若与本机会话职业相同则叠本地装配栏。
std::optional<mugen::sim::PlayerSetup> resolveClassPlayerSetup(int32_t classId);

}  // namespace gameui
