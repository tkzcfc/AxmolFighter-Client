#include "doctest/doctest.h"

#include "mugen/core/StdC.h"
#include "ui/widgets/npc/NpcDialogue.h"

#ifdef RUNTIME_IN_AXMOL

#    include "WidgetTestContext.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/render/spine/MgSkeletonAnimation.h"
#    include "mugen/sim/input/InputSampler.h"

#    include <algorithm>
#    include <chrono>
#    include <limits>
#    include <thread>
#    include <utility>

namespace
{
using namespace gameui;
using namespace fairygui;

bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;
    auto* view = ax::RenderViewImpl::createWithRect("NpcDialogue", ax::Rect(0, 0, 1136, 640));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    return true;
}

class DialogueCameraAccess final : public ax::Camera
{
public:
    static ax::Camera* current() { return _visitingCamera; }
    static void setCurrent(ax::Camera* camera) { _visitingCamera = camera; }
};

class DialogueCameraScope
{
public:
    explicit DialogueCameraScope(ax::Camera& camera) : m_previous(DialogueCameraAccess::current())
    {
        auto* director = ax::Director::getInstance();
        director->pushMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);
        director->pushMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        director->loadMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION, camera.getViewProjectionMatrix());
        director->loadIdentityMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        DialogueCameraAccess::setCurrent(&camera);
    }
    ~DialogueCameraScope()
    {
        DialogueCameraAccess::setCurrent(m_previous);
        auto* director = ax::Director::getInstance();
        director->popMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        director->popMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);
    }

private:
    ax::Camera* m_previous;
};

struct CloseLog
{
    std::vector<bool> results;
    std::vector<UIState> states;
    std::vector<bool> rootVisible;
    std::weak_ptr<NpcDialogue> dialogue;
};

NpcDialogueParams params(const std::shared_ptr<CloseLog>& log, std::string text = "你好😀")
{
    return {19, "林间旅人", std::move(text), 0, [log](bool completed) {
        log->results.push_back(completed);
        if (auto dialogue = log->dialogue.lock())
        {
            log->states.push_back(dialogue->getState());
            log->rootVisible.push_back(dialogue->getRoot()->isVisible());
        }
    }};
}

// 正式组件仍执行资源请求；只记录交付完成，以便夹具在销毁共享缓存前等待。
class TrackedPortraitDialogue : public NpcDialogue
{
public:
    TrackedPortraitDialogue(NpcDialogueParams value, gameui::test::WidgetTestContext& context)
        : NpcDialogue(std::move(value)), m_context(context)
    {}

protected:
    void requestPortrait(int32_t resourceId, PortraitCallback onLoaded) override
    {
        NpcDialogue::requestPortrait(resourceId, m_context.trackPortrait(std::move(onLoaded)));
    }

private:
    gameui::test::WidgetTestContext& m_context;
};

// 使用真实 GRoot、滚动正文、UIManager 和输入处理器；只为测试创建独立图层。
class DialogueFixture
{
private:
    gameui::test::WidgetTestContext m_appContext;

public:
    DialogueFixture()
    {
        REQUIRE(ensureGraphics());
        m_appContext.create();
        m_previousRoot = GRoot::getInstance();
        m_previousForcedRoot = GRoot::_forceRefInst;
        m_previousCamera = DialogueCameraAccess::current();
        m_root = m_previousRoot;
        if (!m_root)
        {
            m_scene = ax::Scene::create();
            m_root = GRoot::create(m_scene.get());
            m_scene->onEnter();
        }
        m_originalSize = m_root->getSize();
        m_root->setSize(1136, 640);
        m_camera = m_root->displayObject()->getScene()->getDefaultCamera();
        m_world = GComponent::create();
        m_world->setSize(m_root->getWidth(), m_root->getHeight());
        m_world->addRelation(m_root, RelationType::Size);
        m_world->setOpaque(true);
        m_world->setSortingOrder(std::numeric_limits<int>::max() - 1);
        m_root->addChild(m_world);
        m_layer = GComponent::create();
        m_layer->setSize(m_root->getWidth(), m_root->getHeight());
        m_layer->addRelation(m_root, RelationType::Size);
        m_layer->setSortingOrder(std::numeric_limits<int>::max());
        m_root->addChild(m_layer);
        m_manager.init(nullptr, m_layer);
        DialogueCameraAccess::setCurrent(m_previousCamera);
    }

