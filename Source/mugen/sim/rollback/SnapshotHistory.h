#pragma once
#include "mugen/sim/World.h"
#include <cstdint>
#include <vector>

namespace mugen::sim::rollback
{
// 非反射的快照环；复位只改变可用范围，保留各槽位已有分配。
class SnapshotHistory
{
public:
    // 深度由会话归一化，与预测和表现环使用相同窗口。
    explicit SnapshotHistory(uint32_t depth);
    uint64_t minimumFrame() const { return m_minimumFrame; }
    // 不清空槽位，保持两种会话复位路径各自的存储顺序。
    void setMinimumFrame(uint64_t frame) { m_minimumFrame = frame; }
    // 保存排除瞬态状态的世界克隆。
    void store(uint64_t afterFrame, const World& world);
    // 推进窗口下界，但不越过最近的复位点。
    void advanceMinimum(uint64_t currentFrame);
    // 可用性仅由会话当前帧和窗口下界决定。
    bool available(uint64_t afterFrame, uint64_t currentFrame) const;
    // 调用方先确认可用性，再读取保留状态。
    uint64_t hashAt(uint64_t afterFrame) const;
    // 从已有克隆复制恢复，保留原来的 World 复制语义。
    void restore(uint64_t afterFrame, World& world) const;

private:
    // 快照槽位与表现事件键环独立。
    uint32_t index(uint64_t afterFrame) const;
    // 固定的归一化窗口深度。
    uint32_t m_depth;
    // 槽位内容直到覆盖或销毁才释放。
    std::vector<World> m_snapshots;
    // 当前允许读取的最早帧。
    uint64_t m_minimumFrame = 0;
};
}  // namespace mugen::sim::rollback
