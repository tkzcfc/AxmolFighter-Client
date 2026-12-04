#include "doctest/doctest.h"

#include "mugen/render/battle/HitFlashMaterial.h"

#if defined(RUNTIME_IN_AXMOL) && MG_SPINE_USE_3_4

#    include "spine_3_4/extension.h"

#    include <cstring>

namespace
{
using namespace mugen;

// 材质测试也使用真实图形设备，但不加载角色贴图或提交绘制。
bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("HitFlashMaterial", ax::Rect(0, 0, 1136, 640));
        if (!view)
            return false;
        director->setRenderView(view);
        view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    }
    return director->getRenderView() != nullptr;
}

// 真实 Spine 包装节点只含一根骨骼，足以覆盖材质与原生数据的寿命。
MgSkeletonAnimation* makeBody()
{
    auto* native = spSkeletonData_create();
    native->bonesCount = 1;
    native->bones = MALLOC(spBoneData*, 1);
    native->bones[0] = spBoneData_create(0, "root", nullptr);
    auto data = std::make_shared<MgSkeletonData>();
    data->bindNative(MgSpineRuntime::Spine34, native, nullptr, nullptr);
    return MgSkeletonAnimation::createWithData(std::move(data));
}

// 从正式 ProgramState 缓冲读取实际 uniform，而非观察 helper 私有缓存。
float shownUniform(const MgSkeletonAnimation& body, const char* name)
{
    auto* material = body.getChildren().front()->getProgramState();
    const auto uniform = material->getUniformLocation(name);
    REQUIRE(uniform);
    size_t size = 0;
#    ifdef AX_USE_METAL
    const auto location = uniform.fragStage;
    const char* bytes = material->getFragmentUniformBuffer(size);
#    else
    const auto location = uniform.vertStage;
    const char* bytes = material->getVertexUniformBuffer(size);
#    endif
#    if AX_GLES_PROFILE == 200 && !defined(AX_USE_METAL)
    const size_t offset = static_cast<size_t>(location.offset);
#    else
    const size_t offset = static_cast<size_t>(location.location) + static_cast<size_t>(location.offset);
#    endif
    REQUIRE_LE(offset + sizeof(float), size);
    float intensity = 0.0f;
    std::memcpy(&intensity, bytes + offset, sizeof(intensity));
    return intensity;
}

// 默认身体没有亮度 uniform，代表状态亮度为 1。
float shownIntensity(const MgSkeletonAnimation& body)
{
    const auto uniform = body.getChildren().front()->getProgramState()->getUniformLocation("u_intensity");
    return uniform ? shownUniform(body, "u_intensity") : 1.0f;
}
}  // namespace