    ~DialogueFixture()
    {
        m_manager.closeAll();
        m_layer->removeFromParent();
        m_world->removeFromParent();
        m_root->setSize(m_originalSize.width, m_originalSize.height);
        if (m_scene)
        {
            m_scene->onExit();
            m_root->displayObject()->removeFromParent();
        }
        m_root.reset();
        m_scene.reset();
        m_appContext.clearAutoreleasedObjects();
        GRoot::_forceRefInst = m_previousForcedRoot;
        DialogueCameraAccess::setCurrent(m_previousCamera);
        CHECK(GRoot::getInstance() == m_previousRoot);
    }

    std::shared_ptr<NpcDialogue> open(NpcDialogueParams value, const std::shared_ptr<CloseLog>& log)
    {
        auto dialogue = m_manager.open<TrackedPortraitDialogue>(std::move(value), m_appContext).lock();
        REQUIRE(dialogue);
        log->dialogue = dialogue;
        REQUIRE(dialogue->getState() == UIState::Visible);
        return dialogue;
    }

    void finishHide(NpcDialogue& dialogue)
    {
        REQUIRE(dialogue.getState() == UIState::Hiding);
        auto* tween = GTween::getTween(dialogue.getContent(), TweenPropType::Alpha);
        REQUIRE(tween);
        tween->kill(true);
        CHECK(dialogue.getState() == UIState::None);
    }

    GObject* hit(GObject& object, const ax::Vec2& local)
    {
        DialogueCameraScope camera(*m_camera);
        const auto world = m_root->rootToWorld(object.localToGlobal(local));
        return m_root->hitTest(world, m_camera);
    }

    void tap(GObject& object, const ax::Vec2& local = {8, 8})
    {
        DialogueCameraScope camera(*m_camera);
        auto* processor = m_root->getInputProcessor();
        const auto world = m_root->rootToWorld(object.localToGlobal(local));
        const auto view = ax::Director::getInstance()->convertToUI(world);
        ax::Touch touch;
        touch.setTouchInfo(73, view.x, view.y);
        REQUIRE(processor->touchDown(&touch, nullptr));
        processor->touchUp(&touch, nullptr);
    }

    UIManager& manager() { return m_manager; }
    GRoot& root() { return *m_root; }
    GComponent& world() { return *m_world; }

private:
    GRoot* m_previousRoot = nullptr;
    GRoot* m_previousForcedRoot = nullptr;
    ax::Camera* m_previousCamera = nullptr;
    ax::RefPtr<ax::Scene> m_scene;
    ax::RefPtr<GRoot> m_root;
    ax::Size m_originalSize;
    ax::Camera* m_camera = nullptr;
    GComponent* m_world = nullptr;
    GComponent* m_layer = nullptr;
    UIManager m_manager;
};

GComponent& panel(NpcDialogue& dialogue)
{
    auto* result = dialogue.getContent()->getChild("panel")->as<GComponent>();
    REQUIRE(result);
    return *result;
}

GLabel& body(NpcDialogue& dialogue)
{
    auto* result = panel(dialogue).getChild("body")->as<GLabel>();
    REQUIRE(result);
    return *result;
}

struct PendingPortrait
{
    int calls = 0;
    int32_t resourceId = 0;
    std::function<void(mugen::MgSkeletonAnimation*)> callback;
};

// 只延迟正式加载边界的交付；所有可见性、回调失效和挂接仍使用生产组件。
class DeferredPortraitDialogue : public NpcDialogue
{
public:
    DeferredPortraitDialogue(NpcDialogueParams value, std::shared_ptr<PendingPortrait> pending)
        : NpcDialogue(std::move(value)), m_pending(std::move(pending))
    {}

protected:
    void requestPortrait(int32_t resourceId, PortraitCallback onLoaded) override
    {
        ++m_pending->calls;
        m_pending->resourceId = resourceId;
        m_pending->callback = std::move(onLoaded);
    }

private:
    std::shared_ptr<PendingPortrait> m_pending;
};

class DialogueFeatureHost : public UIWidget
{
protected:
    GComponent* onCreateContent() override { return GComponent::create(); }
};

