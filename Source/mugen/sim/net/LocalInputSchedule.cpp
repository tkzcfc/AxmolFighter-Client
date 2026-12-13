#include "LocalInputSchedule.h"
#include "mugen/sim/rollback/RollbackSession.h"

namespace mugen::sim::net
{
void LocalInputSchedule::reset(uint64_t frame, PlayerInput baseline)
{
    m_pendingInputs.clear();
    m_scheduledThrough = frame;
    m_lastScheduledInput = std::move(baseline);
}

void LocalInputSchedule::scheduleLocalInput(uint64_t frame, PlayerInput input, uint32_t localSlot, uint32_t delay,
                                           uint32_t redundantInputFrames, rollback::RollbackSession& session)
{
    input.slot           = localSlot;
    m_lastScheduledInput = input;
    session.addLocalInput(frame, input);
    m_pendingInputs.emplace_back(frame, std::move(input));
    m_scheduledThrough = frame;
    // 环内含 D 个尚未推进到的未来帧，保证已推进帧的冗余重发数量不变。
    while (m_pendingInputs.size() > redundantInputFrames + delay)
        m_pendingInputs.pop_front();
}

void LocalInputSchedule::submit(uint64_t frame, std::optional<PlayerInput> input, uint32_t localSlot, uint32_t delay,
                               uint32_t redundantInputFrames, rollback::RollbackSession& session)
{
    const uint64_t slot = frame + delay;
    // 延迟减小时，前一次采样可能已占用本次的生效帧，继续沿用原输入。
    if (slot <= m_scheduledThrough)
        return;
    // 延迟增大后补齐状态不变的帧，不重复边沿与迟到步骤。
    for (uint64_t gap = m_scheduledThrough + 1; gap < slot; ++gap)
        scheduleLocalInput(gap, unchangedInput(m_lastScheduledInput), localSlot, delay, redundantInputFrames, session);
    scheduleLocalInput(slot, input ? std::move(*input) : unchangedInput(m_lastScheduledInput),
                       localSlot, delay, redundantInputFrames, session);
}

void LocalInputSchedule::collectPendingInputs(uint64_t confirmedFrame,
                                             std::vector<std::pair<uint64_t, PlayerInput>>& out) const
{
    for (const auto& entry : m_pendingInputs)
        if (entry.first > confirmedFrame)
            out.push_back(entry);
}
}  // namespace mugen::sim::net