TEST_SUITE("HitFlashMaterial")
{
    TEST_CASE("flash preserves vertex color opacity placement and the exact original material")
    {
        REQUIRE(ensureGraphics());
        ax::AutoreleasePool pool;
        auto* body = makeBody();
        auto* decoration = makeBody();
        REQUIRE(body);
        REQUIRE(decoration);
        body->setColor(ax::Color3B(80, 120, 160));
        body->setOpacity(170);
        body->setPosition(20.0f, 40.0f);
        body->setScaleX(-1.0f);
        body->setLocalZOrder(7);
        auto* original = body->getChildren().front()->getProgramState();
        auto* decorationMaterial = decoration->getChildren().front()->getProgramState();
        HitFlashMaterial flash;
        flash.apply(*body, 1.4f, 1.0f);
        CHECK_EQ(shownIntensity(*body), doctest::Approx(1.4f));
        CHECK_EQ(shownUniform(*body, "u_stateIntensity"), doctest::Approx(1.0f));
        CHECK(body->getColor() == ax::Color3B(80, 120, 160));
        CHECK_EQ(body->getOpacity(), 170);
        CHECK(body->getPosition() == ax::Vec2(20.0f, 40.0f));
        CHECK_EQ(body->getScaleX(), -1.0f);
        CHECK_EQ(body->getLocalZOrder(), 7);
        CHECK(decoration->getChildren().front()->getProgramState() == decorationMaterial);
        CHECK_EQ(shownIntensity(*decoration), 1.0f);
        flash.reset();
        CHECK(body->getChildren().front()->getProgramState() == original);
        CHECK_EQ(shownIntensity(*body), 1.0f);
    }

    TEST_CASE("temporary brightness composes with state intensity without corrupting its cache")
    {
        REQUIRE(ensureGraphics());
        ax::AutoreleasePool pool;
        auto* body = makeBody();
        REQUIRE(body);
        body->setIntensity(1.2f);
        auto* original = body->getChildren().front()->getProgramState();
        HitFlashMaterial flash;
        flash.apply(*body, 1.7f, 1.2f);
        CHECK_EQ(shownIntensity(*body), doctest::Approx(1.7f));
        CHECK_EQ(shownUniform(*body, "u_stateIntensity"), doctest::Approx(1.2f));
        flash.restore();
        CHECK(body->getChildren().front()->getProgramState() == original);
        CHECK_EQ(shownIntensity(*body), doctest::Approx(1.2f));
        body->setIntensity(1.55f);
        flash.apply(*body, 1.6f, 1.55f);
        CHECK_EQ(shownIntensity(*body), doctest::Approx(1.6f));
        CHECK_EQ(shownUniform(*body, "u_stateIntensity"), doctest::Approx(1.55f));
        flash.reset();
        CHECK(body->getChildren().front()->getProgramState() == original);
        CHECK_EQ(shownIntensity(*body), doctest::Approx(1.55f));
        body->setIntensity(1.0f);
        CHECK_EQ(shownIntensity(*body), 1.0f);
        body->setIntensity(1.55f);
        CHECK_EQ(shownIntensity(*body), doctest::Approx(1.55f));
    }

    TEST_CASE("each flashing body owns its material and retargeting restores the previous body")
    {
        REQUIRE(ensureGraphics());
        ax::AutoreleasePool pool;
        auto* first = makeBody();
        auto* second = makeBody();
        REQUIRE(first);
        REQUIRE(second);
        second->setIntensity(0.85f);
        auto* firstOriginal = first->getChildren().front()->getProgramState();
        auto* secondOriginal = second->getChildren().front()->getProgramState();
        HitFlashMaterial flash;
        HitFlashMaterial otherFlash;
        flash.apply(*first, 1.4f, 1.0f);
        otherFlash.apply(*second, 1.7f, 0.85f);
        CHECK(first->getChildren().front()->getProgramState() != second->getChildren().front()->getProgramState());
        CHECK_EQ(shownIntensity(*first), doctest::Approx(1.4f));
        CHECK_EQ(shownUniform(*first, "u_stateIntensity"), doctest::Approx(1.0f));
        CHECK_EQ(shownUniform(*second, "u_stateIntensity"), doctest::Approx(0.85f));
        otherFlash.reset();
        flash.apply(*second, 1.5f, 0.85f);
        CHECK(first->getChildren().front()->getProgramState() == firstOriginal);
        CHECK_EQ(shownIntensity(*second), doctest::Approx(1.5f));
        CHECK_EQ(shownUniform(*second, "u_stateIntensity"), doctest::Approx(0.85f));
        flash.reset();
        CHECK(second->getChildren().front()->getProgramState() == secondOriginal);
        CHECK_EQ(shownIntensity(*second), doctest::Approx(0.85f));
    }

    TEST_CASE("unrelated custom materials and material changes by another owner are preserved")
    {
        REQUIRE(ensureGraphics());
        ax::AutoreleasePool pool;
        auto* body = makeBody();
        REQUIRE(body);
        auto& inner = *body->getChildren().front();
        HitFlashMaterial flash;
        flash.apply(*body, 1.4f, 1.0f);
        inner.setProgramState(ax::backend::ProgramType::POSITION_COLOR);
        auto* custom = inner.getProgramState();
        flash.reset();
        CHECK(inner.getProgramState() == custom);
        flash.apply(*body, 1.7f, 1.0f);
        CHECK(inner.getProgramState() == custom);
        flash.reset();
        CHECK(inner.getProgramState() == custom);
    }

    TEST_CASE("reset releases a removed body only after restoring its original material")
    {
        REQUIRE(ensureGraphics());
        ax::AutoreleasePool pool;
        ax::Node parent;
        auto* body = makeBody();
        REQUIRE(body);
        parent.addChild(body);
        HitFlashMaterial flash;
        flash.apply(*body, 1.7f, 1.0f);
        pool.clear();
        CHECK_EQ(body->getReferenceCount(), 2U);
        body->removeFromParent();
        CHECK_EQ(body->getReferenceCount(), 1U);
        // body 已仅由覆盖拥有；reset 的恢复与释放顺序不能访问已析构的原生数据。
        flash.reset();
        flash.reset();
        CHECK_EQ(parent.getChildrenCount(), 0U);
    }
}

#endif
