#include "mugen/render/spine/Spine34VertexBuffer.h"

#if MG_SPINE_USE_3_4

#    include "spine_3_4/MeshAttachment.h"
#    include "spine_3_4/Skeleton.h"

#    include <algorithm>
#    include <cfloat>
#    include <limits>

namespace mugen
{

Spine34VertexDemand spine34RequiredWorldVertexFloats(const spSkeleton* skeleton)
{
    Spine34VertexDemand demand{0};
    for (int i = 0; i < skeleton->slotsCount; ++i)
    {
        const spSlot* slot = skeleton->slots[i];
        if (!slot->attachment)
            continue;

        std::size_t floatCount = 0;
        switch (slot->attachment->type)
        {
        case SP_ATTACHMENT_REGION:
            floatCount = 8;
            break;
        case SP_ATTACHMENT_MESH:
            floatCount = static_cast<std::size_t>(
                reinterpret_cast<const spMeshAttachment*>(slot->attachment)->super.worldVerticesLength);
            break;
        case SP_ATTACHMENT_LINKED_MESH:
        case SP_ATTACHMENT_BOUNDING_BOX:
        case SP_ATTACHMENT_PATH:
            break;
        }
        if (floatCount > demand.floatCount)
            demand.floatCount = floatCount;
    }
    return demand;
}

std::size_t spine34GrownWorldVertexCapacity(std::size_t capacity, std::size_t requiredFloats)
{
    if (requiredFloats <= capacity)
        return capacity;
    if (capacity == 0)
        return requiredFloats;

    std::size_t grown = capacity;
    while (grown < requiredFloats)
    {
        if (grown > std::numeric_limits<std::size_t>::max() / 2)
            return requiredFloats;
        grown *= 2;
    }
    return grown;
}

void spine34GrowWorldVertices(Spine34VertexBuffer& buffer, std::size_t requiredFloats)
{
    const std::size_t grown = spine34GrownWorldVertexCapacity(buffer.capacity, requiredFloats);
    if (grown == buffer.capacity)
        return;

    float* next = new float[grown];
    delete[] buffer.vertices;
    buffer.vertices = next;
    buffer.capacity = grown;
}

void spine34ResetBoundsScratch(Spine34BoundsScratch& scratch)
{
    scratch.minX = FLT_MAX;
    scratch.minY = FLT_MAX;
    scratch.maxX = -FLT_MAX;
    scratch.maxY = -FLT_MAX;
}

void spine34AccumulateWorldVertices(Spine34BoundsScratch& scratch,
                                    const float* vertices,
                                    int verticesCount,
                                    float scaleX,
                                    float scaleY)
{
    for (int i = 0; i < verticesCount; i += 2)
    {
        const float x = vertices[i] * scaleX;
        const float y = vertices[i + 1] * scaleY;
        scratch.minX  = std::min(scratch.minX, x);
        scratch.minY  = std::min(scratch.minY, y);
        scratch.maxX  = std::max(scratch.maxX, x);
        scratch.maxY  = std::max(scratch.maxY, y);
    }
}

Spine34BoundsRect spine34FinishBounds(const Spine34BoundsScratch& scratch, float positionX, float positionY)
{
    float minX = scratch.minX;
    float minY = scratch.minY;
    float maxX = scratch.maxX;
    float maxY = scratch.maxY;
    if (minX == FLT_MAX)
        minX = minY = maxX = maxY = 0;
    return Spine34BoundsRect{positionX + minX, positionY + minY, maxX - minX, maxY - minY};
}

}  // namespace mugen

#endif
