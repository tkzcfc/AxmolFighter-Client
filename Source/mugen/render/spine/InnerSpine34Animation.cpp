#include "mugen/render/spine/InnerSpine34Animation.h"

#ifdef RUNTIME_IN_AXMOL
#    if MG_SPINE_USE_3_4

#        include "spine_3_4/MeshAttachment.h"
#        include "spine_3_4/RegionAttachment.h"

NS_MG_BEGIN

InnerSpine34Animation::InnerSpine34Animation(spSkeletonData* data)
{
    // 基类默认构造未设置这些状态；initialize 抛出前必须已能安全析构。
    _ownsSkeletonData   = false;
    _worldVertices      = nullptr;
    _blendFunc          = ax::BlendFunc::ALPHA_PREMULTIPLIED;
    _premultipliedAlpha = true;
    setSkeletonData(data, false);
}

InnerSpine34Animation::~InnerSpine34Animation()
{
    delete[] m_boundsVertices.vertices;
    m_boundsVertices.vertices = nullptr;
    m_boundsVertices.capacity = 0;
}

void InnerSpine34Animation::onEnter()
{
    ax::Node::onEnter();
}

void InnerSpine34Animation::onExit()
{
    ax::Node::onExit();
}

void InnerSpine34Animation::growWorldVerticesForCurrentSlots()
{
    Spine34VertexBuffer buffer{_worldVertices, m_worldVerticesCapacity};
    spine34GrowWorldVertices(buffer, spine34RequiredWorldVertexFloats(_skeleton).floatCount);
    _worldVertices           = buffer.vertices;
    m_worldVerticesCapacity = buffer.capacity;
}

void InnerSpine34Animation::draw(ax::Renderer* renderer, const ax::Mat4& transform, uint32_t transformFlags)
{
    growWorldVerticesForCurrentSlots();
    SkeletonAnimation::draw(renderer, transform, transformFlags);
}

void InnerSpine34Animation::drawDebug(ax::Renderer* renderer, const ax::Mat4& transform, uint32_t transformFlags)
{
    growWorldVerticesForCurrentSlots();
    SkeletonAnimation::drawDebug(renderer, transform, transformFlags);
}

ax::Rect InnerSpine34Animation::getBoundingBox() const
{
    spine34GrowWorldVertices(m_boundsVertices, spine34RequiredWorldVertexFloats(_skeleton).floatCount);

    Spine34BoundsScratch scratch{};
    spine34ResetBoundsScratch(scratch);
    const float scaleX = getScaleX();
    const float scaleY = getScaleY();
    for (int i = 0; i < _skeleton->slotsCount; ++i)
    {
        spSlot* slot = _skeleton->slots[i];
        if (!slot->attachment)
            continue;
        int verticesCount = 0;
        if (slot->attachment->type == SP_ATTACHMENT_REGION)
        {
            auto* attachment = reinterpret_cast<spRegionAttachment*>(slot->attachment);
            spRegionAttachment_computeWorldVertices(attachment, slot->bone, m_boundsVertices.vertices);
            verticesCount = 8;
        }
        else if (slot->attachment->type == SP_ATTACHMENT_MESH)
        {
            auto* mesh = reinterpret_cast<spMeshAttachment*>(slot->attachment);
            spMeshAttachment_computeWorldVertices(mesh, slot, m_boundsVertices.vertices);
            verticesCount = mesh->super.worldVerticesLength;
        }
        else
            continue;
        spine34AccumulateWorldVertices(scratch, m_boundsVertices.vertices, verticesCount, scaleX, scaleY);
    }
    const ax::Vec2 position = getPosition();
    const auto bounds       = spine34FinishBounds(scratch, position.x, position.y);
    return ax::Rect(bounds.x, bounds.y, bounds.width, bounds.height);
}

NS_MG_END

#    endif
#endif
