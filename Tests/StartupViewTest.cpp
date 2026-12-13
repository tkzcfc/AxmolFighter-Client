#include "doctest/doctest.h"

#include "AppContext.h"
#include "ui/widgets/common/MessageDialog.h"
#include "ui/widgets/common/StartupView.h"

namespace
{
using namespace gameui;

class StartupScene
{
public:
    StartupScene()
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("StartupView", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        m_scene = ax::Scene::create();
        m_scene->onEnter();
    }
    ~StartupScene() { m_scene->onExit(); }

    ax::Scene& scene() const { return *m_scene; }
    ax::Node& root() const
    {
        auto* root = m_scene->getChildByName("StartupView");
        REQUIRE(root);
        return *root;
    }
    ax::MenuItem& button(std::string_view name) const
    {
        auto* menu = root().getChildByName("actions");
        REQUIRE(menu);
        auto* item = dynamic_cast<ax::MenuItem*>(menu->getChildByName(name));
        REQUIRE(item);
        return *item;
    }
    bool escape(bool repeat = false) const
    {
        ax::EventKeyboard key(ax::EventKeyboard::KeyCode::KEY_ESCAPE, true, repeat);
        ax::Director::getInstance()->getEventDispatcher()->dispatchEvent(&key);
        return key.isStopped();
    }

private:
    ax::AutoreleasePool m_pool;
    ax::RefPtr<ax::Scene> m_scene;
};
}  // namespace

TEST_SUITE("StartupView")
{
    TEST_CASE("progress and resource failure work before the application context exists")
    {
        StartupScene fixture;
        REQUIRE_FALSE(AppContext::exists());
        CHECK(MessageDialog::show("Unavailable").expired());
        CHECK(MessageDialog::showGlobal("Unavailable").expired());
        StartupView view(fixture.scene());
        auto* percent = dynamic_cast<ax::Label*>(fixture.root().getChildByName("percent"));
        auto* track = fixture.root().getChildByName("track");
        REQUIRE(percent);
        REQUIRE(track);
        view.render({2, StartupPhase::Loading, -1});
        CHECK_FALSE(track->isVisible());
        CHECK_FALSE(percent->isVisible());
        view.render({2, StartupPhase::Loading, 0.5f});
        CHECK(track->isVisible());
        CHECK(percent->getString() == "50%");
        auto* fill = track->getChildByName("fill");
        REQUIRE(fill);
        CHECK(fill->getContentSize().width == doctest::Approx(track->getContentSize().width / 2));
        view.render({2, StartupPhase::Loading, 1});
        CHECK(percent->getString() == "99%");
        auto& retry = fixture.button("retry");
        auto& exit = fixture.button("exit");
        retry.activate();
        CHECK_FALSE(view.takeAction().has_value());
        const StartupViewState error{2, StartupPhase::RetryableError, -1, StartupFailure::GameConfig};
        view.render(error);
        CHECK_FALSE(track->isVisible());
        CHECK(retry.isVisible());
        CHECK(retry.getContentSize().height >= 44);
        CHECK(exit.getContentSize().height >= 44);
        retry.activate();
        exit.activate();
        CHECK(fixture.escape());
        const auto request = view.takeAction();
        REQUIRE(request.has_value());
        CHECK(request->attempt == 2);
        CHECK(request->action == StartupAction::Retry);
        view.render(error);
        retry.activate();
        CHECK_FALSE(view.takeAction().has_value());
        view.render({3, StartupPhase::Loading, 0});
        CHECK(percent->getString() == "0%");
        exit.activate();
        const auto next = view.takeAction();
        REQUIRE(next.has_value());
        CHECK(next->attempt == 3);
        CHECK(next->action == StartupAction::Exit);
    }

    TEST_CASE("fatal errors allow only exit and release the listener and retained controls")
    {
        StartupScene fixture;
        ax::RefPtr<ax::MenuItem> oldExit;
        {
            StartupView view(fixture.scene());
            view.render({4, StartupPhase::FatalError, -1, StartupFailure::Interface});
            CHECK_FALSE(fixture.button("retry").isVisible());
            CHECK(fixture.escape(true));
            CHECK_FALSE(view.takeAction().has_value());
            CHECK(fixture.escape());
            auto request = view.takeAction();
            REQUIRE(request.has_value());
            CHECK(request->action == StartupAction::Exit);
            CHECK(request->attempt == 4);
            view.render({5, StartupPhase::Leaving});
            CHECK(fixture.escape());
            CHECK_FALSE(view.takeAction().has_value());
            oldExit = &fixture.button("exit");
        }
        CHECK_FALSE(fixture.scene().getChildByName("StartupView"));
        CHECK_FALSE(fixture.escape());
        oldExit->setEnabled(true);
        oldExit->activate();
    }
}
