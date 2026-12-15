#include "WidgetTestContext.h"
#include "doctest/doctest.h"
#include "net/NetAgent.h"
#include "net/client_game.pb.h"
#include "resource/ResourceLoaderRegistry.h"
#include "ui/core/Screen.h"
#include "ui/core/UIWidget.h"

#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

namespace
{
using namespace gameui;
using namespace fairygui;

static_assert(!std::is_base_of_v<net::NetAgent, Screen>);

constexpr float kStep = 1.0f / 60.0f;

// 仅控制单项资源的完成结果。调度、引用持有和遮盖都走生产路径。
class FailedResource final : public gameres::Resource
{
public:
    static constexpr auto kType = static_cast<gameres::ResourceType>(
        static_cast<uint16_t>(gameres::ResourceType::CustomBegin) + 71);
    explicit FailedResource(std::shared_ptr<int> releases) : Resource(kType), m_releases(std::move(releases)) {}
    std::string getKey() const override { return "screen-navigation-failure"; }
    void releaseHold() override { ++*m_releases; }

private:
    std::shared_ptr<int> m_releases;
};

struct Trace
{
    int constructed = 0;
    int prepared = 0;
    int created = 0;
    int entered = 0;
    int updated = 0;
    int readyChecks = 0;
    int revealed = 0;
    int backs = 0;
    int failures = 0;
    int deactivated = 0;
    int exited = 0;
    int destroyed = 0;
    bool loading = false;
    bool loadingBack = false;
    bool missingPackage = false;
    bool ready = true;
    std::shared_ptr<int> releases;
    std::weak_ptr<gameres::ResourceLoader> loader;
    std::function<void(Screen&)> prepare;
    std::function<void(Screen&)> create;
    std::function<void(Screen&)> enter;
    std::function<void(Screen&)> update;
    std::function<void(Screen&)> back;
    std::function<void(Screen&)> exit;
    std::function<bool(Screen&)> failed;
};

class PageAgent final : public net::NetAgent
{
public:
    using net::NetAgent::dispatchPush;
};

class ProbePage final : public Screen
{
public:
    std::shared_ptr<PageAgent> agent() const { return m_agent; }
    explicit ProbePage(Trace* trace) : m_trace(*trace) { ++m_trace.constructed; }
    ~ProbePage() override { ++m_trace.destroyed; }

    std::vector<std::string> getPackages() const override
    {
        if (m_trace.missingPackage)
            return {"UI/Common_Base", "UI/MissingNavigationTestPackage"};
        return {"UI/Common_Base"};
    }

    void onPrepareLoad() override
    {
        ++m_trace.prepared;
        if (m_trace.loading)
        {
            auto loader = std::make_shared<gameres::ResourceLoader>();
            if (m_trace.releases)
            {
                gameres::ResourceLoaderRegistry::getInstance().registerType<FailedResource>(
                    FailedResource::kType, [](std::shared_ptr<FailedResource>, const gameres::LoadTaskPtr& task) {
                        task->fail("Navigation test failure");
                    });
                loader->add<FailedResource>(m_trace.releases);
            }
            m_trace.loader = loader;
            setResourceLoader(std::move(loader));
        }
        if (m_trace.prepare)
            m_trace.prepare(*this);
    }

    GComponent* onCreateContent() override
    {
        ++m_trace.created;
        if (m_trace.create)
            m_trace.create(*this);
        return GComponent::create();
    }

    void onEnter() override
    {
        ++m_trace.entered;
        if (m_trace.enter)
            m_trace.enter(*this);
    }

    void onUpdate(float) override
    {
        ++m_trace.updated;
        if (m_trace.update)
            m_trace.update(*this);
    }

    bool isReadyToReveal() const override
    {
        ++m_trace.readyChecks;
        return m_trace.ready;
    }

    void onLoadingRevealed() override { ++m_trace.revealed; }
    bool allowsLoadingBack() const override { return m_trace.loadingBack; }
    void onBack() override
    {
        ++m_trace.backs;
        if (m_trace.back)
            m_trace.back(*this);
    }

    bool onResourceLoadFailed(const std::vector<gameres::ResourcePtr>& failed) override
    {
        CHECK(failed.size() == 1);
        ++m_trace.failures;
        return m_trace.failed && m_trace.failed(*this);
    }

    void onDeactivate() override
    {
        ++m_trace.deactivated;
        m_agent->detach();
    }

