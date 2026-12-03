#pragma once

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/avatar/AvatarDesc.h"
#    include "mugen/avatar/PhantomPlayback.h"
#    include "mugen/render/spine/MgSkeletonAnimation.h"

#    include <memory>
#    include <vector>

NS_MG_BEGIN

class Avatar;

// 单个实体的随身幻影与定点地面幻影；不参与残影截图或模拟时间。
class AvatarPhantom final
{
public:
    // 描述已经过外观解析和配置校验，此处只加载对应的共享 Spine。
    explicit AvatarPhantom(const AvatarPhantomDesc& desc);
    // 使异步通知失效，清除所有节点和渲染计时。
    ~AvatarPhantom();

    // 控制器与异步令牌绑定，不复制节点所有权。
    AvatarPhantom(const AvatarPhantom&) = delete;
    AvatarPhantom& operator=(const AvatarPhantom&) = delete;

    // 随身节点跟随 Avatar，地面节点只记录本次生成时的 x/z 和朝向。
    void present(Avatar& avatar, ax::Node& groundLayer, sim::VisualRoleActivity activity,
                 float x, float z, float towardX, float renderDelta);

private:
    // 地面实例的完成回调只设置标记，不在 Spine 遍历时修改实例容器。
    struct Trail
    {
        // 本控制器和场景父节点各自持有一份引用。
        MgSkeletonAnimation* node = nullptr;
        // 回调通过弱引用写入，自身不持有控制器或实例地址。
        std::shared_ptr<bool> complete;
    };

    // 异步加载完成后才校验动画，避免把未就绪当成缺失。
    void onLoaded(MgSkeletonAnimation* node);
    // 切换随身动画，缺失时报告英文错误并停止本装备的后续生成。
    void syncFollowAnimation();
    // 从已经就绪的共享资源创建一次性地面动画。
    void spawnTrail(ax::Node& groundLayer, float x, float z, float towardX);
    // 手动推进已有实例，在 update 返回后回收自然完成的实例。
    void advanceTrails(float delta);
    // 在移除父节点引用前先清除回调，最后释放本控制器的引用。
    static void releaseNode(MgSkeletonAnimation* node);

    // 一次装备生命周期内不变的已解析描述。
    AvatarPhantomDesc m_desc;
    // 取消尚未到达的加载回调；回调在主线程沿用挂件的弱令牌模式。
    std::shared_ptr<char> m_loadToken;
    // 由本类 retain，加载后即持有，首个 present 才接入角色父节点。
    MgSkeletonAnimation* m_followNode = nullptr;
    // 随身非循环动画的完成标记。
    std::shared_ptr<bool> m_followComplete;
    // 当前真正提交给 Spine 的随身动画。
    PhantomFollowAnimation m_appliedFollow = PhantomFollowAnimation::Hidden;
    // 表现计时和活动切换；资源未就绪时不积累生成间隔。
    PhantomPlayback m_playback;
    // 与角色脱离、保留生成位置的地面实例。
    std::vector<Trail> m_trails;
    // 加载或动画失败后不反复创建节点，也不选择新动画兜底。
    bool m_failed = false;
};

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
