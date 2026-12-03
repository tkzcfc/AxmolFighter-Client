#pragma once

#include "mugen/render/spine/Spine34VertexBuffer.h"
#include "spine_3_4/BoundingBoxAttachment.h"
#include "spine_3_4/extension.h"
#include "spine_3_4/spine.h"

#include <cstring>

namespace spine34_vertex_buffer_test
{

// 构造无贴图的区域附件，offset 由正式 updateOffset 填写。
inline spRegionAttachment* createRegion(const char* name)
{
    auto* region                 = spRegionAttachment_create(name);
    region->width                = 16;
    region->height               = 8;
    region->regionWidth          = 16;
    region->regionHeight         = 8;
    region->regionOriginalWidth  = 16;
    region->regionOriginalHeight = 8;
    spRegionAttachment_updateOffset(region);
    return region;
}

// 前三点放成右角三角形，避免全部 y=1 时首三角形共线。
inline void writeNonDegenerateTriangle(float* xy, int stride, int vertexCount)
{
    if (vertexCount < 3)
        return;
    xy[0]              = 0.0f;
    xy[1]              = 0.0f;
    xy[stride]         = 1.0f;
    xy[stride + 1]     = 0.0f;
    xy[stride * 2]     = 0.0f;
    xy[stride * 2 + 1] = 1.0f;
}

// 无权重网格：worldVerticesLength 即写入 float 数，verticesCount 与其相同。
inline spMeshAttachment* createUnweightedMesh(const char* name, int floatCount)
{
    auto* mesh                      = spMeshAttachment_create(name);
    mesh->super.worldVerticesLength = floatCount;
    mesh->super.verticesCount       = floatCount;
    mesh->super.vertices            = MALLOC(float, floatCount);
    for (int i = 0; i < floatCount; i += 2)
    {
        mesh->super.vertices[i]     = static_cast<float>(i / 2);
        mesh->super.vertices[i + 1] = 1.0f;
    }
    writeNonDegenerateTriangle(mesh->super.vertices, 2, floatCount / 2);
    mesh->trianglesCount = 3;
    mesh->triangles      = MALLOC(unsigned short, 3);
    mesh->triangles[0]   = 0;
    mesh->triangles[1]   = 1;
    mesh->triangles[2]   = floatCount >= 6 ? 2 : 0;
    mesh->regionU        = 0;
    mesh->regionV        = 0;
    mesh->regionU2       = 1;
    mesh->regionV2       = 1;
    mesh->regionUVs      = MALLOC(float, floatCount);
    std::memset(mesh->regionUVs, 0, sizeof(float) * static_cast<unsigned>(floatCount));
    writeNonDegenerateTriangle(mesh->regionUVs, 2, floatCount / 2);
    spMeshAttachment_updateUVs(mesh);
    return mesh;
}

// 单骨骼满权重网格：verticesCount 是 3*n，需求仍看 worldVerticesLength。
inline spMeshAttachment* createWeightedMesh(const char* name, int floatCount)
{
    auto* mesh                      = spMeshAttachment_create(name);
    const int vertexCount           = floatCount / 2;
    mesh->super.worldVerticesLength = floatCount;
    mesh->super.bonesCount          = vertexCount * 2;
    mesh->super.bones               = MALLOC(int, mesh->super.bonesCount);
    mesh->super.verticesCount       = vertexCount * 3;
    mesh->super.vertices            = MALLOC(float, mesh->super.verticesCount);
    for (int i = 0; i < vertexCount; ++i)
    {
        mesh->super.bones[i * 2]        = 1;
        mesh->super.bones[i * 2 + 1]    = 0;
        mesh->super.vertices[i * 3]     = static_cast<float>(i);
        mesh->super.vertices[i * 3 + 1] = 1.0f;
        mesh->super.vertices[i * 3 + 2] = 1.0f;
    }
    writeNonDegenerateTriangle(mesh->super.vertices, 3, vertexCount);
    mesh->trianglesCount = 3;
    mesh->triangles      = MALLOC(unsigned short, 3);
    mesh->triangles[0]   = 0;
    mesh->triangles[1]   = 1;
    mesh->triangles[2]   = vertexCount >= 3 ? 2 : 0;
    mesh->regionU        = 0;
    mesh->regionV        = 0;
    mesh->regionU2       = 1;
    mesh->regionV2       = 1;
    mesh->regionUVs      = MALLOC(float, floatCount);
    std::memset(mesh->regionUVs, 0, sizeof(float) * static_cast<unsigned>(floatCount));
    writeNonDegenerateTriangle(mesh->regionUVs, 2, vertexCount);
    spMeshAttachment_updateUVs(mesh);
    return mesh;
}

// 一根骨骼、默认一个插槽、default/large 皮肤，以及独立 donor 皮肤。
// slotCount>1 时多出的插槽用于 max/和 区分，不改默认单槽案例。
class SkeletonFixture
{
public:
    explicit SkeletonFixture(int slotCount = 1)
    {
        m_data             = spSkeletonData_create();
        m_data->bonesCount = 1;
        m_data->bones      = MALLOC(spBoneData*, 1);
        m_data->bones[0]   = spBoneData_create(0, "root", nullptr);
        m_data->slotsCount = slotCount;
        m_data->slots      = MALLOC(spSlotData*, slotCount);
        m_data->slots[0]   = spSlotData_create(0, "slot", m_data->bones[0]);
        spSlotData_setAttachmentName(m_data->slots[0], "small");
        if (slotCount > 1)
            m_data->slots[1] = spSlotData_create(1, "slot1", m_data->bones[0]);

        m_data->skinsCount  = 2;
        m_data->skins       = MALLOC(spSkin*, 2);
        m_data->skins[0]    = spSkin_create("default");
        m_data->skins[1]    = spSkin_create("large");
        m_data->defaultSkin = m_data->skins[0];

        spSkin_addAttachment(m_data->skins[0], 0, "region", &createRegion("region")->super);
        spSkin_addAttachment(m_data->skins[0], 0, "small", &createUnweightedMesh("small", 8)->super.super);
        spSkin_addAttachment(m_data->skins[0], 0, "mesh1000", &createUnweightedMesh("mesh1000", 1000)->super.super);
        spSkin_addAttachment(m_data->skins[0], 0, "mesh1002", &createUnweightedMesh("mesh1002", 1002)->super.super);
        spSkin_addAttachment(m_data->skins[0], 0, "mesh4096", &createUnweightedMesh("mesh4096", 4096)->super.super);
        spSkin_addAttachment(m_data->skins[0], 0, "weighted", &createWeightedMesh("weighted", 1002)->super.super);

        auto* parent = createUnweightedMesh("linked-parent", 1002);
        auto* child  = spMeshAttachment_create("linked-child");
        spMeshAttachment_setParentMesh(child, parent);
        spMeshAttachment_updateUVs(child);
        spSkin_addAttachment(m_data->skins[0], 0, "linked-parent", &parent->super.super);
        spSkin_addAttachment(m_data->skins[0], 0, "linked-child", &child->super.super);

        auto* bounds                 = spBoundingBoxAttachment_create("bounds");
        bounds->super.worldVerticesLength = 4096;
        spSkin_addAttachment(m_data->skins[0], 0, "bounds", &bounds->super.super);

        if (slotCount > 1)
        {
            spSkin_addAttachment(m_data->skins[0], 1, "region", &createRegion("region-s1")->super);
            spSkin_addAttachment(m_data->skins[0], 1, "mesh1000",
                                 &createUnweightedMesh("mesh1000-s1", 1000)->super.super);
            spSkin_addAttachment(m_data->skins[0], 1, "mesh1002",
                                 &createUnweightedMesh("mesh1002-s1", 1002)->super.super);
        }

        spSkin_addAttachment(m_data->skins[1], 0, "small", &createUnweightedMesh("small-large", 1002)->super.super);

        m_donor             = spSkeletonData_create();
        m_donor->skinsCount = 1;
        m_donor->skins      = MALLOC(spSkin*, 1);
        m_donor->skins[0]   = spSkin_create("donor");
        m_donor->defaultSkin = m_donor->skins[0];
        spSkin_addAttachment(m_donor->skins[0], 0, "small", &createUnweightedMesh("small-donor", 1002)->super.super);

        m_skeleton = spSkeleton_create(m_data);
        spSkeleton_updateWorldTransform(m_skeleton);
    }