    void onExit() override
    {
        CHECK(m_trace.deactivated == 1);
        ++m_trace.exited;
        if (m_trace.exit)
            m_trace.exit(*this);
    }

private:
    Trace& m_trace;
    std::shared_ptr<PageAgent> m_agent = std::make_shared<PageAgent>();
};

class HideWidget final : public UIWidget
{
public:
    explicit HideWidget(std::function<void()> hide) : m_hide(std::move(hide)) {}
    void onHide() override { m_hide(); }

private:
    std::function<void()> m_hide;
};

class NavigationFixture
{
public:
    NavigationFixture()
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("ScreenNavigation", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        m_context.create();
        m_scene = ax::Scene::create();
        REQUIRE(m_scene);
        AppContext::get().init(m_scene.get());
        m_scene->onEnter();
        REQUIRE(GRoot::getInstance());
    }

    ~NavigationFixture() { m_scene->onExit(); }

    ScreenManager& screens() const { return *AppContext::get().screenManager(); }

    Screen& push(Trace& trace)
    {
        const auto push = screens().pushScreen<ProbePage>(&trace);
        REQUIRE(push.pending());
        REQUIRE(trace.constructed == 0);
        screens().update(kStep);
        REQUIRE(push.committed());
        REQUIRE(trace.constructed == 1);
        REQUIRE(screens().getCurrentScreen());
        return *screens().getCurrentScreen();
    }

    void finishLoad()
    {
        for (int frame = 0; frame < 180 && screens().isLoading(); ++frame)
        {
            ax::Director::getInstance()->getScheduler()->update(kStep);
            screens().update(kStep);
        }
        REQUIRE_FALSE(screens().isLoading());
    }

private:
    // 上下文先释放，保证管理器拆除 GRoot 时场景还存在。
    ax::RefPtr<ax::Scene> m_scene;
    gameui::test::WidgetTestContext m_context;
};
}  // namespace

