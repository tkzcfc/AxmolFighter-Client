#include "WidgetTestContext.h"
#include "ui/core/Screen.h"
#include "ui/widgets/common/MessageDialog.h"
#include "ui/widgets/login/ConnectionFeedback.h"

#include <memory>

namespace
{
using namespace gameui;
using namespace fairygui;

constexpr float kStep = 1.0f / 60.0f;

class FeedbackPage final : public Screen
{
public:
    void onBack() override { ++m_backs; }
    int backs() const { return m_backs; }

private:
    int m_backs = 0;
};

void waitFor(UIWidget& widget, UIState state)
{
    for (int frame = 0; frame < 90 && widget.getState() != state; ++frame)
        TweenManager::update(kStep);
    REQUIRE(widget.getState() == state);
}

class FeedbackFixture
{
public:
    FeedbackFixture()
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("ConnectionFeedback", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        m_context.create();
        m_scene = ax::Scene::create();
        AppContext::get().init(m_scene.get());
        m_scene->onEnter();
        auto* screens = AppContext::get().screenManager();
        const auto ticket = screens->pushScreen<FeedbackPage>();
        screens->update(kStep);
        REQUIRE(ticket.committed());
        m_page = dynamic_cast<FeedbackPage*>(screens->getCurrentScreen());
        REQUIRE(m_page);
        m_children = GRoot::getInstance()->numChildren();
        REQUIRE_FALSE(ui().backBlocked());
    }

    ~FeedbackFixture() { m_scene->onExit(); }
    UIManager& ui() const { return *AppContext::get().uiManager(); }

    void escape() const
    {
        ax::EventKeyboard key(ax::EventKeyboard::KeyCode::KEY_ESCAPE, true, false);
        ax::Director::getInstance()->getEventDispatcher()->dispatchEvent(&key);
        CHECK(key.isStopped());
    }

    std::shared_ptr<MessageDialog> prompt() const
    {
        auto* dialog = dynamic_cast<MessageDialog*>(ui().getTopRenderedWidget());
        REQUIRE(dialog);
        auto owner = std::static_pointer_cast<MessageDialog>(dialog->shared_from_this());
        waitFor(*owner, UIState::Visible);
        CHECK_FALSE(ui().backBlocked());
        CHECK(GRoot::getInstance()->numChildren() == m_children);
        escape();
        CHECK(m_page->backs() == 0);
        REQUIRE(owner->getState() == UIState::Visible);
        REQUIRE(ui().getTopRenderedWidget() == dialog);
        return owner;
    }

    void checkMask() const
    {
        CHECK(ui().backBlocked());
        CHECK(GRoot::getInstance()->numChildren() == m_children + 1);
        escape();
        CHECK(m_page->backs() == 0);
    }

    void checkReleased() const
    {
        CHECK_FALSE(ui().backBlocked());
        CHECK_FALSE(ui().hasRenderedWidget());
        CHECK(GRoot::getInstance()->numChildren() == m_children);
        CHECK(m_page->backs() == 0);
        escape();
        CHECK(m_page->backs() == 1);
    }

private:
    ax::RefPtr<ax::Scene> m_scene;
    gameui::test::WidgetTestContext m_context;
    FeedbackPage* m_page = nullptr;
    int m_children = 0;
};
}  // namespace

