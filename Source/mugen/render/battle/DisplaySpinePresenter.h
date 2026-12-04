#pragma once

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/sim/present/PresentationEvent.h"

#    include <memory>
#    include <vector>

NS_MG_BEGIN

class MgSkeletonAnimation;

// 屏幕演出：同组并发，全部完成后进入下一组；只使用渲染时间。
class DisplaySpinePresenter final
{
public:
    // 根节点必须位于镜头世界树之外；本类持有引用直到析构。
    explicit DisplaySpinePresenter(ax::Node& screenRoot);
    // 失效全部完成通知并摘除演出节点。
    ~DisplaySpinePresenter();

    // 节点与播放代次由单个控制器独占。
    DisplaySpinePresenter(const DisplaySpinePresenter&) = delete;
    DisplaySpinePresenter& operator=(const DisplaySpinePresenter&) = delete;

    // 新事件立即取消旧演出，按载荷分组播放。
    void consume(const sim::DisplaySpine& event);
    // 每个渲染帧调用一次，同时跟随可见视口变化；所有接口限渲染线程。
    void update(float delta);
    // 地图切换、场景退出时调用；析构也会清理。
    void clear();

private:
    // 回调只写弱引用标记，节点在 update 返回后回收。
    // 单个骨架及其一次性完成标记。
    struct Instance
    {
        // 控制器额外持有，避免外部摘除父节点后悬空。
        MgSkeletonAnimation* node = nullptr;
        // 每个实例独立完成，重复资源也分别计数。
        std::shared_ptr<bool> complete;
    };

    // 跳过空组与无资源占位；资源或动画缺失时终止整次演出。
    void startNextGroup();
    // 将可见视口中心换算到屏幕根节点坐标，不修改资源缩放。
    ax::Vec2 viewportCenter() const;
    // 先清除监听与轨道，再摘除父节点并释放持有引用。
    static void releaseNode(MgSkeletonAnimation* node);

    // 独立于镜头平移、震动和缩放的屏幕根节点。
    ax::Node& m_root;
    // 本轮按配置顺序排列的资源组。
    std::vector<std::vector<int32_t>> m_groups;
    // 下一待启动的组下标。
    size_t m_nextGroup = 0;
    // 当前组尚未回收的节点。
    std::vector<Instance> m_active;
    // 每轮独立令牌，取消时令全部旧回调失效；回调不捕获控制器。
    std::shared_ptr<char> m_generation;
};

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
