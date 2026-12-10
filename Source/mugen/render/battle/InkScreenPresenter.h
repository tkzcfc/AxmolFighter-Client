#pragma once

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/sim/present/PresentationEvent.h"

#    include <memory>

NS_MG_BEGIN

class MgSkeletonAnimation;

// 墨汁屏单次演出，仅由渲染时间推进，独占当前发生的节点与完成通知。
class InkScreenPresenter final
{
public:
    // 根节点位于镜头世界树之外，持有引用直到本拥有者析构。
    explicit InkScreenPresenter(ax::Node& screenRoot);
    // 先使完成通知失效，再释放演出与根节点引用。
    ~InkScreenPresenter();

    // 节点生命周期和播放代次不能由多个拥有者共享。
    InkScreenPresenter(const InkScreenPresenter&) = delete;
    InkScreenPresenter& operator=(const InkScreenPresenter&) = delete;

    // 资源与动画验证成功后才替换当前发生，无效事实不表示停止。
    void consume(const sim::InkScreen& event);
    // 每次呈现只调用一次；零时间仍重算当前视口中心。
    void update(float renderDelta);
    // 房间释放与退出时只摘除本拥有者的节点。
    void clear();

private:
    // 可见视口的中心转换到屏幕根坐标，包含所有祖先变换。
    ax::Vec2 viewportCenter() const;

    // 与其它屏幕演出共享根节点，不清理兄弟节点。
    ax::Node& m_root;
    // 额外持有当前骨架，父节点被外部摘除也不会留下悬空指针。
    MgSkeletonAnimation* m_node = nullptr;
    // 回调只写本次发生的标记，骨架求姿态返回后才回收节点。
    std::shared_ptr<bool> m_complete;
    // 取消或替换使旧回调失效，回调不捕获控制器。
    std::shared_ptr<char> m_generation;
};

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
