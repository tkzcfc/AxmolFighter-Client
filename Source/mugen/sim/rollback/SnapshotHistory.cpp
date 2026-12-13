#include "SnapshotHistory.h"
#include <algorithm>

namespace mugen::sim::rollback
{
SnapshotHistory::SnapshotHistory(uint32_t depth) : m_depth(depth), m_snapshots(depth) {}

uint32_t SnapshotHistory::index(uint64_t afterFrame) const
{
    // 相隔一个窗口的帧共用环槽，仅凭下标无法判断快照是否仍可用。
    return static_cast<uint32_t>(afterFrame % m_depth);
}

void SnapshotHistory::store(uint64_t afterFrame, const World& world)
{
    m_snapshots[index(afterFrame)] = world.clone();
}

void SnapshotHistory::advanceMinimum(uint64_t currentFrame)
{
    const uint64_t ringMin = currentFrame >= m_depth ? currentFrame - m_depth : 0;
    m_minimumFrame = std::max(m_minimumFrame, ringMin);
}

bool SnapshotHistory::available(uint64_t afterFrame, uint64_t currentFrame) const
{
    return afterFrame < currentFrame && afterFrame >= m_minimumFrame;
}

uint64_t SnapshotHistory::hashAt(uint64_t afterFrame) const
{
    return m_snapshots[index(afterFrame)].hash();
}

void SnapshotHistory::restore(uint64_t afterFrame, World& world) const
{
    world = m_snapshots[index(afterFrame)];
}
}  // namespace mugen::sim::rollback
