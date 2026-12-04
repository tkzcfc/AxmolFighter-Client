#pragma once

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/sim/view/WorldView.h"

#    include <array>
#    include <memory>

namespace fairygui
{
class GComponent;
}

NS_MG_BEGIN

class MgSkeletonAnimation;

// 首领警告的屏幕覆盖演出；发生身份与绝对进度只读取权威视图。
class BossWarningPresenter final
{
public:
    // 上下文根节点属于当前战斗屏幕，而非随相机移动的世界容器。
    explicit BossWarningPresenter(ax::Node& screenRoot);
    // 先使异步加载失效，再释放覆盖层与骨架。
    ~BossWarningPresenter();

    // 节点和加载代次仅由本实例拥有。
    BossWarningPresenter(const BossWarningPresenter&) = delete;
    BossWarningPresenter& operator=(const BossWarningPresenter&) = delete;

    // 两条表现入口都需调用；空事件列表、尾段与回退均由此恢复。
    void reconcile(const sim::BossWarningView& view);
    // 换图与场景退出前取消加载并清除全部演出节点。
    void clear();

private:
    // 三个独立的一次性动画；结束仅隐藏，不控制模拟解锁。
    struct Track
    {
        // 共享资源表标识。
        int32_t resourceId = 0;
        // 本轨道的动画名。
        std::string animation;
        // 独立持有，外部摘除父节点也不使指针悬空。
        MgSkeletonAnimation* node = nullptr;
        // 真实资源动画时长，与阻塞时长无关。
        float durationSeconds = 0.0f;
    };

    // 只比较发生与资源绑定，不把经过帧数或阻塞状态当成新发生。
    bool sameOccurrence(const sim::BossWarningView& view) const;
    // 按背景、角色、前景顺序提交共享缓存异步请求。
    void loadTracks();
    // 加载完成立即定位到最近一次权威进度，不从零补播。
    void acceptTrack(size_t index, MgSkeletonAnimation* node);
    // 绝对时间求姿态；回退先恢复 setup pose，避免留下较晚的插槽状态。
    void applyPose(Track& track, bool rewind);
    // 在真实 FairyGUI 根下使用 HUD 之上的覆盖层，独立节点测试沿用传入根。
    void placeOverlay();

    // 当前战斗屏幕的生命周期与可见性上下文。
    ax::Node& m_context;
    // 不缩放的底部居中锚点，独立持有到析构。
    ax::Node& m_root;
    // 真实客户端的覆盖容器；无 FairyGUI 上下文时不存在。
    fairygui::GComponent* m_cover = nullptr;
    // 最近采用的完整视图，异步回调读取其中的当前进度。
    sim::BossWarningView m_view;
    // 按实际绘制顺序排列的独立动画。
    std::array<Track, 3> m_tracks;
    // 每次发生独立令牌；清除和析构使全部旧加载回调失效。
    std::shared_ptr<char> m_generation;
};

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
