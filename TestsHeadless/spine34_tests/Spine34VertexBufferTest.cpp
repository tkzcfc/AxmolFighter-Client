#include "doctest.h"
#include "Spine34VertexBufferTestSupport.h"

#include <limits>
#include <vector>

using mugen::spine34GrownWorldVertexCapacity;
using mugen::spine34GrowWorldVertices;
using mugen::spine34RequiredWorldVertexFloats;
using mugen::Spine34VertexBuffer;
using spine34_vertex_buffer_test::fillSentinel;
using spine34_vertex_buffer_test::SkeletonFixture;

namespace
{
constexpr float kSentinel = 9999.0f;

void checkCompute(spSkeleton* skeleton, int expectedFloats, int slotIndex = 0)
{
    auto* slot       = skeleton->slots[slotIndex];
    auto* mesh       = reinterpret_cast<spMeshAttachment*>(slot->attachment);
    REQUIRE(mesh != nullptr);
    REQUIRE(mesh->super.worldVerticesLength == expectedFloats);
    REQUIRE(mesh->rendererObject == nullptr);

    const auto demand = spine34RequiredWorldVertexFloats(skeleton);
    CHECK(demand.floatCount == static_cast<std::size_t>(expectedFloats));

    Spine34VertexBuffer buffer{};
    spine34GrowWorldVertices(buffer, demand.floatCount);
    REQUIRE(buffer.vertices != nullptr);
    REQUIRE(buffer.capacity >= demand.floatCount);
    fillSentinel(buffer, kSentinel);
    spMeshAttachment_computeWorldVertices(mesh, slot, buffer.vertices);

    const bool weighted = mesh->super.bones != nullptr;
    for (int i = 0; i < expectedFloats; i += 2)
    {
        const float localX = weighted ? mesh->super.vertices[(i / 2) * 3] : mesh->super.vertices[i];
        const float localY = weighted ? mesh->super.vertices[(i / 2) * 3 + 1] : mesh->super.vertices[i + 1];
        CHECK(buffer.vertices[i] == doctest::Approx(localX));
        CHECK(buffer.vertices[i + 1] == doctest::Approx(localY));
    }
    if (buffer.capacity > static_cast<std::size_t>(expectedFloats))
        CHECK(buffer.vertices[expectedFloats] == doctest::Approx(kSentinel));
    delete[] buffer.vertices;
}

}  // namespace

