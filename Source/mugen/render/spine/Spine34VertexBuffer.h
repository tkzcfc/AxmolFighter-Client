#pragma once

#if MG_SPINE_USE_3_4

#    include <cstddef>

struct spSkeleton;

namespace mugen
{

// 当前插槽 attachment 写入 worldVertices 所需的 float 数，只取最大值。
struct Spine34VertexDemand
{
    std::size_t floatCount;
};

// 基类 _worldVertices 与独立 bounds scratch 共用的指针与容量。
struct Spine34VertexBuffer
{
    float* vertices;
    std::size_t capacity;
};

// vendor getBoundingBox 的 min/max 累加器，不使用引擎类型。
struct Spine34BoundsScratch
{
    float minX;
    float minY;
    float maxX;
    float maxY;
};

// 与 vendor Rect 对齐的平面盒：左下角加宽高。
struct Spine34BoundsRect
{
    float x;
    float y;
    float width;
    float height;
};

// 扫描骨架当前 slots 的 attachment；不累加、不走 skin。
Spine34VertexDemand spine34RequiredWorldVertexFloats(const spSkeleton* skeleton);

// 几何增长后的目标容量；仍够时保留，溢出时落到 required。
std::size_t spine34GrownWorldVertexCapacity(std::size_t capacity, std::size_t requiredFloats);

// 先分配成功再释放旧缓冲并提交指针与容量。
void spine34GrowWorldVertices(Spine34VertexBuffer& buffer, std::size_t requiredFloats);

// 还原成 vendor 的 FLT_MAX / -FLT_MAX 起点。
void spine34ResetBoundsScratch(Spine34BoundsScratch& scratch);

// 按 scaleX/scaleY 累加世界顶点，负缩放也走 min/max。
void spine34AccumulateWorldVertices(Spine34BoundsScratch& scratch,
                                    const float* vertices,
                                    int verticesCount,
                                    float scaleX,
                                    float scaleY);

// 空盒归零后加上 position，宽高为 max-min。
Spine34BoundsRect spine34FinishBounds(const Spine34BoundsScratch& scratch, float positionX, float positionY);

}  // namespace mugen

#endif
