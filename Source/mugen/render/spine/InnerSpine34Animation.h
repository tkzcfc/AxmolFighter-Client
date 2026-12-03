#pragma once

#include "mugen/render/spine/MgSpineRuntime.h"

#ifdef RUNTIME_IN_AXMOL
#    if MG_SPINE_USE_3_4

#        include "mugen/render/spine/Spine34VertexBuffer.h"
#        include "spine_3_4/SkeletonAnimation.h"

NS_MG_BEGIN

// 项目私有节点：借用有效骨架数据，由外层节点手动驱动更新。
class InnerSpine34Animation : public spine34::SkeletonAnimation
{
public:
    // 先建立可析构的骨架；渲染资源与动画状态由工厂随后 initialize。
    explicit InnerSpine34Animation(spSkeletonData* data);
    ~InnerSpine34Animation() override;

    // 跳过运行时的自动调度，避免与外层 update 重复驱动。
    void onEnter() override;
    void onExit() override;

    // 每次绘制前按当前插槽最大顶点需求增长基类缓冲，再交给原生绘制。
    void draw(ax::Renderer* renderer, const ax::Mat4& transform, uint32_t transformFlags) override;
    void drawDebug(ax::Renderer* renderer, const ax::Mat4& transform, uint32_t transformFlags) override;
    ax::Rect getBoundingBox() const override;

private:
    // 扫描当前 slots 后增长 _worldVertices；容量从 0 起，首次消费替换基类原数组。
    void growWorldVerticesForCurrentSlots();

    // 跟踪基类非 mutable 缓冲的已提交容量，避免 const_cast。
    std::size_t m_worldVerticesCapacity = 0;
    // const getBoundingBox 专用 scratch，不改写基类 _worldVertices。
    mutable Spine34VertexBuffer m_boundsVertices{};
};

NS_MG_END

#    endif
#endif