TEST_SUITE("ConnectionFeedback")
{
    TEST_CASE("progress gives way to exactly one explicit retry or return to login")
    {
        int retries = 0;
        int logins = 0;
        FeedbackFixture fixture;
        ConnectionFeedback feedback;
        feedback.showProgress("正在连接");
        feedback.showProgress("正在重连");
        fixture.checkMask();
        feedback.showRetry([&] { ++retries; }, [&] { ++logins; });
        auto dialog = fixture.prompt();
        CHECK(retries == 0);
        CHECK(logins == 0);
        auto* retry = dialog->getChild<GButton>("confirmButton");
        auto* login = dialog->getChild<GButton>("cancelButton");
        REQUIRE(retry);
        REQUIRE(login);
        CHECK(retry->getTitle() == "重试");
        CHECK(login->getTitle() == "返回登录");
        bool retryFirst = false;
        SUBCASE("retry") { retryFirst = true; }
        SUBCASE("return to login") { retryFirst = false; }
        (retryFirst ? retry : login)->dispatchEvent(UIEventType::Click);
        CHECK(retries == (retryFirst ? 1 : 0));
        CHECK(logins == (retryFirst ? 0 : 1));
        login->dispatchEvent(UIEventType::Click);
        retry->dispatchEvent(UIEventType::Click);
        waitFor(*dialog, UIState::None);
        CHECK(retries == (retryFirst ? 1 : 0));
        CHECK(logins == (retryFirst ? 0 : 1));
        fixture.checkReleased();
    }

    TEST_CASE("replacement notice ignores stale choices and acknowledges once")
    {
        int stale = 0;
        int acknowledgements = 0;
        FeedbackFixture fixture;
        ConnectionFeedback feedback;
        feedback.showRetry([&] { ++stale; }, [&] { ++stale; });
        auto old = fixture.prompt();
        // 保留按钮以模拟弹窗移除后才送达的点击。
        ax::RefPtr<GButton> retry(old->getChild<GButton>("confirmButton"));
        ax::RefPtr<GButton> login(old->getChild<GButton>("cancelButton"));
        feedback.showNotice("服务器维护中", [&] { ++acknowledgements; });
        auto notice = fixture.prompt();
        REQUIRE(old->getState() == UIState::None);
        retry->dispatchEvent(UIEventType::Click);
        login->dispatchEvent(UIEventType::Click);
        CHECK(acknowledgements == 0);
        auto* acknowledge = notice->getChild<GButton>("confirmButtonCenter");
        REQUIRE(acknowledge);
        acknowledge->dispatchEvent(UIEventType::Click);
        acknowledge->dispatchEvent(UIEventType::Click);
        waitFor(*notice, UIState::None);
        CHECK(stale == 0);
        CHECK(acknowledgements == 1);
        fixture.checkReleased();
    }

    TEST_CASE("hide and destruction revoke a pending notice")
    {
        int acknowledgements = 0;
        FeedbackFixture fixture;
        auto feedback = std::make_unique<ConnectionFeedback>();
        auto token = std::make_shared<int>(1);
        std::weak_ptr<int> captured = token;
        feedback->showNotice("连接已断开", [&, token] { acknowledgements += *token; });
        token.reset();
        auto notice = fixture.prompt();
        REQUIRE_FALSE(captured.expired());
        ax::RefPtr<GButton> acknowledge(notice->getChild<GButton>("confirmButtonCenter"));
        SUBCASE("hide") { feedback->hide(); }
        SUBCASE("destroy") { feedback.reset(); }
        waitFor(*notice, UIState::None);
        CHECK(captured.expired());
        acknowledge->dispatchEvent(UIEventType::Click);
        CHECK(acknowledgements == 0);
        fixture.checkReleased();
    }

    TEST_CASE("progress releases only its own Back lock")
    {
        FeedbackFixture fixture;
        auto feedback = std::make_unique<ConnectionFeedback>();
        bool alreadyBlocked = false;
        SUBCASE("hide") { alreadyBlocked = false; }
        SUBCASE("preserve another lock") { alreadyBlocked = true; }
        fixture.ui().setBackBlocked(alreadyBlocked);
        feedback->showProgress("正在连接");
        fixture.checkMask();
        feedback->hide();
        CHECK(fixture.ui().backBlocked() == alreadyBlocked);
        if (alreadyBlocked)
            fixture.ui().setBackBlocked(false);
        feedback->showProgress("正在重连");
        fixture.checkMask();
        feedback.reset();
        fixture.checkReleased();
    }
}
