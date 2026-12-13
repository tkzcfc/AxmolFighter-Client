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
// 本地输入的不可改写安排与有序冗余历史；调用时传入会话及当前策略值。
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
    // 此前每个帧号均已恰好安排一次的最大帧号。
    uint64_t m_scheduledThrough = 0;
};
}  // namespace mugen::sim::net
