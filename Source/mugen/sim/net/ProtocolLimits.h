#pragma once
#include <cstdint>

namespace mugen::sim::net
{
// 服务器接受输入允许领先已确认帧的最大帧数。
inline constexpr uint32_t kMaxInputLead = 90;
// 权威世界记录确定性哈希的间隔帧数。
inline constexpr uint32_t kHashInterval = 30;
// 输入质量统计的最大回溯窗口；窗口之外只接续提交链并保留电平。
inline constexpr uint32_t kReceivedWindowFrames = 64;
// 权威侧保留已记录哈希的回溯窗口（帧）；更早的哈希丢弃，客户端对账只针对最近的帧。
inline constexpr uint32_t kHashHistoryFrames = 900;
}  // namespace mugen::sim::net