TEST_SUITE("ScreenNavigation")
{
    TEST_CASE("two layers pop in update once without revealing the departing page")
    {
        Trace base, top;
        top.loading = true;
        NavigationTicket pop, duplicate;
        {
            NavigationFixture fixture;
            auto& screens = fixture.screens();
            auto& original = fixture.push(base);
            auto& page = fixture.push(top);
            REQUIRE_FALSE(original.getContent()->isVisible());
            fixture.finishLoad();
            REQUIRE(page.isActive());
            REQUIRE(page.isLoadingCovered());
            top.update = [&](Screen& self) {
                pop = screens.popFrom(self);
                duplicate = screens.popScreen();
                CHECK(pop.pending());
                CHECK(pop.id() == duplicate.id());
                CHECK(screens.isLeaving(self));
                screens.update(kStep);
                CHECK(screens.getCurrentScreen() == &self);
                CHECK(self.isLoadingCovered());
                CHECK(top.destroyed == 0);
            };
            screens.update(kStep);
            CHECK(pop.committed());
            CHECK(duplicate.committed());
            CHECK_FALSE(pop.cancel());
            CHECK(top.updated == 1);
            CHECK(top.readyChecks == 0);
            CHECK(top.revealed == 0);
            CHECK(top.exited == 1);
            CHECK(top.destroyed == 1);
            CHECK(top.loader.expired());
            REQUIRE(screens.getCurrentScreen() == &original);
            CHECK(original.getContent()->isVisible());
            CHECK(screens.popFrom(original).status() == NavigationStatus::Rejected);
            screens.update(kStep);
            CHECK(base.entered == 1);
            CHECK(base.updated == 1);
        }
        CHECK(base.exited == 1);
        CHECK(base.destroyed == 1);
        CHECK(pop.committed());
    }

    TEST_CASE("back dispatches once to the visible top and never through a widget")
    {
        Trace base, middle, top;
        NavigationTicket back;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        fixture.push(base);
        auto& covered = fixture.push(middle);
        auto& page = fixture.push(top);
        auto* ui = screens.getUIManager();
        top.back = [&](Screen& self) {
            back = screens.popFrom(self);
            screens.requestBack();
            screens.update(kStep);
            CHECK(back.pending());
            CHECK(screens.getCurrentScreen() == &self);
        };
        ui->setBackBlocked(true);
        ui->requestBack();
        ui->setBackBlocked(false);
        auto overlay = ui->open<HideWidget>([] {}).lock();
        REQUIRE(overlay);
        screens.requestBack();
        CHECK(top.backs == 0);
        overlay->close();
        page.getContent()->setVisible(false);
        screens.requestBack();
        CHECK(top.backs == 0);
        page.getContent()->setVisible(true);
        CHECK(screens.popFrom(covered).status() == NavigationStatus::Expired);
        ui->requestBack();
        ui->requestBack();
        REQUIRE(back.pending());
        screens.update(kStep);
        CHECK(back.committed());
        CHECK(top.backs == 1);
        CHECK(middle.backs == 0);
        CHECK(screens.getCurrentScreen() == &covered);
    }

    TEST_CASE("hide and exit keep their old generation while enter queues the next turn")
    {
        Trace base, top, next, last, stale;
        NavigationTicket staleHide, staleExit, nextPush, replacement;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        fixture.push(base);
        auto& page = fixture.push(top);
        auto widget = screens.getUIManager()->open<HideWidget>([&] {
            CHECK(screens.isLeaving(page));
            staleHide = screens.pushFrom<ProbePage>(page, &stale);
            screens.update(kStep);
            CHECK(staleHide.pending());
            CHECK_FALSE(replacement.cancel());
            CHECK(top.destroyed == 0);
        }).lock();
        REQUIRE(widget);
        top.exit = [&](Screen& self) {
            staleExit = screens.pushFrom<ProbePage>(self, &stale);
            CHECK(staleExit.id() == staleHide.id());
        };
        next.enter = [&](Screen& self) {
            nextPush = screens.pushFrom<ProbePage>(self, &last);
            screens.update(kStep);
            CHECK(nextPush.pending());
            CHECK(last.constructed == 0);
        };
        replacement = screens.switchFrom<ProbePage>(page, &next);
        screens.update(kStep);
        REQUIRE(replacement.committed());
        CHECK(staleHide.pending());
        CHECK(staleExit.pending());
        CHECK(nextPush.pending());
        CHECK(top.destroyed == 1);
        CHECK(base.destroyed == 1);
        CHECK(next.entered == 1);
        CHECK(next.updated == 0);
        screens.update(kStep);
        CHECK(staleHide.status() == NavigationStatus::Expired);
        CHECK(staleExit.status() == NavigationStatus::Expired);
        CHECK(stale.constructed == 0);
        CHECK(nextPush.committed());
        CHECK(last.entered == 1);
        CHECK(next.updated == 0);
    }

    TEST_CASE("pop owner hide cannot pop the newly exposed page")
    {
        Trace base, middle, top;
        NavigationTicket hidden;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        fixture.push(base);
        auto& original = fixture.push(middle);
        auto& page = fixture.push(top);
        auto widget = screens.getUIManager()->open<HideWidget>([&] {
            hidden = screens.popFrom(page);
            CHECK(hidden.pending());
            CHECK(screens.getCurrentScreen() == &page);
        }).lock();
        REQUIRE(widget);
        const auto pop = screens.popScreen();
        screens.update(kStep);
        CHECK(pop.committed());
        CHECK(hidden.pending());
        screens.update(kStep);
        CHECK(hidden.status() == NavigationStatus::Expired);
        CHECK(screens.getCurrentScreen() == &original);
        CHECK(middle.updated == 1);
        CHECK(middle.destroyed == 0);
    }

    TEST_CASE("a hide animation completion and late screen click cannot navigate twice")
    {
        Trace base, top;
        NavigationTicket pop;
        int clicks = 0;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        auto& original = fixture.push(base);
        auto& page = fixture.push(top);
        ax::RefPtr<GComponent> content(page.getContent());
        page.addClickListener(content.get(), [&](EventContext*) { ++clicks; });
        content->dispatchEvent(UIEventType::Click);
        CHECK(clicks == 1);
        auto widget = screens.getUIManager()->open<HideWidget>([&] {
            pop = screens.popFrom(page);
            CHECK(pop.pending());
            CHECK(top.destroyed == 0);
        }).lock();
        REQUIRE(widget);
        widget->close();
        REQUIRE(pop.pending());
        CHECK(widget->getState() == UIState::None);
        content->dispatchEvent(UIEventType::Click);
        CHECK(clicks == 1);
        screens.update(kStep);
        REQUIRE(pop.committed());
        REQUIRE(screens.getCurrentScreen() == &original);
        content->dispatchEvent(UIEventType::Click);
        CHECK(clicks == 1);
        CHECK(top.destroyed == 1);
    }

    TEST_CASE("network push queues navigation until typed dispatch has returned")
    {
        int received = 0;
        Trace base, top;
        NavigationTicket pop;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        auto& original = fixture.push(base);
        auto& page = static_cast<ProbePage&>(fixture.push(top));
        auto agent = page.agent();
        agent->listenPush([&](PB::Game::AccountKickedPush&) {
            if (++received != 1)
                return;
            pop = screens.popFrom(page);
            CHECK(pop.pending());
            CHECK(page.isActive());
            CHECK(top.destroyed == 0);
        });
        PB::Game::AccountKickedPush push;
        std::string bytes;
        REQUIRE(push.SerializeToString(&bytes));
        const auto dispatch = [bytes](PageAgent& target) {
            target.dispatchPush(static_cast<uint16_t>(PB::Game::AccountKickedPush::Id), bytes);
        };
        top.exit = [dispatch, &received](Screen& self) {
            dispatch(*static_cast<ProbePage&>(self).agent());
            CHECK(received == 1);
        };
        dispatch(*agent);
        REQUIRE(received == 1);
        REQUIRE(pop.pending());
        CHECK(screens.getCurrentScreen() == &page);
        screens.update(kStep);
        CHECK(pop.committed());
        CHECK(screens.getCurrentScreen() == &original);
        CHECK(top.updated == 0);
        CHECK(top.destroyed == 1);
        CHECK(top.deactivated == 1);
        CHECK(top.exited == 1);
        dispatch(*agent);
        CHECK(received == 1);
    }

    TEST_CASE("same source keeps first arguments, rejects conflicts and allows cancellation")
    {
        Trace base, first, other;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        NavigationTicket empty;
        CHECK(empty.id() == 0);
        CHECK_FALSE(static_cast<bool>(empty));
        CHECK_FALSE(empty.cancel());
        CHECK(screens.popScreen().status() == NavigationStatus::Rejected);
        auto& page = fixture.push(base);
        auto* target = &first;
        auto push = screens.pushFrom<ProbePage>(page, target);
        target = &other;
        const auto duplicate = screens.pushFrom<ProbePage>(page, target);
        CHECK(duplicate.id() == push.id());
        CHECK(screens.switchFrom<ProbePage>(page, target).status() == NavigationStatus::Rejected);
        CHECK(screens.pushFrom<Screen>(page).status() == NavigationStatus::Rejected);
        CHECK(duplicate.cancel());
        CHECK(push.status() == NavigationStatus::Cancelled);
        CHECK_FALSE(static_cast<bool>(push));
        CHECK_FALSE(screens.isLeaving(page));
        target = &first;
        const auto retry = screens.pushFrom<ProbePage>(page, target);
        target = &other;
        CHECK(retry.id() != push.id());
        CHECK(screens.pushFrom<ProbePage>(page, target).id() == retry.id());
        screens.update(kStep);
        CHECK(retry.committed());
        CHECK(first.constructed == 1);
        CHECK(other.constructed == 0);
        CHECK(push.status() == NavigationStatus::Cancelled);
    }

    TEST_CASE("page switch and push recheck account and character even if the session generation did not change")
    {
        Trace base, stale;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        auto& page = fixture.push(base);
        auto& session = *AppContext::get().gameSession();
        session.account.playerID = 1001;
        session.selectedCharacterID = 99;
        const auto identity = session.party.begin(PartyPlayerId{1001}, 99);
        NavigationTicket ticket;
        SUBCASE("account changed after switchFrom")
        {
            ticket = screens.switchFrom<ProbePage>(page, &stale);
            session.account.playerID = 1002;
        }
        SUBCASE("character changed after pushFrom")
        {
            ticket = screens.pushFrom<ProbePage>(page, &stale);
            session.selectedCharacterID = 100;
        }
        REQUIRE(ticket.pending());
        REQUIRE(session.party.identity() == identity);
        screens.update(kStep);
        CHECK(ticket.status() == NavigationStatus::Expired);
        CHECK(stale.constructed == 0);
        REQUIRE(screens.getCurrentScreen() == &page);
        CHECK_FALSE(screens.isLeaving(page));
        CHECK(page.getContent()->isVisible());
        CHECK(base.exited == 0);
        screens.update(kStep);
        CHECK(base.updated == 1);
    }

    TEST_CASE("page navigation expires when the same character starts another session")
    {
        Trace base, stale, fresh;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        auto& page = fixture.push(base);
        auto& party = AppContext::get().gameSession()->party;
        party.begin(PartyPlayerId{1001}, 99);
        const auto previous = screens.pushFrom<ProbePage>(page, &stale);
        party.begin(PartyPlayerId{1001}, 99);
        SUBCASE("no replacement")
        {
            screens.update(kStep);
            CHECK(screens.getCurrentScreen() == &page);
            CHECK_FALSE(screens.isLeaving(page));
        }
        SUBCASE("same target in the new session")
        {
            const auto next = screens.pushFrom<ProbePage>(page, &fresh);
            CHECK(next.id() != previous.id());
            screens.update(kStep);
            CHECK(next.committed());
            CHECK(fresh.entered == 1);
        }
        CHECK(previous.status() == NavigationStatus::Expired);
        CHECK(stale.constructed == 0);
    }

    TEST_CASE("authority revalidates identity before construction and honors priority and cancellation")
    {
        Trace base, page, entry, returning, reset;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        auto& current = fixture.push(base);
        const auto normal = screens.pushFrom<ProbePage>(current, &page);
        const auto enter = screens.switchFor<ProbePage>(NavigationPriority::Entry, [] { return true; }, &entry);
        const auto leave = screens.switchFor<ProbePage>(NavigationPriority::Return, [] { return true; }, &returning);
        auto identity = std::make_shared<int>(1);
        const auto logout = screens.switchFor<ProbePage>(NavigationPriority::SessionReset,
                                                        [identity] { return *identity == 1; }, &reset);
        SUBCASE("session reset wins")
        {
            screens.update(kStep);
            CHECK(logout.committed());
            CHECK(reset.constructed == 1);
            CHECK(leave.status() == NavigationStatus::Expired);
            CHECK(returning.constructed == 0);
            CHECK(entry.constructed == 0);
        }
        SUBCASE("identity expired before commit")
        {
            *identity = 2;
            screens.update(kStep);
            CHECK(logout.status() == NavigationStatus::Expired);
            CHECK(leave.committed());
            CHECK(enter.status() == NavigationStatus::Expired);
            CHECK(returning.constructed == 1);
            CHECK(reset.constructed == 0);
            CHECK(entry.constructed == 0);
        }
        SUBCASE("withdrawn return allows entry")
        {
            CHECK(logout.cancel());
            CHECK(leave.cancel());
            screens.update(kStep);
            CHECK(enter.committed());
            CHECK(entry.constructed == 1);
            CHECK(reset.constructed == 0);
            CHECK(returning.constructed == 0);
        }
        CHECK(normal.status() == NavigationStatus::Expired);
        CHECK(page.constructed == 0);
        CHECK(base.updated == 0);
    }

    TEST_CASE("independent deliveries recheck cancellation and do not merge different runs")
    {
        Trace base, first, second;
        NavigationTicket cancelled;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        fixture.push(base);
        cancelled = screens.switchFor<ProbePage>(NavigationPriority::Entry, [&] {
            screens.update(kStep);
            CHECK(cancelled.cancel());
            return true;
        }, &first);
        const auto other = screens.switchFor<ProbePage>(NavigationPriority::Entry, [] { return true; }, &second);
        CHECK(cancelled.id() != other.id());
        screens.update(kStep);
        CHECK(cancelled.status() == NavigationStatus::Cancelled);
        CHECK(first.constructed == 0);
        CHECK(other.committed());
        CHECK(second.entered == 1);
    }

    TEST_CASE("failed candidate preserves the active page and owner widgets")
    {
        Trace base, bad;
        bad.missingPackage = true;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        auto& page = fixture.push(base);
        auto widget = screens.getUIManager()->open<HideWidget>([] {}).lock();
        REQUIRE(widget);
        const auto failed = screens.switchFrom<ProbePage>(page, &bad);
        screens.update(kStep);
        CHECK(failed.status() == NavigationStatus::Rejected);
        CHECK_FALSE(static_cast<bool>(failed));
        CHECK(bad.constructed == 1);
        CHECK(bad.destroyed == 1);
        CHECK(bad.deactivated == 1);
        CHECK(bad.prepared == 0);
        CHECK(bad.exited == 0);
        REQUIRE(screens.getCurrentScreen() == &page);
        CHECK(page.getContent()->isVisible());
        CHECK(widget->getState() == UIState::Visible);
        CHECK_FALSE(screens.isLeaving(page));
        screens.update(kStep);
        CHECK(base.updated == 1);
    }

    TEST_CASE("loading back uses the cover only and detaches retained buttons")
    {
        Trace base, top;
        top.loading = true;
        top.loadingBack = true;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        auto& original = fixture.push(base);
        auto& page = fixture.push(top);
        REQUIRE(page.isLoading());
        REQUIRE(page.getContent() == nullptr);
        ax::RefPtr<GComponent> cover(page.getDisplayContent());
        REQUIRE(cover);
        ax::RefPtr<GObject> button(cover->getChild("loadingBack"));
        REQUIRE(button);
        CHECK(screens.pushFrom<Screen>(page).status() == NavigationStatus::Rejected);
        CHECK(screens.switchFrom<Screen>(page).status() == NavigationStatus::Rejected);
        SUBCASE("touch then keyboard while loading")
        {
            screens.getUIManager()->setBackBlocked(true);
            button->dispatchEvent(UIEventType::Click);
            CHECK_FALSE(screens.isLeaving(page));
            screens.getUIManager()->setBackBlocked(false);
            button->dispatchEvent(UIEventType::Click);
            CHECK(screens.isLeaving(page));
            screens.getUIManager()->requestBack();
            CHECK(top.entered == 0);
        }
        SUBCASE("keyboard while active but not revealed")
        {
            fixture.finishLoad();
            REQUIRE(page.isActive());
            REQUIRE(page.isLoadingCovered());
            screens.requestBack();
            CHECK(screens.isLeaving(page));
            CHECK(top.entered == 1);
        }
        const auto pop = screens.popFrom(page);
        REQUIRE(pop.pending());
        screens.update(kStep);
        REQUIRE(pop.committed());
        REQUIRE(screens.getCurrentScreen() == &original);
        CHECK(cover->getParent() == nullptr);
        CHECK(top.backs == 0);
        CHECK(top.updated == 0);
        CHECK(top.revealed == 0);
        CHECK(top.exited == top.entered);
        CHECK(top.destroyed == 1);
        CHECK(top.loader.expired());
        button->dispatchEvent(UIEventType::Click);
        CHECK(base.backs == 0);
        CHECK_FALSE(screens.isLeaving(original));
    }

    TEST_CASE("loading back requires both permission and a previous page")
    {
        Trace base, top, reset;
        top.loading = true;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        SUBCASE("bottom") { top.loadingBack = true; }
        SUBCASE("blocked by page") { fixture.push(base); }
        auto& page = fixture.push(top);
        REQUIRE(page.isLoading());
        CHECK(page.getDisplayContent()->getChild("loadingBack") == nullptr);
        screens.requestBack();
        CHECK_FALSE(screens.isLeaving(page));
        CHECK(top.backs == 0);
        const auto priority = top.loadingBack ? NavigationPriority::SessionReset : NavigationPriority::Entry;
        const auto ticket = screens.switchFor<ProbePage>(priority, [] { return true; }, &reset);
        screens.update(kStep);
        CHECK(ticket.committed());
        CHECK(top.loader.expired());
        CHECK(top.exited == 0);
        CHECK(top.destroyed == 1);
        CHECK(reset.entered == 1);
    }

    TEST_CASE("authoritative duel entry revalidates before interrupting a running loader")
    {
        Trace base, loading, duel;
        loading.loading = true;
        loading.releases = std::make_shared<int>(0);
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        auto& party = AppContext::get().gameSession()->party;
        const auto identity = party.begin(PartyPlayerId{1001}, 99);
        fixture.push(base);
        auto& page = fixture.push(loading);
        // 加载器已启动，尚未让调度器派发第一项任务。
        screens.update(kStep);
        REQUIRE(screens.isLoading());
        REQUIRE_FALSE(loading.loader.expired());
        REQUIRE(loading.loader.lock()->isStarted());
        ax::RefPtr<GComponent> cover(page.getDisplayContent());
        REQUIRE(cover->getParent());
        const auto entry = screens.switchFor<ProbePage>(NavigationPriority::Entry, [identity] {
            return AppContext::get().gameSession()->party.matches(identity);
        }, &duel);
        REQUIRE(entry.pending());
        CHECK(duel.constructed == 0);
        CHECK(screens.getCurrentScreen() == &page);
        SUBCASE("valid entry interrupts loading at the safe point")
        {
            screens.update(kStep);
            REQUIRE(entry.committed());
            CHECK(duel.entered == 1);
            CHECK(loading.destroyed == 1);
            CHECK(loading.loader.expired());
            CHECK(cover->getParent() == nullptr);
            CHECK(base.exited == 1);
            ax::Director::getInstance()->getScheduler()->update(kStep);
            CHECK(loading.failures == 0);
        }
        SUBCASE("expired entry leaves the running loader intact")
        {
            party.begin(PartyPlayerId{1001}, 100);
            screens.update(kStep);
            REQUIRE(entry.status() == NavigationStatus::Expired);
            CHECK(duel.constructed == 0);
            REQUIRE(screens.getCurrentScreen() == &page);
            CHECK(screens.isLoading());
            CHECK_FALSE(screens.isLeaving(page));
            CHECK_FALSE(loading.loader.expired());
            CHECK(cover->getParent() != nullptr);
            fixture.finishLoad();
            CHECK(loading.failures == 1);
            CHECK(*loading.releases == 1);
            CHECK(base.exited == 0);
        }
        CHECK(loading.entered == 0);
        CHECK(loading.exited == 0);
        CHECK(loading.revealed == 0);
    }

    TEST_CASE("a borrowed batch cancelled before dispatch cannot strand the screen in Loading")
    {
        Trace base, top;
        top.loading = true;
        top.releases = std::make_shared<int>(0);
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        auto& original = fixture.push(base);
        fixture.push(top);
        auto owner = top.loader.lock();
        REQUIRE(owner);
        REQUIRE_FALSE(owner->isStarted());
        owner->start(nullptr, [](const auto&) { FAIL("cancelled batch completed"); });
        screens.update(kStep);
        REQUIRE(screens.isLoading());
        REQUIRE_FALSE(owner->isFinished());
        owner->cancel();
        CHECK(owner->isFinished());
        fixture.finishLoad();
        CHECK(top.failures <= 1);
        CHECK(top.created == 0);
        CHECK(top.entered == 0);
        CHECK(top.revealed == 0);
        CHECK(top.destroyed == 1);
        REQUIRE(screens.getCurrentScreen() == &original);
        CHECK(original.getContent()->isVisible());
        owner.reset();
        CHECK(top.loader.expired());
        ax::Director::getInstance()->getScheduler()->update(kStep);
        CHECK(*top.releases == 0);
    }

    TEST_CASE("resource failure returns to the previous page without creating content")
    {
        Trace base, top;
        top.loading = true;
        top.releases = std::make_shared<int>(0);
        NavigationTicket pop;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        auto& original = fixture.push(base);
        fixture.push(top);
        SUBCASE("fatal error rolls back") { top.failed = [](Screen&) { return false; }; }
        SUBCASE("callback requests pop and allows loading to proceed")
        {
            top.failed = [&](Screen& self) {
                pop = screens.popFrom(self);
                screens.update(kStep);
                CHECK(pop.pending());
                CHECK(self.isLoading());
                return true;
            };
        }
        fixture.finishLoad();
        if (pop.id())
            CHECK(pop.committed());
        CHECK(top.failures == 1);
        CHECK(top.created == 0);
        CHECK(top.entered == 0);
        CHECK(top.exited == 0);
        CHECK(top.destroyed == 1);
        CHECK(*top.releases == 1);
        CHECK(top.loader.expired());
        REQUIRE(screens.getCurrentScreen() == &original);
        CHECK(original.getContent()->isVisible());
    }

    TEST_CASE("fatal loading failure at the bottom releases the loader and shows one exit prompt")
    {
        Trace bottom;
        bottom.loading = true;
        bottom.releases = std::make_shared<int>(0);
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        auto& page = fixture.push(bottom);
        fixture.finishLoad();
        REQUIRE(screens.getCurrentScreen() == &page);
        CHECK_FALSE(page.isActive());
        CHECK_FALSE(page.isLoadingCovered());
        CHECK(bottom.loader.expired());
        CHECK(*bottom.releases == 1);
        auto* prompt = screens.getUIManager()->getTopRenderedWidget();
        REQUIRE(prompt);
        screens.update(kStep);
        CHECK(screens.getUIManager()->getTopRenderedWidget() == prompt);
        CHECK(bottom.failures == 1);
        CHECK(bottom.entered == 0);
        CHECK(bottom.exited == 0);
        CHECK(bottom.updated == 0);
    }

    TEST_CASE("prepare and creation can leave before enter, or resume once after cancellation")
    {
        Trace base, top;
        NavigationTicket pop;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        fixture.push(base);
        const auto leave = [&](Screen& self) { pop = screens.popFrom(self); };
        bool resume = false;
        SUBCASE("leave during prepare") { top.prepare = leave; }
        SUBCASE("leave during creation") { top.create = leave; }
        SUBCASE("resume after prepare")
        {
            top.prepare = leave;
            resume = true;
        }
        SUBCASE("resume after creation")
        {
            top.create = leave;
            resume = true;
        }
        auto agent = static_cast<ProbePage&>(fixture.push(top)).agent();
        REQUIRE(pop.pending());
        CHECK(top.entered == 0);
        CHECK(top.deactivated == 0);
        int received = 0;
        agent->listenPush([&](PB::Game::AccountKickedPush&) { ++received; });
        const auto dispatch = [&] { agent->dispatchPush(static_cast<uint16_t>(PB::Game::AccountKickedPush::Id), ""); };
        dispatch();
        REQUIRE(received == 1);
        if (!resume)
        {
            screens.update(kStep);
            CHECK(pop.committed());
            CHECK(top.destroyed == 1);
            CHECK(top.exited == 0);
            CHECK(top.deactivated == 1);
            dispatch();
            CHECK(received == 1);
        }
        else
        {
            CHECK(pop.cancel());
            screens.update(kStep);
            CHECK(top.prepared == 1);
            CHECK(top.created == 1);
            CHECK(top.entered == 1);
            CHECK(top.updated == 0);
            CHECK(top.deactivated == 0);
            dispatch();
            CHECK(received == 2);
        }
    }

    TEST_CASE("loading completion can pop during enter without revealing or updating")
    {
        Trace base, top;
        top.loading = true;
        NavigationTicket pop;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        auto& original = fixture.push(base);
        top.enter = [&](Screen& self) {
            pop = screens.popFrom(self);
            screens.update(kStep);
            CHECK(pop.pending());
            CHECK(self.isLoadingCovered());
            CHECK(self.isActive());
            CHECK(top.destroyed == 0);
        };
        fixture.push(top);
        fixture.finishLoad();
        CHECK(pop.committed());
        CHECK(top.entered == 1);
        CHECK(top.exited == 1);
        CHECK(top.destroyed == 1);
        CHECK(top.updated == 0);
        CHECK(top.revealed == 0);
        CHECK(screens.getCurrentScreen() == &original);
    }

    TEST_CASE("successful reveal retires the cover and borrowed loader remains usable")
    {
        Trace base, top;
        top.loading = true;
        top.loadingBack = true;
        NavigationFixture fixture;
        auto& screens = fixture.screens();
        fixture.push(base);
        auto& page = fixture.push(top);
        auto shared = top.loader.lock();
        REQUIRE(shared);
        ax::RefPtr<GObject> button(page.getDisplayContent()->getChild("loadingBack"));
        REQUIRE(button);
        fixture.finishLoad();
        screens.update(kStep);
        CHECK_FALSE(page.isLoadingCovered());
        CHECK(top.revealed == 1);
        button->dispatchEvent(UIEventType::Click);
        CHECK(top.backs == 0);
        CHECK_FALSE(screens.isLeaving(page));
        auto pop = screens.popFrom(page);
        screens.update(kStep);
        REQUIRE(pop.committed());
        CHECK(top.exited == 1);
        CHECK(shared->isFinished());
        CHECK(shared.use_count() == 1);
        shared.reset();
        CHECK(top.loader.expired());
    }

    TEST_CASE("closing the manager expires queued work and rejects requests during exit")
    {
        Trace base, candidate;
        NavigationTicket pending, duringExit;
        {
            NavigationFixture fixture;
            auto& screens = fixture.screens();
            fixture.push(base);
            pending = screens.pushScreen<ProbePage>(&candidate);
            base.exit = [&](Screen& self) {
                auto* owner = self.getScreenManager();
                duringExit = owner->switchFrom<ProbePage>(self, &candidate);
                owner->update(kStep);
            };
        }
        CHECK(pending.status() == NavigationStatus::Expired);
        CHECK(duringExit.status() == NavigationStatus::Rejected);
        CHECK(candidate.constructed == 0);
        CHECK(base.updated == 0);
        CHECK(base.exited == 1);
        CHECK(base.destroyed == 1);
    }
}
