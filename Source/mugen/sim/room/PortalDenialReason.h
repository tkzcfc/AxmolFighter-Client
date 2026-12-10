#pragma once
#include <cstdint>

namespace mugen::sim
{
// 传送门拒绝原因；事实事件与表现载荷共用，避免 Events/表现头循环包含。
enum class PortalDenialReason : uint8_t
{
    // 钥匙数量不足。
    KeyShortage = 0,
};
}  // namespace mugen::sim
