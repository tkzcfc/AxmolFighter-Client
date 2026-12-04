#include "doctest/doctest.h"

#include "ui/battle/BattleRecoveryPanel.h"
#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "WidgetTestContext.h"
#    include "fairygui/UIPackage.h"

#    include <limits>

namespace
{
using namespace gameui;
using namespace fairygui;

bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;
    auto* view = ax::RenderViewImpl::createWithRect("BattleRecoveryPanel", ax::Rect(0, 0, 1136, 640));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    return true;
}

class RecoveryCameraAccess final : public ax::Camera
{
public:
    static ax::Camera* current() { return _visitingCamera; }
    static void setCurrent(ax::Camera* camera) { _visitingCamera = camera; }
};

class RecoveryCameraScope
{
public:
    explicit RecoveryCameraScope(ax::Camera& camera) : m_previous(RecoveryCameraAccess::current())
    {
        auto* director = ax::Director::getInstance();
        director->pushMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);
        director->pushMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        director->loadMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION, camera.getViewProjectionMatrix());
        director->loadIdentityMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        RecoveryCameraAccess::setCurrent(&camera);
    }

    ~RecoveryCameraScope()
    {
        RecoveryCameraAccess::setCurrent(m_previous);
        auto* director = ax::Director::getInstance();
        director->popMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        director->popMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);
    }

private:
    ax::Camera* m_previous;
};

// Packages, content, input and widget ownership all go through the real UI runtime.
class RecoveryFixture
{
private:
    gameui::test::WidgetTestContext m_appContext;

public:
    RecoveryFixture()
    {
        REQUIRE(ensureGraphics());
        m_appContext.create();
        m_previousRoot = GRoot::getInstance();
        m_previousForcedRoot = GRoot::_forceRefInst;
        m_previousCamera = RecoveryCameraAccess::current();
        m_root = m_previousRoot;
        if (!m_root)
        {
            m_scene = ax::Scene::create();
            m_root = GRoot::create(m_scene.get());
            m_scene->onEnter();
        }
        m_originalSize = m_root->getSize();
        m_root->setSize(1136, 640);
        auto* scene = m_root->displayObject()->getScene();
        REQUIRE(scene);
        m_camera = scene->getDefaultCamera();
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
        RecoveryCameraAccess::setCurrent(m_previousCamera);
    }

    ~RecoveryFixture()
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
        RecoveryCameraAccess::setCurrent(m_previousCamera);
        CHECK(GRoot::getInstance() == m_previousRoot);
    }

    std::shared_ptr<BattleRecoveryPanel> open(int32_t usedRevives, int32_t maxRevives)
    {
        auto panel = m_manager.open<BattleRecoveryPanel>(usedRevives, maxRevives).lock();
        REQUIRE(panel);
        REQUIRE(panel->getState() == UIState::Visible);
        auto* item = panel->getContent()->getPackageItem();
        REQUIRE(item);
        CHECK(item->name == "BattleRecoveryPanel");
        REQUIRE(item->owner);
        CHECK(item->owner->getName() == "Screen_Battle");
        return panel;
    }

    void tap(GObject& object)
    {
        RecoveryCameraScope camera(*m_camera);
        const auto local = ax::Vec2(object.getWidth() / 2, object.getHeight() / 2);
        const auto world = m_root->rootToWorld(object.localToGlobal(local));
        const auto point = ax::Director::getInstance()->convertToUI(world);
        ax::Touch touch;
        touch.setTouchInfo(73, point.x, point.y);
        auto* processor = m_root->getInputProcessor();
        REQUIRE(processor->touchDown(&touch, nullptr));
        processor->touchUp(&touch, nullptr);
    }

    UIManager& manager() { return m_manager; }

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

GButton& reviveButton(BattleRecoveryPanel& panel)
{
    auto* button = panel.getChild<GButton>("btnRevive");
    REQUIRE(button);
    return *button;
}

GButton& returnButton(BattleRecoveryPanel& panel)
{
    auto* button = panel.getChild<GButton>("btnReturn");
    REQUIRE(button);
    return *button;
}

GController& reviveController(BattleRecoveryPanel& panel)
{
    auto* controller = panel.getContent()->getController("revive");
    REQUIRE(controller);
    return *controller;
}

}  // namespace