TEST_SUITE("Spine34VertexBuffer")
{
    TEST_CASE("demand uses max current slot attachment floats")
    {
        SkeletonFixture fixture;
        auto* skeleton = fixture.skeleton();

        fixture.clearAttachment();
        CHECK(spine34RequiredWorldVertexFloats(skeleton).floatCount == 0);

        fixture.attach("region");
        CHECK(spine34RequiredWorldVertexFloats(skeleton).floatCount == 8);
        CHECK(reinterpret_cast<spRegionAttachment*>(skeleton->slots[0]->attachment)->rendererObject == nullptr);

        fixture.attach("mesh1000");
        CHECK(spine34RequiredWorldVertexFloats(skeleton).floatCount == 1000);

        fixture.attach("mesh1002");
        CHECK(spine34RequiredWorldVertexFloats(skeleton).floatCount == 1002);

        fixture.attach("mesh4096");
        CHECK(spine34RequiredWorldVertexFloats(skeleton).floatCount == 4096);

        fixture.attach("weighted");
        auto* weighted = reinterpret_cast<spMeshAttachment*>(skeleton->slots[0]->attachment);
        CHECK(weighted->super.verticesCount == 1503);
        CHECK(spine34RequiredWorldVertexFloats(skeleton).floatCount == 1002);

        fixture.attach("linked-child");
        auto* child = reinterpret_cast<spMeshAttachment*>(skeleton->slots[0]->attachment);
        CHECK(child->super.super.type == SP_ATTACHMENT_MESH);
        CHECK(child->parentMesh != nullptr);
        CHECK(child->super.worldVerticesLength == 1002);
        CHECK(spine34RequiredWorldVertexFloats(skeleton).floatCount == 1002);

        fixture.attach("region");
        CHECK(spine34RequiredWorldVertexFloats(skeleton).floatCount == 8);

        fixture.attach("bounds");
        CHECK(spine34RequiredWorldVertexFloats(skeleton).floatCount == 0);

        SkeletonFixture twoSlots(2);
        auto* dual = twoSlots.skeleton();
        twoSlots.attach("region", 0);
        twoSlots.attach("mesh1000", 1);
        CHECK(dual->slotsCount == 2);
        CHECK(dual->slots[0]->attachment->type == SP_ATTACHMENT_REGION);
        CHECK(dual->slots[1]->attachment->type == SP_ATTACHMENT_MESH);
        CHECK(spine34RequiredWorldVertexFloats(dual).floatCount == 1000);
        checkCompute(dual, 1000, 1);

        twoSlots.attach("mesh1002", 1);
        CHECK(spine34RequiredWorldVertexFloats(dual).floatCount == 1002);
        checkCompute(dual, 1002, 1);
    }

    TEST_CASE("grow retains capacity until required exceeds it")
    {
        CHECK(spine34GrownWorldVertexCapacity(0, 8) == 8);
        CHECK(spine34GrownWorldVertexCapacity(8, 8) == 8);
        CHECK(spine34GrownWorldVertexCapacity(8, 1000) == 1024);
        CHECK(spine34GrownWorldVertexCapacity(1024, 1002) == 1024);
        CHECK(spine34GrownWorldVertexCapacity(1024, 4096) == 4096);

        const auto half = std::numeric_limits<std::size_t>::max() / 2 + 1;
        CHECK(spine34GrownWorldVertexCapacity(half, half + 1) == half + 1);

        Spine34VertexBuffer buffer{};
        spine34GrowWorldVertices(buffer, 8);
        REQUIRE(buffer.capacity == 8);
        float* first = buffer.vertices;
        fillSentinel(buffer, kSentinel);
        spine34GrowWorldVertices(buffer, 8);
        CHECK(buffer.vertices == first);
        CHECK(buffer.capacity == 8);
        CHECK(buffer.vertices[7] == doctest::Approx(kSentinel));

        spine34GrowWorldVertices(buffer, 1000);
        CHECK(buffer.vertices != first);
        CHECK(buffer.capacity == 1024);
        float* grown = buffer.vertices;
        fillSentinel(buffer, kSentinel);
        spine34GrowWorldVertices(buffer, 1002);
        CHECK(buffer.vertices == grown);
        CHECK(buffer.capacity == 1024);
        CHECK(buffer.vertices[1002] == doctest::Approx(kSentinel));

        spine34GrowWorldVertices(buffer, 4096);
        CHECK(buffer.capacity == 4096);
        CHECK(buffer.vertices != grown);
        delete[] buffer.vertices;
    }

    TEST_CASE("computeWorldVertices writes unweighted weighted and linked meshes")
    {
        SkeletonFixture fixture;
        fixture.attach("mesh1000");
        checkCompute(fixture.skeleton(), 1000);
        fixture.attach("mesh1002");
        checkCompute(fixture.skeleton(), 1002);
        fixture.attach("mesh4096");
        checkCompute(fixture.skeleton(), 4096);
        fixture.attach("weighted");
        checkCompute(fixture.skeleton(), 1002);
        fixture.attach("linked-child");
        checkCompute(fixture.skeleton(), 1002);
    }

    TEST_CASE("skin switch and donor graft take effect on first consume")
    {
        SkeletonFixture fixture;
        CHECK(spine34RequiredWorldVertexFloats(fixture.skeleton()).floatCount == 8);

        fixture.setSkin("large");
        CHECK(spine34RequiredWorldVertexFloats(fixture.skeleton()).floatCount == 1002);
        checkCompute(fixture.skeleton(), 1002);

        SkeletonFixture grafted;
        CHECK(spine34RequiredWorldVertexFloats(grafted.skeleton()).floatCount == 8);
        grafted.graftSmallFromDonor();
        CHECK(grafted.skeleton()->slots[0]->attachment ==
              spSkin_getAttachment(grafted.donorSkin(), -1, "small"));
        CHECK(spine34RequiredWorldVertexFloats(grafted.skeleton()).floatCount == 1002);
        checkCompute(grafted.skeleton(), 1002);
    }

    TEST_CASE("bounds helper keeps scale negative scale position and empty rect")
    {
        using mugen::spine34AccumulateWorldVertices;
        using mugen::spine34FinishBounds;
        using mugen::spine34ResetBoundsScratch;
        using mugen::Spine34BoundsScratch;

        Spine34BoundsScratch scratch{};
        spine34ResetBoundsScratch(scratch);
        auto empty = spine34FinishBounds(scratch, 11.0f, 22.0f);
        CHECK(empty.x == doctest::Approx(11.0f));
        CHECK(empty.y == doctest::Approx(22.0f));
        CHECK(empty.width == doctest::Approx(0.0f));
        CHECK(empty.height == doctest::Approx(0.0f));

        spine34ResetBoundsScratch(scratch);
        const float vertices[] = {1.0f, 2.0f, 3.0f, 4.0f};
        spine34AccumulateWorldVertices(scratch, vertices, 4, 2.0f, -3.0f);
        auto scaled = spine34FinishBounds(scratch, 10.0f, 20.0f);
        CHECK(scaled.x == doctest::Approx(12.0f));
        CHECK(scaled.y == doctest::Approx(8.0f));
        CHECK(scaled.width == doctest::Approx(4.0f));
        CHECK(scaled.height == doctest::Approx(6.0f));

        SkeletonFixture fixture;
        fixture.attach("region");
        auto regionBounds = spine34_vertex_buffer_test::boundsFromCurrentAttachment(
            fixture.skeleton(), -2.0f, 3.0f, 5.0f, 7.0f);
        CHECK(regionBounds.width > 0.0f);
        CHECK(regionBounds.height > 0.0f);

        fixture.clearAttachment();
        auto cleared = spine34_vertex_buffer_test::boundsFromCurrentAttachment(
            fixture.skeleton(), 1.0f, 1.0f, 9.0f, 4.0f);
        CHECK(cleared.x == doctest::Approx(9.0f));
        CHECK(cleared.y == doctest::Approx(4.0f));
        CHECK(cleared.width == doctest::Approx(0.0f));
        CHECK(cleared.height == doctest::Approx(0.0f));
    }
}
