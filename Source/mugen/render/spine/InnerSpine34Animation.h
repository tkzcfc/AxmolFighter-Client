#pragma once

#include "mugen/render/spine/MgSpineRuntime.h"

#ifdef RUNTIME_IN_AXMOL
#    if MG_SPINE_USE_3_4

#        include "spine_3_4/SkeletonAnimation.h"

NS_MG_BEGIN

// 项目私有节点：借用有效骨架数据，由外层节点手动驱动更新。
class InnerSpine34Animation : public spine34::SkeletonAnimation
{
public:
    // 先建立可析构的骨架；渲染资源与动画状态由工厂随后 initialize。
    explicit InnerSpine34Animation(spSkeletonData* data);

    // 跳过运行时的自动调度，避免与外层 update 重复驱动。
    void onEnter() override;
    void onExit() override;
};

NS_MG_END

#    endif
#endif
