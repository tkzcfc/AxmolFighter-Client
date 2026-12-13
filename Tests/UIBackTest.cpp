#include "WidgetTestContext.h"
#include "doctest/doctest.h"
#include "mugen/conf/ReflectedConfig.h"
#include "ui/core/Screen.h"
#include "ui/screens/DungeonSelectScreen.h"
#include "ui/widgets/common/MessageDialog.h"
#include "ui/widgets/common/StartupView.h"
#include "ui/widgets/npc/NpcDialogue.h"

namespace
{
using namespace gameui;
using namespace fairygui;

constexpr float kStep = 1.0f / 60.0f;

class BackPage final : public Screen
{
public:
    void onBack() override { ++backs; }
    int backs = 0;
};

class CoveredPage final : public Screen
{
public:
    void onPrepareLoad() override { (void)getResourceLoader(); }
    bool allowsLoadingBack() const override { return true; }
    bool isReadyToReveal() const override { return false; }
    void onBack() override { FAIL("Covered content must not handle Back"); }
};

class AnimatedOverlay final : public UIWidget
{
public:
    void onBack() override
    {
        ++backs;
        close();
    }
    void doShowAnimation(std::function<void()> done) override { showDone = std::move(done); }
    void doHideAnimation(std::function<void()> done) override { hideDone = std::move(done); }
    int backs = 0;
    std::function<void()> showDone;
    std::function<void()> hideDone;
};

class BackFixture
{
public:
    BackFixture()
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("UIBack", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        m_context.create();
        REQUIRE(AppContext::exists());
        m_scene = ax::Scene::create();
        AppContext::get().init(m_scene.get());
        m_scene->onEnter();
        const auto base = screens().pushScreen<BackPage>();
        screens().update(kStep);
        REQUIRE(base.committed());
        m_base = dynamic_cast<BackPage*>(screens().getCurrentScreen());
        REQUIRE(m_base);
    }

    ~BackFixture() { m_scene->onExit(); }
    ScreenManager& screens() const { return *AppContext::get().screenManager(); }
    UIManager& ui() const { return *screens().getUIManager(); }
    BackPage& base() const { return *m_base; }
    ax::Scene& scene() const { return *m_scene; }
    bool escape(bool repeat = false) const
    {
        ax::EventKeyboard key(ax::EventKeyboard::KeyCode::KEY_ESCAPE, true, repeat);
        ax::Director::getInstance()->getEventDispatcher()->dispatchEvent(&key);
        return key.isStopped();
    }

private:
    ax::RefPtr<ax::Scene> m_scene;
    gameui::test::WidgetTestContext m_context;
    BackPage* m_base = nullptr;
};

void finishAnimation(UIWidget& widget, UIState target)
{
    for (int frame = 0; frame < 90 && widget.getState() != target; ++frame)
        TweenManager::update(kStep);
    REQUIRE(widget.getState() == target);
}
}  // namespace

