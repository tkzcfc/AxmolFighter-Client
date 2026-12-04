#pragma once

#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/view/WorldView.h"

#include <vector>

namespace gameui
{

// 本地模式在下一 tick 清空世界事件前保留副本，直到本次渲染交付完毕。
class LocalPresentationBatch
{
public:
    // 仅在引导完成或每次 tick 后调用一次，保持原始帧号、顺序与载荷。
    void collect(const mugen::sim::World& world)
    {
        const auto& events = mugen::sim::view::worldEvents(world);
        m_events.insert(m_events.end(), events.begin(), events.end());
    }

    const std::vector<mugen::sim::PresentationEvent>& events() const { return m_events; }

    // 呈现后以及初始化、退出边界都清空，零 tick 的渲染不重新收集世界事件。
    void clear() { m_events.clear(); }

private:
    // 按 tick 先后、帧内原始顺序排列的待交付批次。
    std::vector<mugen::sim::PresentationEvent> m_events;
};

}  // namespace gameui
