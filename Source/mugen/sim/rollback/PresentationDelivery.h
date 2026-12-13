#pragma once

#include "mugen/sim/present/PresentationEvent.h"
#include <cstdint>
#include <set>
#include <vector>

namespace mugen::sim::rollback
{
// 待交付事件和去重键由会话持有，恢复世界快照不会撤销已交付的记录。
class PresentationDelivery
{
public:
    // 深度由会话在构造前完成归一化。
    explicit PresentationDelivery(uint32_t depth);
    // 空批次也复用对应环槽；不按年龄裁剪待交付事件。
    void collect(uint64_t frame, const std::vector<PresentationEvent>& events);
    // 稳定撤回未交付后缀，并以帧标签保护已复用的键集合。
    void retractFrom(uint64_t frame);
    // 消费确认保留键与帧标签。
    void clearPending() { m_eventsToPresent.clear(); }
    // 重新挂载或重同步后，原世界的待交付事件和去重键全部失效。
    void reset();
    // 只读借用保持到下一次交付状态修改。
    const std::vector<PresentationEvent>& events() const { return m_eventsToPresent; }

private:
    // 收集帧决定键环位置，不按事件帧重新分组。
    uint32_t presentationIndex(uint64_t afterFrame) const
    {
        return static_cast<uint32_t>(afterFrame % m_depth);
    }
    // 纠错可能改变此前帧的事件数量。用帧号、实体、帧内序号和载荷去重，避开全局 seq 的偏移。
    static uint64_t eventKey(const PresentationEvent& event);

    // 固定交付键环深度。
    uint32_t m_depth;
    // 已交付或待交付身份的每帧集合。
    std::vector<std::set<uint64_t>> m_presentedKeys;
    // 键集合当前所属帧。
    std::vector<uint64_t> m_presentedKeyFrame;
    // 按产生顺序保留的完整事件值。
    std::vector<PresentationEvent> m_eventsToPresent;
};
}  // namespace mugen::sim::rollback