bool waitUntil(const std::function<bool()>& ready)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!ready() && std::chrono::steady_clock::now() < deadline)
    {
        ax::Director::getInstance()->getScheduler()->update(1.0f / 60.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return ready();
}

const mugen::conf::NpcConfig& npcWithPortrait()
{
    auto& config = mugen::conf::Config::instance();
    REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
    const auto& rows = config.table<mugen::conf::NpcConfig>();
    const auto found = std::find_if(rows.begin(), rows.end(), [](const auto& row) {
        return row.npcExpression > 0;
    });
    REQUIRE(found != rows.end());
    return *found;
}
}  // namespace

TEST_SUITE("NpcDialogue")
{
    TEST_CASE("Chinese emoji and combining marks reveal every 0.05 seconds without splitting UTF-8")
    {
        DialogueFixture fixture;
        auto log = std::make_shared<CloseLog>();
        auto dialogue = fixture.open(params(log, "你😀好é"), log);
        auto& text = body(*dialogue);
        CHECK(text.getText().empty());
        fixture.manager().update(0.049f);
        CHECK(text.getText().empty());
        fixture.manager().update(0.001f);
        CHECK(text.getText() == "你");
        fixture.manager().update(0.05f);
        CHECK(text.getText() == "你😀");
        fixture.manager().update(0.05f);
        CHECK(text.getText() == "你😀好");
        fixture.manager().update(0.05f);
        CHECK(text.getText() == "你😀好e");
        fixture.manager().update(0.05f);
        CHECK(text.getText() == "你😀好é");
        CHECK(log->results.empty());
    }

    TEST_CASE("one conversation reveals first and completes only on the next advance after hiding")
    {
        DialogueFixture fixture;
        auto log = std::make_shared<CloseLog>();
        auto dialogue = fixture.open(params(log, "第一句。$第二句。😀"), log);
        fixture.manager().update(0.05f);
        dialogue->advance();
        CHECK(body(*dialogue).getText() == "第一句。\n第二句。😀");
        CHECK(dialogue->getState() == UIState::Visible);
        CHECK(log->results.empty());
        dialogue->advance();
        CHECK(dialogue->getState() == UIState::Hiding);
        CHECK(log->results.empty());
        dialogue->advance();
        fixture.finishHide(*dialogue);
        CHECK(log->results == std::vector<bool>{true});
        CHECK(log->states == std::vector<UIState>{UIState::Hidden});
        CHECK(log->rootVisible == std::vector<bool>{false});
        fixture.manager().closeAll();
        CHECK(log->results.size() == 1);
    }

    TEST_CASE("valid color fragments normalize literally and malformed tokens keep their text")
    {
        DialogueFixture fixture;
        auto log = std::make_shared<CloseLog>();
        auto dialogue = fixture.open(params(log, "@{255,0,0}你好@{0,255,0,font}😀$保留{普通}@{bad}原文"), log);
        dialogue->reveal();
        CHECK(body(*dialogue).getText() == "你好😀\n保留{普通}{bad}原文");
        CHECK_FALSE(body(*dialogue).getTextField()->isUBBEnabled());
        CHECK(log->results.empty());
    }

    TEST_CASE("whitespace names and missing portraits remain empty without invented labels or text")
    {
        DialogueFixture fixture;
        for (const auto& name : {std::string(), std::string(" \t　")})
        {
            auto log = std::make_shared<CloseLog>();
            auto value = params(log, "原样保留");
            value.name = name;
            auto dialogue = fixture.open(std::move(value), log);
            CHECK(panel(*dialogue).getChild("name")->getText() == name);
            auto* portrait = dialogue->getContent()->getChild("portrait")->as<GLoader3D>();
            REQUIRE(portrait);
            CHECK_FALSE(portrait->isVisible());
            CHECK(portrait->getContent() == nullptr);
            dialogue->reveal();
            CHECK(body(*dialogue).getText() == "原样保留");
            CHECK(panel(*dialogue).numChildren() == 6);
            fixture.manager().closeAll();
        }
    }

    TEST_CASE("close button while typing cancels once and never bubbles into advance or the world")
    {
        DialogueFixture fixture;
        auto log = std::make_shared<CloseLog>();
        auto worldClicks = std::make_shared<int>(0);
        fixture.world().addClickListener([worldClicks](EventContext*) { ++*worldClicks; });
        auto dialogue = fixture.open(params(log), log);
        fixture.tap(*dialogue->getContent()->getChild("close"), {46, 22});
        REQUIRE(dialogue->getState() == UIState::Hiding);
        CHECK(log->results.empty());
        dialogue->cancel();
        dialogue->close();
        fixture.finishHide(*dialogue);
        CHECK(log->results == std::vector<bool>{false});
        CHECK(*worldClicks == 0);
        fixture.manager().closeAll();
        CHECK(log->results.size() == 1);
    }

    TEST_CASE("completion dispatch sees a hidden root before opening the existing next screen")
    {
        DialogueFixture fixture;
        auto log = std::make_shared<CloseLog>();
        std::weak_ptr<DialogueFeatureHost> next;
        auto value = params(log);
        auto record = std::move(value.onClosed);
        value.onClosed = [&fixture, &next, record = std::move(record)](bool completed) {
            record(completed);
            if (completed)
                next = fixture.manager().open<DialogueFeatureHost>();
        };
        auto dialogue = fixture.open(std::move(value), log);
        dialogue->reveal();
        dialogue->advance();
        CHECK(next.expired());
        fixture.finishHide(*dialogue);
        CHECK(log->states == std::vector<UIState>{UIState::Hidden});
        CHECK(log->rootVisible == std::vector<bool>{false});
        REQUIRE_FALSE(next.expired());
        CHECK(fixture.manager().getTopWidget() == next.lock().get());
        fixture.manager().closeAll();
    }

    TEST_CASE("owner destruction cancels exactly once even during a requested completion fade")
    {
        DialogueFixture fixture;
        for (bool finishRequested : {false, true})
        {
            auto log = std::make_shared<CloseLog>();
            auto dialogue = fixture.open(params(log), log);
            if (finishRequested)
            {
                dialogue->reveal();
                dialogue->advance();
            }
            fixture.manager().closeByOwner(nullptr);
            CHECK(dialogue->getState() == UIState::None);
            CHECK(log->results == std::vector<bool>{false});
            fixture.manager().closeAll();
            ax::Director::getInstance()->getScheduler()->update(0.2f);
            CHECK(log->results.size() == 1);
        }
    }

    TEST_CASE("owner hiding cancels the dialogue including a pending completion")
    {
        DialogueFixture fixture;
        for (bool finishRequested : {false, true})
        {
            auto log = std::make_shared<CloseLog>();
            auto dialogue = fixture.open(params(log), log);
            if (finishRequested)
            {
                dialogue->reveal();
                dialogue->advance();
            }
            fixture.manager().setVisibleByOwner(nullptr, false);
            auto* scheduler = ax::Director::getInstance()->getScheduler();
            // 新建的零间隔 Timer 首帧只初始化；第二帧才执行 owner 观察回调。
            scheduler->update(0.11f);
            scheduler->update(0.11f);
            // 可见态 owner 隐藏会开始关闭动画；再推进实际 tween 到 onHide。
            scheduler->update(0.11f);
            CHECK(dialogue->getState() == UIState::None);
            CHECK(log->results == std::vector<bool>{false});
            fixture.manager().setVisibleByOwner(nullptr, true);
            CHECK(fixture.manager().getTopWidget() == nullptr);
        }
    }

    TEST_CASE("late portrait delivery cannot touch a closed or destructed production widget")
    {
        DialogueFixture fixture;
        const auto& npc = npcWithPortrait();
        for (bool forceDestroy : {false, true})
        {
            auto log = std::make_shared<CloseLog>();
            auto pending = std::make_shared<PendingPortrait>();
            auto value = params(log);
            value.portraitResourceId = npc.npcExpression;
            auto dialogue = fixture.manager().open<DeferredPortraitDialogue>(std::move(value), pending).lock();
            REQUIRE(dialogue);
            log->dialogue = dialogue;
            REQUIRE(pending->callback);
            REQUIRE(pending->calls == 1);
            CHECK(pending->resourceId == npc.npcExpression);
            auto* latePortrait = mugen::MgSkeletonAnimation::createFromCache(npc.npcExpression);
            REQUIRE(latePortrait);
            REQUIRE_FALSE(static_cast<bool>(latePortrait->getCurrent()));
            ax::RefPtr<GLoader3D> portrait(dialogue->getContent()->getChild("portrait")->as<GLoader3D>());
            if (forceDestroy)
                fixture.manager().closeAll();
            else
            {
                dialogue->cancel();
                pending->callback(latePortrait);
                CHECK_FALSE(static_cast<bool>(latePortrait->getCurrent()));
                fixture.finishHide(*dialogue);
            }
            pending->callback(latePortrait);
            CHECK_FALSE(static_cast<bool>(latePortrait->getCurrent()));
            CHECK(portrait->getContent() == nullptr);
            CHECK(log->results == std::vector<bool>{false});
            dialogue.reset();
            pending->callback(latePortrait);
            CHECK_FALSE(static_cast<bool>(latePortrait->getCurrent()));
            CHECK(log->results.size() == 1);
        }
    }

    TEST_CASE("failed portrait loading leaves the authored name and complete dialogue usable")
    {
        DialogueFixture fixture;
        auto log = std::make_shared<CloseLog>();
        auto pending = std::make_shared<PendingPortrait>();
        auto value = params(log, "照常说话。");
        value.portraitResourceId = 12345;
        auto dialogue = fixture.manager().open<DeferredPortraitDialogue>(std::move(value), pending).lock();
        REQUIRE(dialogue);
        log->dialogue = dialogue;
        pending->callback(nullptr);
        CHECK_FALSE(dialogue->getContent()->getChild("portrait")->isVisible());
        dialogue->advance();
        CHECK(body(*dialogue).getText() == "照常说话。");
        dialogue->advance();
        fixture.finishHide(*dialogue);
        CHECK(log->results == std::vector<bool>{true});
    }

    TEST_CASE("full modal ownership blocks town hits while visible and throughout the closing fade")
    {
        DialogueFixture fixture;
        auto log = std::make_shared<CloseLog>();
        auto worldClicks = std::make_shared<int>(0);
        fixture.world().addClickListener([worldClicks](EventContext*) { ++*worldClicks; });
        auto dialogue = fixture.open(params(log), log);
        CHECK_FALSE(dialogue->isFullscreen());
        CHECK(dialogue->hasBackground());
        for (const auto point : {ax::Vec2(2, 2), ax::Vec2(1134, 638), ax::Vec2(568, 200)})
        {
            auto* target = fixture.hit(*dialogue->getRoot(), point);
            REQUIRE(target);
            CHECK(dialogue->getRoot()->isAncestorOf(target));
        }
        fixture.tap(*dialogue->getContent(), {568, 180});
        CHECK(body(*dialogue).getText() == "你好😀");
        CHECK(*worldClicks == 0);
        fixture.tap(*panel(*dialogue).getChild("next"), {50, 22});
        REQUIRE(dialogue->getState() == UIState::Hiding);
        auto* target = fixture.hit(*dialogue->getRoot(), {568, 180});
        REQUIRE(target);
        CHECK(dialogue->getRoot()->isAncestorOf(target));
        fixture.tap(*dialogue->getContent(), {568, 180});
        CHECK(*worldClicks == 0);
        CHECK(log->results.empty());
        fixture.finishHide(*dialogue);
        fixture.tap(fixture.world(), {568, 180});
        CHECK(*worldClicks == 1);
    }

    TEST_CASE("keyboard advance ignores repeats and consumes gameplay keys through the closing fade")
    {
        DialogueFixture fixture;
        auto log = std::make_shared<CloseLog>();
        auto dialogue = fixture.open(params(log), log);
        auto gameplayKeys = std::make_shared<int>(0);
        auto* listener = ax::EventListenerKeyboard::create();
        listener->onKeyPressed = [gameplayKeys](ax::EventKeyboard::KeyCode, ax::Event*) { ++*gameplayKeys; };
        auto* dispatcher = ax::Director::getInstance()->getEventDispatcher();
        dispatcher->addEventListenerWithFixedPriority(listener, 10);
        const auto key = [dispatcher](ax::EventKeyboard::KeyCode code, bool pressed) {
            ax::EventKeyboard event(code, pressed);
            dispatcher->dispatchEvent(&event);
        };
        using Key = ax::EventKeyboard::KeyCode;
        key(Key::KEY_RETURN, true);
        CHECK(body(*dialogue).getText() == "你好😀");
        key(Key::KEY_RETURN, true);
        CHECK(dialogue->getState() == UIState::Visible);
        key(Key::KEY_RETURN, false);
        key(Key::KEY_RETURN, true);
        REQUIRE(dialogue->getState() == UIState::Hiding);
        key(Key::KEY_X, true);
        key(Key::KEY_X, false);
        CHECK(*gameplayKeys == 0);
        fixture.finishHide(*dialogue);
        key(Key::KEY_X, true);
        CHECK(*gameplayKeys == 1);
        dispatcher->removeEventListener(listener);
    }

    TEST_CASE("raw keyboard releases reach existing owners while visible and hiding without admitting gameplay presses")
    {
        DialogueFixture fixture;
        using Key = ax::EventKeyboard::KeyCode;
        using mugen::sim::InputKey;
        using mugen::sim::InputSampler;
        using mugen::sim::InputSource;
        auto sampler = std::make_shared<InputSampler>();
        auto presses = std::make_shared<std::vector<Key>>();
        auto releases = std::make_shared<std::vector<Key>>();
        const auto applyRawKey = [sampler](Key code, bool down) {
            if (code == Key::KEY_X)
                sampler->setKey(InputKey::Attack, down, InputSource::Keyboard, static_cast<uint32_t>(code));
            else if (code == Key::KEY_C)
                sampler->setKey(InputKey::Jump, down, InputSource::Keyboard, static_cast<uint32_t>(code));
        };
        auto* listener = ax::EventListenerKeyboard::create();
        listener->onKeyPressed = [presses, applyRawKey](Key code, ax::Event*) {
            presses->push_back(code);
            applyRawKey(code, true);
        };
        listener->onKeyReleased = [releases, applyRawKey](Key code, ax::Event*) {
            releases->push_back(code);
            applyRawKey(code, false);
        };
        auto* dispatcher = ax::Director::getInstance()->getEventDispatcher();
        dispatcher->addEventListenerWithSceneGraphPriority(listener, fixture.world().displayObject());
        const auto key = [dispatcher](Key code, bool pressed, bool repeat = false) {
            ax::EventKeyboard event(code, pressed, repeat);
            dispatcher->dispatchEvent(&event);
            return event.isStopped();
        };

        key(Key::KEY_X, true);
        key(Key::KEY_C, true);
        CHECK(*presses == std::vector<Key>{Key::KEY_X, Key::KEY_C});
        CHECK(sampler->sample(0).held == (InputKey::Attack | InputKey::Jump));
        auto log = std::make_shared<CloseLog>();
        auto dialogue = fixture.open(params(log), log);
        CHECK(sampler->sample(0).held == (InputKey::Attack | InputKey::Jump));

        CHECK_FALSE(key(Key::KEY_X, false));
        CHECK(*releases == std::vector<Key>{Key::KEY_X});
        const auto visibleRelease = sampler->sample(0);
        CHECK(visibleRelease.held == InputKey::Jump);
        CHECK(visibleRelease.released == InputKey::Attack);
        CHECK(visibleRelease.pressed == InputKey::None);
        CHECK(key(Key::KEY_X, true));
        CHECK(key(Key::KEY_X, true, true));
        CHECK(*presses == std::vector<Key>{Key::KEY_X, Key::KEY_C});
        const auto visibleBlocked = sampler->sample(0);
        CHECK(visibleBlocked.held == InputKey::Jump);
        CHECK(visibleBlocked.pressed == InputKey::None);
        CHECK_FALSE(key(Key::KEY_X, false));
        CHECK(*releases == std::vector<Key>{Key::KEY_X, Key::KEY_X});
        const auto blockedRelease = sampler->sample(0);
        CHECK(blockedRelease.held == InputKey::Jump);
        CHECK(blockedRelease.released == InputKey::None);

        dialogue->reveal();
        dialogue->advance();
        REQUIRE(dialogue->getState() == UIState::Hiding);
        CHECK_FALSE(key(Key::KEY_C, false));
        CHECK(*releases == std::vector<Key>{Key::KEY_X, Key::KEY_X, Key::KEY_C});
        const auto hidingRelease = sampler->sample(0);
        CHECK(hidingRelease.held == InputKey::None);
        CHECK(hidingRelease.released == InputKey::Jump);
        CHECK(hidingRelease.pressed == InputKey::None);
        CHECK(key(Key::KEY_C, true));
        CHECK(key(Key::KEY_C, true, true));
        CHECK(*presses == std::vector<Key>{Key::KEY_X, Key::KEY_C});
        CHECK(sampler->sample(0).held == InputKey::None);

        fixture.finishHide(*dialogue);
        CHECK(log->results == std::vector<bool>{true});
        CHECK_FALSE(key(Key::KEY_C, false));
        CHECK(*releases == std::vector<Key>{Key::KEY_X, Key::KEY_X, Key::KEY_C, Key::KEY_C});
        const auto afterClose = sampler->sample(0);
        CHECK(afterClose.held == InputKey::None);
        CHECK(afterClose.released == InputKey::None);
        key(Key::KEY_X, true);
        CHECK(*presses == std::vector<Key>{Key::KEY_X, Key::KEY_C, Key::KEY_X});
        CHECK(sampler->sample(0).held == InputKey::Attack);
        CHECK_FALSE(key(Key::KEY_X, false));
        CHECK(*releases == std::vector<Key>{Key::KEY_X, Key::KEY_X, Key::KEY_C, Key::KEY_C, Key::KEY_X});
        const auto finalRelease = sampler->sample(0);
        CHECK(finalRelease.held == InputKey::None);
        CHECK(finalRelease.released == InputKey::Attack);
        CHECK(finalRelease.pressed == InputKey::None);
        dispatcher->removeEventListener(listener);
    }

    TEST_CASE("higher modal keeps keyboard ownership while hiding before the underlying dialogue resumes")
    {
        DialogueFixture fixture;
        auto log = std::make_shared<CloseLog>();
        auto dialogue = fixture.open(params(log, "下层对话。😀"), log);
        auto overlayLog = std::make_shared<CloseLog>();
        auto overlay = fixture.open(params(overlayLog, "上层对话。"), overlayLog);
        overlay->cancel();
        REQUIRE(overlay->getState() == UIState::Hiding);
        REQUIRE(overlay->getRoot()->isVisible());
        REQUIRE(dialogue->getRoot()->isVisible());
        CHECK(overlay->getRoot()->getSortingOrder() > dialogue->getRoot()->getSortingOrder());
        CHECK(fixture.manager().getTopWidget() == dialogue.get());
        CHECK(fixture.manager().getTopRenderedWidget() == overlay.get());

        using Key = ax::EventKeyboard::KeyCode;
        auto gameplayPresses = std::make_shared<int>(0);
        auto rawReleases = std::make_shared<std::vector<Key>>();
        auto* listener = ax::EventListenerKeyboard::create();
        listener->onKeyPressed = [gameplayPresses](Key, ax::Event*) { ++*gameplayPresses; };
        listener->onKeyReleased = [rawReleases](Key code, ax::Event*) { rawReleases->push_back(code); };
        auto* dispatcher = ax::Director::getInstance()->getEventDispatcher();
        dispatcher->addEventListenerWithSceneGraphPriority(listener, fixture.world().displayObject());
        const auto key = [dispatcher](bool pressed, bool repeat = false) {
            ax::EventKeyboard event(Key::KEY_RETURN, pressed, repeat);
            dispatcher->dispatchEvent(&event);
            return event.isStopped();
        };

        CHECK(key(true));
        CHECK(key(true, true));
        CHECK(body(*dialogue).getText().empty());
        CHECK(dialogue->getState() == UIState::Visible);
        CHECK(log->results.empty());
        CHECK(overlayLog->results.empty());
        CHECK(*gameplayPresses == 0);
        CHECK_FALSE(key(false));
        CHECK(*rawReleases == std::vector<Key>{Key::KEY_RETURN});

        fixture.finishHide(*overlay);
        CHECK(overlayLog->results == std::vector<bool>{false});
        CHECK(fixture.manager().getTopRenderedWidget() == dialogue.get());
        CHECK(key(true));
        CHECK(body(*dialogue).getText() == "下层对话。😀");
        CHECK(dialogue->getState() == UIState::Visible);
        CHECK(log->results.empty());
        CHECK_FALSE(key(false));
        CHECK(*rawReleases == std::vector<Key>{Key::KEY_RETURN, Key::KEY_RETURN});
        CHECK(key(true));
        REQUIRE(dialogue->getState() == UIState::Hiding);
        CHECK(log->results.empty());
        CHECK_FALSE(key(false));
        CHECK(*rawReleases == std::vector<Key>{Key::KEY_RETURN, Key::KEY_RETURN, Key::KEY_RETURN});
        CHECK(*gameplayPresses == 0);
        fixture.finishHide(*dialogue);
        CHECK(log->results == std::vector<bool>{true});
        dispatcher->removeEventListener(listener);
    }

    TEST_CASE("resize keeps readable scrollable text and all controls within the modal bounds")
    {
        DialogueFixture fixture;
        auto log = std::make_shared<CloseLog>();
        std::string longText;
        for (int line = 0; line < 40; ++line)
            longText += "这是一段完整的对话，可以上下滑动阅读。$";
        auto dialogue = fixture.open(params(log, longText), log);
        dialogue->reveal();
        for (const auto size : {ax::Size(360, 640), ax::Size(1920, 1080), ax::Size(812, 375)})
        {
            fixture.root().setSize(size.width, size.height);
            auto& currentPanel = panel(*dialogue);
            auto& text = body(*dialogue);
            CHECK(dialogue->getRoot()->getSize().equals(size));
            CHECK(currentPanel.getX() >= 0);
            CHECK(currentPanel.getY() >= 0);
            CHECK(currentPanel.getX() + currentPanel.getWidth() <= size.width);
            CHECK(currentPanel.getY() + currentPanel.getHeight() <= size.height);
            auto* next = currentPanel.getChild("next");
            CHECK(next->getX() + next->getWidth() <= currentPanel.getWidth());
            CHECK(next->getY() + next->getHeight() <= currentPanel.getHeight());
            auto* close = dialogue->getContent()->getChild("close");
            CHECK(close->getX() + close->getWidth() <= size.width);
            CHECK(close->getY() + close->getHeight() <= size.height);
            text.ensureBoundsCorrect();
            REQUIRE(text.getScrollPane());
            CHECK(text.getTextField()->getHeight() > text.getHeight());
            text.getScrollPane()->scrollBottom();
            CHECK(text.getScrollPane()->getPosY() > 0);
            CHECK(text.getText().find("这是一段完整的对话") != std::string::npos);
            CHECK(text.getText().find('$') == std::string::npos);
        }
        CHECK(log->results.empty());
    }

    TEST_CASE("authored NPC expression resource loads the normal portrait in the production widget")
    {
        DialogueFixture fixture;
        const auto& npc = npcWithPortrait();
        auto log = std::make_shared<CloseLog>();
        auto value = params(log);
        value.npcId = npc.id;
        value.portraitResourceId = npc.npcExpression;
        auto dialogue = fixture.open(std::move(value), log);
        auto* portrait = dialogue->getContent()->getChild("portrait")->as<GLoader3D>();
        REQUIRE(portrait);
        REQUIRE(waitUntil([portrait]() { return portrait->getContent() != nullptr; }));
        auto* skeleton = dynamic_cast<mugen::MgSkeletonAnimation*>(portrait->getContent());
        REQUIRE(skeleton);
        CHECK(portrait->isVisible());
        CHECK(std::string(skeleton->getCurrent().animationName()) == "normal");
        for (const auto size : {ax::Size(360, 640), ax::Size(1136, 640)})
        {
            fixture.root().setSize(size.width, size.height);
            const auto bounds = skeleton->getBoundingBox();
            CHECK(bounds.size.width * skeleton->getScaleX() <= portrait->getWidth() + 0.01f);
            CHECK(bounds.size.height * skeleton->getScaleY() <= portrait->getHeight() + 0.01f);
        }
        dialogue->cancel();
        fixture.finishHide(*dialogue);
        CHECK(log->results == std::vector<bool>{false});
    }

    TEST_CASE("unopened widget destruction releases captured callbacks without dispatch")
    {
        gameui::test::WidgetTestContext context;
        REQUIRE(ensureGraphics());
        context.create();
        auto marker = std::make_shared<int>(0);
        std::weak_ptr<int> weakMarker = marker;
        int callbacks = 0;
        std::shared_ptr<NpcDialogue> dialogue;
        {
            auto value = NpcDialogueParams{19, "", "原文", 0, [marker, &callbacks](bool) {
                                                ++*marker;
                                                ++callbacks;
                                            }};
            dialogue = std::make_shared<NpcDialogue>(std::move(value));
        }
        marker.reset();
        REQUIRE_FALSE(weakMarker.expired());
        dialogue.reset();
        CHECK(weakMarker.expired());
        CHECK(callbacks == 0);
    }
}

#endif
