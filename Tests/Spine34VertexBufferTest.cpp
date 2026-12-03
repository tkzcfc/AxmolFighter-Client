#include "doctest/doctest.h"

#include "mugen/render/spine/InnerSpine34Animation.h"

#if MG_SPINE_USE_3_4

#    include "axmol.h"
#    include "spine_3_4/AttachmentVertices.h"

#    include "../TestsHeadless/spine34_tests/Spine34VertexBufferTestSupport.h"

#    include <memory>

using namespace mugen;
using spine34_vertex_buffer_test::SkeletonFixture;

namespace
{

bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;

    auto* renderView = ax::RenderViewImpl::createWithRect("Spine34VertexBuffer", ax::Rect(0, 0, 1136, 640));
    if (!renderView)
        return false;
    director->setRenderView(renderView);
    renderView->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    return director->getRenderView() != nullptr;
}

void releaseNode(ax::Node* node) { node->release(); }

using InnerOwner = std::unique_ptr<InnerSpine34Animation, decltype(&releaseNode)>;

InnerOwner makeInner(spSkeletonData* data)
{
    InnerOwner node(new InnerSpine34Animation(data), releaseNode);
    node->initialize();
    spSkeleton_updateWorldTransform(node->getSkeleton());
    return node;
}

void attachTo(spSkeleton* skeleton, spAttachment* attachment)
{
    spSlot_setAttachment(skeleton->slots[0], attachment);
    spSkeleton_updateWorldTransform(skeleton);
}

ax::Texture2D* makeWhiteTexture()
{
    unsigned char pixel[4] = {255, 255, 255, 255};
    auto* texture          = new ax::Texture2D();
    if (!texture->initWithData(pixel, sizeof(pixel), ax::backend::PixelFormat::RGBA8, 1, 1))
    {
        texture->release();
        return nullptr;
    }
    return texture;
}

spine34::AttachmentVertices* bindTexture(spMeshAttachment* mesh, ax::Texture2D* texture)
{
    const int vertexCount = mesh->super.worldVerticesLength >> 1;
    auto* vertices =
        new spine34::AttachmentVertices(texture, vertexCount, mesh->triangles, mesh->trianglesCount);
    auto* verts = vertices->_triangles->verts;
    for (int i = 0, ii = 0; i < vertexCount; ++i, ii += 2)
    {
        verts[i]            = {};
        verts[i].texCoords.u = mesh->uvs[ii];
        verts[i].texCoords.v = mesh->uvs[ii + 1];
    }
    mesh->rendererObject = vertices;
    return vertices;
}

void drawWithRenderer(InnerSpine34Animation* node)
{
    auto* renderer = ax::Director::getInstance()->getRenderer();
    REQUIRE(renderer != nullptr);
    node->draw(renderer, ax::Mat4::IDENTITY, 0);
    renderer->render();
}

}  // namespace

TEST_SUITE("Spine34VertexBuffer")
{
    TEST_CASE("const bounds before first draw keep scale position and empty rect")
    {
        REQUIRE(ensureGraphics());
        SkeletonFixture fixture;
        InnerOwner node = makeInner(fixture.data());
        auto* skeleton  = node->getSkeleton();
        attachTo(skeleton, nullptr);
        node->setPosition(11.0f, 22.0f);

        const ax::Rect empty = node->getBoundingBox();
        CHECK(empty.origin.x == doctest::Approx(11.0f));
        CHECK(empty.origin.y == doctest::Approx(22.0f));
        CHECK(empty.size.width == doctest::Approx(0.0f));
        CHECK(empty.size.height == doctest::Approx(0.0f));

        attachTo(skeleton, fixture.defaultAttachment("region"));
        node->setScale(-2.0f, 3.0f);
        node->setPosition(5.0f, 7.0f);
        const ax::Rect scaled = node->getBoundingBox();
        const auto expected   = spine34_vertex_buffer_test::boundsFromCurrentAttachment(
            skeleton, -2.0f, 3.0f, 5.0f, 7.0f);
        CHECK(scaled.origin.x == doctest::Approx(expected.x));
        CHECK(scaled.origin.y == doctest::Approx(expected.y));
        CHECK(scaled.size.width == doctest::Approx(expected.width));
        CHECK(scaled.size.height == doctest::Approx(expected.height));
        CHECK(scaled.size.width > 0.0f);
        CHECK(scaled.size.height > 0.0f);
    }

    TEST_CASE("large textured mesh drawDebug skin graft and skip stay on real renderer")
    {
        REQUIRE(ensureGraphics());
        SkeletonFixture fixture;
        InnerOwner node = makeInner(fixture.data());
        auto* skeleton  = node->getSkeleton();
        auto* renderer  = ax::Director::getInstance()->getRenderer();
        REQUIRE(renderer != nullptr);

        const ax::Rect beforeDraw = node->getBoundingBox();
        CHECK(beforeDraw.size.width > 0.0f);

        auto* largeMesh = reinterpret_cast<spMeshAttachment*>(fixture.defaultAttachment("mesh1002"));
        REQUIRE(largeMesh->rendererObject == nullptr);
        auto* texture  = makeWhiteTexture();
        REQUIRE(texture != nullptr);
        auto* vertices = bindTexture(largeMesh, texture);
        texture->release();
        attachTo(skeleton, &largeMesh->super.super);

        node->draw(renderer, ax::Mat4::IDENTITY, 0);
        renderer->render();

        node->setDebugSlotsEnabled(true);
        attachTo(skeleton, fixture.defaultAttachment("region"));
        node->drawDebug(renderer, ax::Mat4::IDENTITY, 0);
        renderer->render();

        REQUIRE(node->setSkin("large"));
        node->setSlotsToSetupPose();
        spSkeleton_updateWorldTransform(skeleton);
        CHECK(spine34RequiredWorldVertexFloats(skeleton).floatCount == 1002);
        drawWithRenderer(node.get());

        SkeletonFixture grafted;
        InnerOwner graftedNode = makeInner(grafted.data());
        spSkin_replaceAttachment(grafted.data()->defaultSkin, "small", grafted.donorSkin());
        graftedNode->setSlotsToSetupPose();
        spSkeleton_updateWorldTransform(graftedNode->getSkeleton());
        CHECK(spine34RequiredWorldVertexFloats(graftedNode->getSkeleton()).floatCount == 1002);
        drawWithRenderer(graftedNode.get());

        auto* skipMesh = reinterpret_cast<spMeshAttachment*>(fixture.defaultAttachment("mesh4096"));
        REQUIRE(skipMesh->rendererObject == nullptr);
        attachTo(skeleton, &skipMesh->super.super);
        const ax::Rect skipped = node->getBoundingBox();
        CHECK(skipped.size.width > 0.0f);
        node->draw(renderer, ax::Mat4::IDENTITY, 0);
        renderer->render();

        largeMesh->rendererObject = nullptr;
        delete vertices;
    }
}

#endif
