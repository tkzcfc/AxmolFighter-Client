#include "doctest/doctest.h"

#include "mugen/render/battle/AvatarVisualEffects.h"

#ifdef RUNTIME_IN_AXMOL

#    include "axmol.h"

namespace
{

// 只记录实际析构与渲染执行，不额外持有被测节点。
struct CaptureLifetime
{
    int canvasesDestroyed = 0;
    int sourcesDestroyed = 0;
    int childrenDestroyed = 0;
    int capturesExecuted = 0;
};

// userObject 随节点释放，观察正式 RenderTexture 与绘制子节点的生命周期。
class ReleaseObserver final : public ax::Object
{
public:
    explicit ReleaseObserver(int& destructions) : m_destructions(destructions) {}
    ~ReleaseObserver() override { ++m_destructions; }

private:
    int& m_destructions;
};

void observeRelease(ax::Node& node, int& destructions)
{
    auto* observer = new ReleaseObserver(destructions);
    node.setUserObject(observer);
    observer->release();
}

// 回调借用源节点，几何子节点同时向真实渲染器提交绘制命令。
class CaptureSource final : public ax::Node
{
public:
    explicit CaptureSource(CaptureLifetime& lifetime) : m_lifetime(lifetime) {}
    ~CaptureSource() override { ++m_lifetime.sourcesDestroyed; }

    void draw(ax::Renderer* renderer, const ax::Mat4&, uint32_t) override
    {
        renderer->addCallbackCommand([this] {
            CHECK_EQ(m_lifetime.canvasesDestroyed, 0);
            CHECK_EQ(m_lifetime.sourcesDestroyed, 0);
            CHECK_EQ(m_lifetime.childrenDestroyed, 0);
            ++m_lifetime.capturesExecuted;
        });
    }

private:
    CaptureLifetime& m_lifetime;
};

bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;

    auto* view = ax::RenderViewImpl::createWithRect("AvatarVisualEffectsLifecycle", ax::Rect(0, 0, 1136, 640));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    return director->getRenderView() != nullptr;
}

ax::RenderTexture* findCanvas(ax::Node& parent)
{
    for (auto* child : parent.getChildren())
        if (auto* canvas = dynamic_cast<ax::RenderTexture*>(child))
            return canvas;
    return nullptr;
}

void renderFrame(ax::Renderer& renderer)
{
    renderer.clearDrawStats();
    renderer.render();
    CHECK_GT(renderer.getDrawnBatches(), 0);
    CHECK_GT(renderer.getDrawnVertices(), 0);
}

enum class Teardown
{
    Clear,
    Erase,
    ReplaceCanvas,
};

void checkArmorTeardown(Teardown teardown)
{
    REQUIRE(ensureGraphics());
    CaptureLifetime lifetime;
    ax::AutoreleasePool framePool;
    ax::Node parent;
    mugen::AvatarVisualEffects effects;
    auto* renderer = ax::Director::getInstance()->getRenderer();
    REQUIRE(renderer);

    auto* source = new CaptureSource(lifetime);
    REQUIRE(source->init());
    parent.addChild(source);
    source->release();

    auto* geometry = ax::DrawNode::create();
    REQUIRE(geometry);
    geometry->drawSolidRect(ax::Vec2::ZERO, ax::Vec2(16, 16), ax::Color4F::WHITE);
    observeRelease(*geometry, lifetime.childrenDestroyed);
    source->addChild(geometry);

    constexpr uint32_t entity = 1;
    const ax::Rect bounds(0, 0, 16, 16);
    effects.setProtectionOutline(entity, {mugen::sim::ProtectionOutlineKind::SuperArmor, 1, 1, false, {1}});
    effects.present(entity, *source, bounds, {}, false, 1.0f / 60.0f);
    auto* canvas = findCanvas(parent);
    REQUIRE(canvas);
    observeRelease(*canvas, lifetime.canvasesDestroyed);

    // 先执行并排空创建帧，下一帧只有显示树与 capture 的临时引用。
    renderFrame(*renderer);
    framePool.clear();
    REQUIRE_EQ(lifetime.capturesExecuted, 1);
    REQUIRE_EQ(canvas->getReferenceCount(), 1U);
    REQUIRE_EQ(source->getReferenceCount(), 1U);
    REQUIRE_EQ(geometry->getReferenceCount(), 1U);
    REQUIRE_FALSE(framePool.contains(canvas));
    REQUIRE_FALSE(framePool.contains(source));

    effects.present(entity, *source, bounds, {}, false, 1.0f / 60.0f);
    int expectedCanvases = 1;
    int expectedCaptures = 2;
    switch (teardown)
    {
    case Teardown::Clear:
        effects.clear();
        break;
    case Teardown::Erase:
        effects.erase(entity);
        break;
    case Teardown::ReplaceCanvas:
        // 同一帧先采样旧画布，再扩容替换，两个画布都有待执行命令。
        effects.present(entity, *source, ax::Rect(0, 0, 32, 32), {}, false, 1.0f / 60.0f);
        auto* replacement = findCanvas(parent);
        REQUIRE(replacement);
        observeRelease(*replacement, lifetime.canvasesDestroyed);
        effects.clear();
        expectedCanvases = 2;
        expectedCaptures = 3;
        break;
    }
    source->removeFromParent();

    CHECK_EQ(parent.getChildrenCount(), 0U);
    CHECK_EQ(lifetime.canvasesDestroyed, 0);
    CHECK_EQ(lifetime.sourcesDestroyed, 0);
    CHECK_EQ(lifetime.childrenDestroyed, 0);
    if (lifetime.canvasesDestroyed == 0 && lifetime.sourcesDestroyed == 0 && lifetime.childrenDestroyed == 0)
    {
        CHECK(framePool.contains(canvas));
        CHECK(framePool.contains(source));
        renderFrame(*renderer);
        CHECK_EQ(lifetime.capturesExecuted, expectedCaptures);
        CHECK_EQ(lifetime.canvasesDestroyed, 0);
        CHECK_EQ(lifetime.sourcesDestroyed, 0);
        CHECK_EQ(lifetime.childrenDestroyed, 0);
    }
    else
    {
        // 已记录提前析构；清除悬空命令使回归失败不依赖分配器复用或崩溃。
        renderer->clean();
    }

    framePool.clear();
    CHECK_EQ(lifetime.canvasesDestroyed, expectedCanvases);
    CHECK_EQ(lifetime.sourcesDestroyed, 1);
    CHECK_EQ(lifetime.childrenDestroyed, 1);
}

}  // namespace