    ~SkeletonFixture()
    {
        if (m_skeleton)
            spSkeleton_dispose(m_skeleton);
        m_skeleton = nullptr;
        if (m_data)
            spSkeletonData_dispose(m_data);
        m_data = nullptr;
        if (m_donor)
            spSkeletonData_dispose(m_donor);
        m_donor = nullptr;
    }

    SkeletonFixture(const SkeletonFixture&)            = delete;
    SkeletonFixture& operator=(const SkeletonFixture&) = delete;

    spSkeletonData* data() const { return m_data; }
    spSkeleton* skeleton() const { return m_skeleton; }
    spSkin* donorSkin() const { return m_donor->defaultSkin; }

    spAttachment* defaultAttachment(const char* name, int slotIndex = 0) const
    {
        return spSkin_getAttachment(m_data->defaultSkin, slotIndex, name);
    }

    void attach(const char* name, int slotIndex = 0)
    {
        spSlot_setAttachment(m_skeleton->slots[slotIndex], defaultAttachment(name, slotIndex));
    }

    void clearAttachment() { spSlot_setAttachment(m_skeleton->slots[0], nullptr); }

    void setSkin(const char* name)
    {
        spSkeleton_setSkinByName(m_skeleton, name);
        spSkeleton_setSlotsToSetupPose(m_skeleton);
        spSkeleton_updateWorldTransform(m_skeleton);
    }

