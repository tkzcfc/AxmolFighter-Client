#pragma once
#include "mugen/sim/World.h"
#include <cstdint>
#include <vector>

namespace mugen::sim::rollback
{
// 环形存储各帧结束后的世界副本。挂载和重同步时存入基线，逐帧推进时在 tick 前留档。
class SnapshotHistory
{
public:
    // 深度由会话归一化，与预测和表现环使用相同窗口。
    explicit SnapshotHistory(uint32_t depth);
    uint64_t minimumFrame() const { return m_minimumFrame; }
    // 挂载或重同步时重设下界，旧槽位即使仍有数据也不再可读。
    void setMinimumFrame(uint64_t frame) { m_minimumFrame = frame; }
    // 保存排除瞬态状态的世界克隆。
    void store(uint64_t afterFrame, const World& world);
    // 取环内最早保留帧和已有下界中的较晚者，防止读到复位前的世界。
    void advanceMinimum(uint64_t currentFrame);
    // 可读区间为 [minimumFrame, currentFrame)，不含会话持有的当前帧。
    bool available(uint64_t afterFrame, uint64_t currentFrame) const;
    // 调用方先确认可用性，再读取保留状态。
    uint64_t hashAt(uint64_t afterFrame) const;
    // 调用方先确认可用性。恢复按值复制，同一份历史仍可重复读取。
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
