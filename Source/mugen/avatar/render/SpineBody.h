#pragma once

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/avatar/AvatarDesc.h"
#    include "mugen/avatar/data/MotionMap.h"
#    include "mugen/render/spine/MgSkeletonAnimation.h"

#    include <array>
#    include <functional>
#    include <memory>

NS_MG_BEGIN

// Avatar 的加载方式（决定身体骨架数据的归属）
enum class AvatarLoadMode
{
    // 同步 + 共享缓存数据：返回即就绪，不可换装/嫁接（战斗单位、特效、固定外观展示）
    kSyncShared,
    // 异步 + 实例私有数据：就绪后浮现，可换装/嫁接（UI 角色预览）
    kAsyncExclusive,
};

// 角色身体骨架：加载、按绝对时间摆 pose、换装（atlas/皮肤）与挂件嫁接。
// 不是节点：骨架节点挂在 Avatar 下，由 Avatar 持有本对象
class SpineBody
{
public:
    // 身体资源加载完成时的通知回调。
    using LoadedCallback = std::function<void()>;

    // 创建附着到父节点的身体骨架控制对象。
    SpineBody(ax::Node* parent, const AvatarDesc& desc, AvatarLoadMode mode, bool deferred = false);
    // 释放身体骨架及其异步回调令牌。
    ~SpineBody();

    SpineBody(const SpineBody&)            = delete;
    SpineBody& operator=(const SpineBody&) = delete;

    // 开始加载；完成（成功或失败）时回调。同步模式在返回前回调
    void load(LoadedCallback callback);
    // 将已加载数据变成场景骨架节点，供远端角色按帧预算收尾。
    bool materializePending();
    // 禁止休眠身体在换装、嫁接或异步通知中重新求姿态。
    void setPoseEnabled(bool enabled) { m_poseEnabled = enabled; }

    // 返回身体是否就绪、是否使用私有数据及其节点。
    bool isReady() const { return m_node != nullptr; }
    // 身体加载或当前外观请求已失败；旧身体存在不能掩盖换装失败。
    bool hasSettledFailure() const { return (m_loadSettled && m_node == nullptr) || m_lookFailed; }
    // 在途身体/图集请求数；包含拥有者已销毁但管线尚未完成的请求，纯观察。
    static size_t pendingResourceRequests() noexcept;
    bool isExclusive() const { return m_mode == AvatarLoadMode::kAsyncExclusive; }
    MgSkeletonAnimation* node() const { return m_node; }
    // 当前请求的图集、皮肤与嫁接已应用；纯观察，不创建节点或改变姿态与显示状态。
    bool currentLookReady() const;

    // 换装（仅 exclusive）：atlas 列表变化时异步加载新 atlas 后应用；多次调用最新优先；未就绪时暂存
    void setLook(const std::vector<std::string>& atlases, const std::string& skin);
    // 挂件未齐时只准备图集，解除后在原节点上提交。
    void setLookBlocked(bool blocked);
    // 废弃尚未发布的图集和皮肤请求，保留已应用的节点状态。
    void cancelPendingLook();
    // 图集异步结算后通知宿主复核整套外观，独立于首次加载通知。
    void setAtlasCallback(LoadedCallback callback) { m_onAtlas = std::move(callback); }

    // 设置挂件嫁接（仅 exclusive）：donor 为空表示撤销；未就绪时暂存
    void setGraft(AvatarAccessorySlot slot, MgSkeletonDataPtr donor, const std::vector<std::string>* slotNames);

    // 动作切换后调用：下次 applyClip 恢复 setup pose 并强制重设轨道动画
    void resetClip();

    // 按绝对时间摆 pose（clip 内本地时间，超出 clip 时长冻末帧）
    void applyClip(size_t clipIndex, const MotionClip& clip, int localMs);

    // 设置身体可见性。
    void setVisible(bool visible);
    // 返回身体骨架的本地包围盒。
    ax::Rect bounds() const;

#    if _DEBUG
    // 只读校验并报告资源差异，返回本次报告数；不同实例独立校验。
    size_t validateMotion(const Motion& motion) const;
#    endif

private:
    // 身体的图集和皮肤组合。
    struct Look
    {
        std::vector<std::string> atlases;
        std::string skin;
    };

    // 单个挂件向身体插槽嫁接的数据状态。
    struct Graft
    {
        MgSkeletonDataPtr desired;
        MgSkeletonDataPtr applied;
        const std::vector<std::string>* slotNames = nullptr;
    };

    // 接收身体资源加载结果。
    void onLoaded(MgSkeletonAnimation* node);
    // 同步请求的外观与嫁接数据。
    void syncLook();
    // 图集与挂件均就绪后应用当前请求。
    void commitLook();
    void syncGrafts();
    // 以当前轨道时间重新摆 pose（setup pose 被重置后调用）
    void applyPose();

    // 父节点、加载方式、骨架路径、缩放和加载回调。
    ax::Node* m_parent;
    AvatarLoadMode m_mode;
    std::string m_skeleton;
    float m_scale;
    LoadedCallback m_onLoaded;
    LoadedCallback m_onAtlas;  // 图集结算通知。

    // 已创建的身体 Spine 节点。
    MgSkeletonAnimation* m_node = nullptr;
    // 远端异步加载只暂存数据，节点创建由表现层的帧预算触发。
    MgSkeletonDataPtr m_pendingData;
    bool m_deferred = false;
    // onLoaded 无论成败都置位；与空节点合起来表示已结算失败。
    bool m_loadSettled = false;
    // 仅属于当前外观请求；新请求清除，旧回调不能修改。
    bool m_lookFailed = false;
    bool m_poseEnabled = true;
    // 首次加载实际使用的外观，不能被加载期间的新请求覆盖。
    Look m_loadingLook;

    // 期望的外观
    Look m_requested;
    // 当前应用的外观
    Look m_applied;
    MgAtlasHandlePtr m_pendingAtlas;  // 尚未替换到骨架上的图集。
    bool m_lookBlocked = false;       // 等待同批挂件。
    bool m_hasAppliedLook = false;    // 已有完整外观时，皮肤失败也必须保留原图集。
    // 期望的外观序列号（每次 setLook 递增）
    uint32_t m_lookSeq = 0;

    // 各挂件槽位的嫁接状态。
    std::array<Graft, static_cast<size_t>(AvatarAccessorySlot::kCount)> m_grafts;

    // 当前动作片段索引、轨道状态和轨道时间。
    size_t m_clipIndex = static_cast<size_t>(-1);
    bool m_hasTrack    = false;
    // 静态骨架动画只采样零时刻，不改变共享动作时间轴。
    bool m_zeroDurationTrack = false;
    float m_trackSec   = 0.0f;
    // 下次进入新片段时恢复 setup pose；身体未就绪时保持，就绪后第一次 applyClip 消费
    bool m_resetPose = false;

    // 异步回调的生命周期令牌
    std::shared_ptr<char> m_token;
};

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