TEST_SUITE("AvatarVisualEffectsLifecycle")
{
    TEST_CASE("frozen armor captures once on growth and retains its replacement material without resampling")
    {
        REQUIRE(ensureGraphics());
        CaptureLifetime lifetime;
        int oldDestroyed = 0;
        ax::AutoreleasePool pool;
        ax::Node parent;
        mugen::AvatarVisualEffects effects;
        auto* renderer = ax::Director::getInstance()->getRenderer();
        REQUIRE(renderer);
        auto* source = new CaptureSource(lifetime);
        REQUIRE(source->init());
        parent.addChild(source);
        source->release();
        auto* geometry = ax::DrawNode::create();
        REQUIRE(geometry);
        geometry->drawSolidRect(ax::Vec2::ZERO, ax::Vec2(16, 16), ax::Color4F::WHITE);
        observeRelease(*geometry, lifetime.childrenDestroyed);
        source->addChild(geometry);

        constexpr uint32_t entity = 1;
        const ax::Rect small(0, 0, 16, 16);
        const ax::Rect large(0, 0, 32, 32);
        effects.setProtectionOutline(entity, {mugen::sim::ProtectionOutlineKind::SuperArmor, 1, 1, false, {1}});
        effects.present(entity, *source, small, {}, false, 0.0f);
        renderFrame(*renderer);
        pool.clear();
        REQUIRE_EQ(lifetime.capturesExecuted, 1);
        auto* original = findCanvas(parent);
        REQUIRE(original);
        observeRelease(*original, oldDestroyed);
        auto* material = original->getSprite()->getProgramState();
        REQUIRE(material);
        effects.present(entity, *source, small, {}, true, 0.1f);
        renderer->render();
        pool.clear();
        CHECK_EQ(lifetime.capturesExecuted, 1);
        REQUIRE_EQ(oldDestroyed, 0);
        REQUIRE(findCanvas(parent) == original);
        CHECK(original->getSprite()->getProgramState() == material);

        // 旧画布可立即释放，保留材质用于区分新旧实例，避免分配器复用地址。
        ax::RefPtr<ax::backend::ProgramState> previous(material);
        effects.present(entity, *source, large, {}, true, 0.1f);
        CHECK_EQ(oldDestroyed, 1);
        auto* replacement = findCanvas(parent);
        REQUIRE(replacement);
        observeRelease(*replacement, lifetime.canvasesDestroyed);
        auto* current = replacement->getSprite()->getProgramState();
        REQUIRE(current);
        CHECK(current != previous.get());
        CHECK(current->getProgram() == previous->getProgram());
        CHECK_EQ(replacement->getReferenceCount(), 3U);
        CHECK(pool.contains(source));
        renderFrame(*renderer);
        pool.clear();
        REQUIRE_EQ(lifetime.capturesExecuted, 2);
        REQUIRE_EQ(lifetime.canvasesDestroyed, 0);
        REQUIRE_EQ(replacement->getReferenceCount(), 1U);
        CHECK_EQ(source->getReferenceCount(), 1U);
        effects.present(entity, *source, large, {}, true, 0.1f);
        renderer->render();
        pool.clear();
        CHECK_EQ(lifetime.capturesExecuted, 2);
        REQUIRE_EQ(lifetime.canvasesDestroyed, 0);
        REQUIRE(findCanvas(parent) == replacement);
        CHECK(replacement->getSprite()->getProgramState() == current);
        effects.clear();
        source->removeFromParent();
        CHECK_EQ(lifetime.canvasesDestroyed, 1);
        CHECK_EQ(lifetime.sourcesDestroyed, 1);
        CHECK_EQ(lifetime.childrenDestroyed, 1);
    }

    TEST_CASE("clear keeps queued armor capture and source subtree alive until frame pool drain")
    {
        checkArmorTeardown(Teardown::Clear);
    }

    TEST_CASE("erase keeps queued armor capture and source subtree alive until frame pool drain")
    {
        checkArmorTeardown(Teardown::Erase);
    }

    TEST_CASE("canvas replacement keeps both queued captures alive until frame pool drain")
    {
        checkArmorTeardown(Teardown::ReplaceCanvas);
    }
}

#endif