TEST_SUITE("BattleRecoveryPanel")
{
    TEST_CASE("published panel tracks quota and permits a single revive only while available")
    {
        RecoveryFixture fixture;
        auto panel = fixture.open(1, 3);
        auto& revive = reviveButton(*panel);
        auto& town = returnButton(*panel);
        auto* count = panel->getChild<GTextField>("txtRevives");
        REQUIRE(count);
        CHECK(count->getText() == "1 / 3");
        CHECK(reviveController(*panel).getSelectedPage() == "available");
        CHECK(revive.isVisible());
        CHECK(revive.isTouchable());
        CHECK_FALSE(revive.isGrayed());
        CHECK(town.isVisible());
        CHECK(town.isTouchable());
        CHECK_FALSE(town.isGrayed());

        panel->setRevives(3, 3);
        CHECK(count->getText() == "3 / 3");
        CHECK(reviveController(*panel).getSelectedPage() == "unavailable");
        CHECK_FALSE(revive.isVisible());
        CHECK(town.isVisible());
        CHECK(town.isTouchable());
        revive.dispatchEvent(UIEventType::Click);
        CHECK_FALSE(panel->takeAction().has_value());

        panel->setRevives(2, 3);
        CHECK(count->getText() == "2 / 3");
        CHECK(reviveController(*panel).getSelectedPage() == "available");
        CHECK(revive.isVisible());
        CHECK(revive.isTouchable());
        fixture.tap(revive);
        CHECK(panel->takeAction() == BattleRecoveryPanel::Action::Revive);
        CHECK_FALSE(panel->takeAction().has_value());
        CHECK_FALSE(revive.isTouchable());
        CHECK(revive.isGrayed());
        CHECK_FALSE(town.isTouchable());
        CHECK(town.isGrayed());

        revive.dispatchEvent(UIEventType::Click);
        town.dispatchEvent(UIEventType::Click);
        CHECK_FALSE(panel->takeAction().has_value());
    }

    TEST_CASE("town return remains available at exhausted quota and is delivered once")
    {
        RecoveryFixture fixture;
        auto panel = fixture.open(2, 2);
        auto& revive = reviveButton(*panel);
        auto& town = returnButton(*panel);
        auto* count = panel->getChild<GTextField>("txtRevives");
        REQUIRE(count);
        CHECK(count->getText() == "2 / 2");
        CHECK(reviveController(*panel).getSelectedPage() == "unavailable");
        CHECK_FALSE(revive.isVisible());
        CHECK(town.isVisible());
        CHECK(town.isTouchable());
        CHECK_FALSE(town.isGrayed());

        revive.dispatchEvent(UIEventType::Click);
        CHECK_FALSE(panel->takeAction().has_value());
        fixture.tap(town);
        CHECK(panel->takeAction() == BattleRecoveryPanel::Action::ReturnToTown);
        CHECK_FALSE(panel->takeAction().has_value());
        CHECK_FALSE(revive.isTouchable());
        CHECK(revive.isGrayed());
        CHECK_FALSE(town.isTouchable());
        CHECK(town.isGrayed());

        town.dispatchEvent(UIEventType::Click);
        CHECK_FALSE(panel->takeAction().has_value());
    }

    TEST_CASE("explicit close and manager teardown safely destroy opened panels")
    {
        RecoveryFixture fixture;
        auto panel = fixture.open(0, 1);
        std::weak_ptr<BattleRecoveryPanel> closed = panel;
        CHECK(fixture.manager().hasRenderedWidget());
        fixture.manager().close(panel.get());
        CHECK(panel->getState() == UIState::None);
        CHECK(panel->getContent() == nullptr);
        CHECK_FALSE(fixture.manager().hasRenderedWidget());
        panel.reset();
        CHECK(closed.expired());

        auto remaining = fixture.open(0, 1);
        std::weak_ptr<BattleRecoveryPanel> destroyed = remaining;
        fixture.manager().closeAll();
        CHECK(remaining->getState() == UIState::None);
        CHECK(remaining->getContent() == nullptr);
        CHECK_FALSE(fixture.manager().hasRenderedWidget());
        remaining.reset();
        CHECK(destroyed.expired());
    }
}

#endif
