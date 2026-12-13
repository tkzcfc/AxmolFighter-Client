#pragma once

#include "mugen/sim/input/FrameInput.h"
#include <cstdint>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

namespace mugen::sim::rollback
{
class RollbackSession;
}

namespace mugen::sim::net
{
// 本地输入按生效帧排队，预测与冗余重发共用同一份已安排的输入。
class LocalInputSchedule
{
public:
    // 清空历史，并以指定帧和输入状态建立基线。
    void reset(uint64_t frame, PlayerInput baseline);
    // 为生效帧补齐空隙；已占用的生效帧保持原值。
    void submit(uint64_t frame, std::optional<PlayerInput> input, uint32_t localSlot, uint32_t delay,
                uint32_t redundantInputFrames, rollback::RollbackSession& session);
    // 按安排顺序追加尚未确认的输入，不清空调用方输出。
    void collectPendingInputs(uint64_t confirmedFrame, std::vector<std::pair<uint64_t, PlayerInput>>& out) const;
    uint64_t scheduledThroughFrame() const { return m_scheduledThrough; }

private:
    // 每帧同步记入会话，再追加历史并按当前容量裁剪。
    void scheduleLocalInput(uint64_t frame, PlayerInput input, uint32_t localSlot, uint32_t delay,
                            uint32_t redundantInputFrames, rollback::RollbackSession& session);

    // 最新输入在尾部，包含尚未推进到的未来帧。
    std::deque<std::pair<uint64_t, PlayerInput>> m_pendingInputs;
    // 未采样帧继承的最近安排状态。
    PlayerInput m_lastScheduledInput;
    // 从最近一次重置起已连续安排到的生效帧，可能领先当前模拟。
    uint64_t m_scheduledThrough = 0;
};
}  // namespace mugen::sim::net
