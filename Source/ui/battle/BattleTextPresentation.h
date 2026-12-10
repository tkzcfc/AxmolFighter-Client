#pragma once

#include "mugen/core/ecs/Entity.h"

#include <memory>
#include <span>

namespace fairygui
{
class GComponent;
}

namespace mugen::sim
{
struct PresentationEvent;
}

namespace gameui
{

// 借用 HUD 的文字节点；队列、文本副本与时钟只属于本次 HUD 生命周期。
class BattleTextPresentation final
{
public:
    // 独立尝试三个文本域，不依赖稍后到达的表现事件。
    explicit BattleTextPresentation(fairygui::GComponent& component);
    // 必须先于借用的节点与包销毁。
    ~BattleTextPresentation();

    BattleTextPresentation(const BattleTextPresentation&) = delete;
    BattleTextPresentation& operator=(const BattleTextPresentation&) = delete;

    // 仅接收已经通过房间与帧过滤的有序批次，不重新读取世界事件。
    void accept(std::span<const mugen::sim::PresentationEvent> events, mugen::Entity localPlayer);
    // 揭幕之后由 HUD 以真实秒数推进，不受模拟暂停或慢放影响。
    void update(double delta);
    // 清理活动显示及队列，保留本次构造载入的独立文本域。
    void clear();

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace gameui