TEST_SUITE("UIBack")
{
    TEST_CASE("startup takes priority, then the connection mask and the top rendered widget")
    {
        BackFixture fixture;
        auto& ui = fixture.ui();
        auto lower = ui.open<AnimatedOverlay>().lock();
        REQUIRE(lower);
        lower->showDone();
        auto top = ui.open<AnimatedOverlay>().lock();
        REQUIRE(top);
        CHECK(fixture.escape());
        CHECK(top->backs == 0);
        top->showDone();
        {
            StartupView startup(fixture.scene());
            startup.render({9, StartupPhase::Loading, 0.2f});
            CHECK(fixture.escape());
            const auto exit = startup.takeAction();
            REQUIRE(exit.has_value());
            CHECK(exit->action == StartupAction::Exit);
            CHECK(top->backs == 0);
        }
        ui.setBackBlocked(true);
        CHECK(ui.requestBack());
        CHECK(top->backs == 0);
        ui.setBackBlocked(false);
        CHECK(fixture.escape(true));
        CHECK(top->backs == 0);
        CHECK(fixture.escape());
        CHECK(top->backs == 1);
        REQUIRE(top->getState() == UIState::Hiding);
        CHECK(ui.requestBack());
        CHECK(lower->backs == 0);
        top->hideDone();
        CHECK(ui.requestBack());
        CHECK(lower->backs == 1);
        auto delayed = std::move(lower->hideDone);
        ui.closeAll();
        auto next = ui.open<UIWidget>().lock();
        delayed();
        CHECK(ui.getTopRenderedWidget() == next.get());
        CHECK(fixture.escape());
        CHECK(fixture.base().backs == 0);
        ui.closeAll();
        CHECK(fixture.escape());
        CHECK(fixture.base().backs == 1);
    }

    TEST_CASE("a dialog never confirms by escape and safe cancellation is delivered once")
    {
        BackFixture fixture;
        int confirmations = 0;
        int cancellations = 0;
        auto explicitChoice = MessageDialog::show("请选择", [&] { ++confirmations; }, [&] { ++cancellations; }).lock();
        REQUIRE(explicitChoice);
        finishAnimation(*explicitChoice, UIState::Visible);
        CHECK(fixture.escape());
        CHECK(explicitChoice->getState() == UIState::Visible);
        CHECK(cancellations == 0);
        auto dialog = MessageDialog::show("是否重试？", [&] { ++confirmations; }, [&] {
            ++cancellations;
            fixture.ui().requestBack();
        }, MessageDialog::BackPolicy::Cancel).lock();
        REQUIRE(dialog);
        finishAnimation(*dialog, UIState::Visible);
        CHECK(fixture.escape());
        CHECK(fixture.escape());
        dialog->getChild<GButton>("confirmButton")->dispatchEvent(UIEventType::Click);
        finishAnimation(*dialog, UIState::None);
        CHECK(confirmations == 0);
        CHECK(cancellations == 1);
        CHECK(fixture.ui().getTopRenderedWidget() == explicitChoice.get());
        CHECK(fixture.base().backs == 0);
    }

    TEST_CASE("NPC escape cancels without advancing or reaching the page")
    {
        int notifications = 0;
        BackFixture fixture;
        NpcDialogueParams params;
        params.name = "向导";
        params.text = "你好";
        params.onClosed = [&](bool completed) {
            CHECK_FALSE(completed);
            ++notifications;
        };
        auto npc = fixture.ui().open<NpcDialogue>(std::move(params)).lock();
        REQUIRE(npc);
        finishAnimation(*npc, UIState::Visible);
        CHECK(fixture.escape());
        CHECK(fixture.escape());
        finishAnimation(*npc, UIState::None);
        CHECK(notifications == 1);
        CHECK(fixture.base().backs == 0);
    }

    TEST_CASE("loading and active covered pages accept the same back button without touching content")
    {
        BackFixture fixture;
        auto& screens = fixture.screens();
        const auto push = screens.pushScreen<CoveredPage>();
        screens.update(kStep);
        REQUIRE(push.committed());
        auto* page = screens.getCurrentScreen();
        REQUIRE(page->isLoading());
        ax::RefPtr<GObject> button = page->getDisplayContent()->getChild("loadingBack");
        REQUIRE(button.get());
        CHECK(button->getHeight() >= 44);
        SUBCASE("still loading") {}
        SUBCASE("active but waiting for reveal")
        {
            for (int frame = 0; frame < 90 && page->isLoading(); ++frame)
            {
                ax::Director::getInstance()->getScheduler()->update(kStep);
                screens.update(kStep);
            }
            REQUIRE(page->isActive());
            REQUIRE(page->isLoadingCovered());
        }
        fixture.ui().setBackBlocked(true);
        button->dispatchEvent(UIEventType::Click);
        CHECK_FALSE(screens.isLeaving(*page));
        fixture.ui().setBackBlocked(false);
        button->dispatchEvent(UIEventType::Click);
        REQUIRE(screens.isLeaving(*page));
        fixture.escape();
        screens.update(kStep);
        REQUIRE(screens.getCurrentScreen() == &fixture.base());
        button->dispatchEvent(UIEventType::Click);
        CHECK(fixture.base().backs == 0);
    }

    TEST_CASE("dungeon touch and escape queue one pop and restore the original page")
    {
        BackFixture fixture;
        auto& config = mugen::conf::Config::instance();
        if (!config.loaded())
            REQUIRE(config.load("/mugen/config/config.bin"));
        auto& screens = fixture.screens();
        const auto push = screens.pushFrom<DungeonSelectScreen>(fixture.base(), DungeonSelectParams{});
        screens.update(kStep);
        REQUIRE(push.committed());
        auto* dungeon = dynamic_cast<DungeonSelectScreen*>(screens.getCurrentScreen());
        REQUIRE(dungeon);
        ax::RefPtr<GButton> button = dungeon->getChild<GButton>("btnBack");
        auto overlay = fixture.ui().open<UIWidget>().lock();
        REQUIRE(overlay);
        button->dispatchEvent(UIEventType::Click);
        CHECK_FALSE(screens.isLeaving(*dungeon));
        overlay->close();
        SUBCASE("touch first") { button->dispatchEvent(UIEventType::Click); }
        SUBCASE("escape first") { CHECK(fixture.escape()); }
        REQUIRE(screens.isLeaving(*dungeon));
        button->dispatchEvent(UIEventType::Click);
        fixture.escape();
        CHECK(screens.getCurrentScreen() == dungeon);
        screens.update(kStep);
        REQUIRE(screens.getCurrentScreen() == &fixture.base());
        CHECK(fixture.base().getContent()->isVisible());
        button->dispatchEvent(UIEventType::Click);
        CHECK(fixture.base().backs == 0);
    }
}