    void graftSmallFromDonor()
    {
        spSkin_replaceAttachment(m_data->defaultSkin, "small", m_donor->defaultSkin);
        spSkeleton_setSlotsToSetupPose(m_skeleton);
        spSkeleton_updateWorldTransform(m_skeleton);
    }

private:
    spSkeletonData* m_data     = nullptr;  // 被测骨架数据，含 default/large。
    spSkeletonData* m_donor    = nullptr;  // 嫁接 donor，必须晚于 m_data 释放。
    spSkeleton* m_skeleton     = nullptr;  // 当前 slots 上的运行时骨架。
};

inline void fillSentinel(mugen::Spine34VertexBuffer& buffer, float value)
{
    for (std::size_t i = 0; i < buffer.capacity; ++i)
        buffer.vertices[i] = value;
}

inline mugen::Spine34BoundsRect boundsFromCurrentAttachment(spSkeleton* skeleton,
                                                            float scaleX,
                                                            float scaleY,
                                                            float positionX,
                                                            float positionY)
{
    mugen::Spine34VertexBuffer buffer{};
    mugen::spine34GrowWorldVertices(buffer, mugen::spine34RequiredWorldVertexFloats(skeleton).floatCount);
    mugen::Spine34BoundsScratch scratch{};
    mugen::spine34ResetBoundsScratch(scratch);
    spSlot* slot = skeleton->slots[0];
    if (slot->attachment)
    {
        int verticesCount = 0;
        if (slot->attachment->type == SP_ATTACHMENT_REGION)
        {
            spRegionAttachment_computeWorldVertices(reinterpret_cast<spRegionAttachment*>(slot->attachment),
                                                    slot->bone, buffer.vertices);
            verticesCount = 8;
        }
        else if (slot->attachment->type == SP_ATTACHMENT_MESH)
        {
            auto* mesh = reinterpret_cast<spMeshAttachment*>(slot->attachment);
            spMeshAttachment_computeWorldVertices(mesh, slot, buffer.vertices);
            verticesCount = mesh->super.worldVerticesLength;
        }
        if (verticesCount > 0)
            mugen::spine34AccumulateWorldVertices(scratch, buffer.vertices, verticesCount, scaleX, scaleY);
    }
    const auto bounds = mugen::spine34FinishBounds(scratch, positionX, positionY);
    delete[] buffer.vertices;
    return bounds;
}

}  // namespace spine34_vertex_buffer_test
