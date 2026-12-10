#pragma once

#include "mugen/sim/WorldSetup.h"

#include <cstdint>
#include <optional>

namespace gameui
{

// 根据当前会话的创角职业解析本地玩家的角色配置 id。
std::optional<int32_t> resolveLocalPlayerRoleId();
// 当前选中角色的方向点按走跑选项；缺存储视为 Run，损坏存储拒绝开局。
std::optional<mugen::sim::ClickRunMode> resolveSessionClickRunMode();
// 本机会话当前职业 + 服务端确认的装配栏。
std::optional<mugen::sim::PlayerSetup> resolveSessionPlayerSetup();
// 按创角职业构造预加载用的玩家装配：与本机会话同职业则用当前 profession 与本地装配栏，否则用该职业基础默认。
std::optional<mugen::sim::PlayerSetup> resolveClassPlayerSetup(int32_t classId);

}  // namespace gameui
