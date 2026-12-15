#include "doctest/doctest.h"
#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "WidgetTestContext.h"
#    include "model/GameSessionModel.h"
#    include "ui/core/FGUIPackageManager.h"
#    include "ui/party/PartyInvitePrompt.h"
#    include "ui/party/TeamPanel.h"

#    include <memory>
#    include <optional>
#    include <string>
#    include <utility>
#    include <vector>

namespace gameui::test
{
// Defer the production callbacks without a transport or a replacement model.
// All assertions below read the real published controls after PartySession changes.
class PartyUiStateAccess
{
public:
    static void browse(TeamPanel& panel, std::vector<PartySummary> entries)
    {
        panel.m_browseEntries = std::move(entries);
        panel.m_browseLoadController->setSelectedPage("ready");
    }

    static PartyClient::InspectCallback inspect(TeamPanel& panel, int index)
    {
        panel.m_selectedBrowse = index;
        return panel.beginInspect(panel.m_browseEntries.at(static_cast<size_t>(index)).partyId);
    }

    static PartyClient::OpCallback join(TeamPanel& panel)
    {
        return panel.beginJoinRequest(panel.m_browseEntries.at(static_cast<size_t>(panel.m_selectedBrowse)).partyId);
    }

    static PartyClient::OpCallback create(TeamPanel& panel) { return panel.beginCreateRequest(); }

    static void players(InvitePlayerDialog& dialog, std::vector<PartyEligiblePlayer> players)
    {
        dialog.rebuildPlayerRows(std::move(players));
    }
};
}  // namespace gameui::test

namespace
{
using namespace gameui;
using namespace fairygui;
using Access = gameui::test::PartyUiStateAccess;

constexpr PartyPlayerId kLocal{1001};
constexpr PartyId kParty{42};
constexpr PartyId kOtherParty{43};

PartyState inspectedParty(PartyId id = kParty)
{
    return {id, PartyPlayerId{2002},
            {{PartyPlayerId{2001}, "Former captain", 1, 60, 0},
             {PartyPlayerId{2002}, "Current captain", 2, 60, 1},
             {PartyPlayerId{2003}, "Member", 3, 60, 2}},
            "Fresh team", 1, false};
}

PartySummary browseSummary(PartyId id = kParty)
{
    return {id, "Old team", PartyPlayerId{2001}, "Former captain", 4, 1, true};
}

PartyState localParty()
{
    return {kOtherParty, kLocal, {{kLocal, "Local captain", 1, 60, 0}}, "Created team", 1, false};
}

bool ensureStateGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;
    auto* view = ax::RenderViewImpl::createWithRect("PartyUiState", ax::Rect(0, 0, 1280, 720));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1280, 720, ResolutionPolicy::SHOW_ALL);
    return true;
}

class PartyStateFixture
{
private:
    // 场景初始化的断言可能中止夹具构造，由已构造的成员归还包引用。
    class TownPackage final
    {
    public:
        TownPackage()
        {
            if (!FGUIPackageManager::getInstance().load({"UI/Screen_Town"}))
                FAIL("Party UI state tests require UI/Screen_Town");
        }
        ~TownPackage() { FGUIPackageManager::getInstance().unload({"UI/Screen_Town"}); }
    };

    std::unique_ptr<gameui::test::WidgetTestContext> m_context =
        std::make_unique<gameui::test::WidgetTestContext>();
    std::optional<TownPackage> m_townPackage;

public:
    PartyStateFixture()
    {
        REQUIRE(ensureStateGraphics());
        m_context->create();
        m_townPackage.emplace();
        m_scene = ax::Scene::create();
        AppContext::get().init(m_scene.get());
        // Construction publishes this ScreenManager's root even when _inst still
        // refers to an earlier scene. Never retain or resize that borrowed value.
        m_root = GRoot::_forceRefInst;
        REQUIRE(m_root);
        m_scene->onEnter();
        REQUIRE(GRoot::getInstance() == m_root.get());
        REQUIRE(m_root->displayObject()->isRunning());
        m_originalSize = m_root->getSize();
        m_root->setSize(1280, 720);
        GRoot::_forceRefInst = m_root.get();
        m_layer = GComponent::create();
        m_layer->setSize(m_root->getWidth(), m_root->getHeight());
        m_root->addChild(m_layer);
        manager().init(AppContext::get().screenManager(), m_layer);
        AppContext::get().gameSession()->account.playerID = kLocal.value;
        session().begin(kLocal, 99);
    }

    ~PartyStateFixture()
    {
        manager().closeAll();
        m_layer->removeFromParent();
        m_root->setSize(m_originalSize.width, m_originalSize.height);
        m_scene->onExit();
        CHECK_FALSE(m_root->displayObject()->isRunning());
        CHECK(GRoot::getInstance() == nullptr);
        auto* renderer = ax::Director::getInstance()->getRenderer();
        renderer->render();
        m_context->clearAutoreleasedObjects();
        renderer->render();
        m_townPackage.reset();
        m_root.reset();
        m_context.reset();
        m_scene.reset();
        CHECK(GRoot::_forceRefInst == nullptr);
        CHECK(GRoot::getInstance() == nullptr);
    }

    UIManager& manager() { return *AppContext::get().uiManager(); }
    PartySession& session() { return AppContext::get().gameSession()->party; }
    void update() { manager().update(0.0f); }

    void receive(PartyState state)
    {
        PartyStateError error;
        REQUIRE(session().receiveState(session().identity(), std::move(state), error));
    }

    std::shared_ptr<TeamPanel> openTeam()
    {
        auto panel = manager().open<TeamPanel>().lock();
        REQUIRE(panel);
        REQUIRE(panel->getState() == UIState::Visible);
        REQUIRE(panel->getContent()->getPackageItem());
        CHECK(panel->getContent()->getPackageItem()->name == "TeamMainPanel");
        return panel;
    }

private:
    ax::RefPtr<ax::Scene> m_scene;
    ax::RefPtr<GRoot> m_root;
    ax::Size m_originalSize;
    GComponent* m_layer = nullptr;
};

template <class T>
T& child(GComponent& parent, const char* name)
{
    INFO("Published child: ", name);
    auto* object = parent.getChild(name);
    REQUIRE(object);
    auto* typed = dynamic_cast<T*>(object);
    REQUIRE(typed);
    return *typed;
}

GComponent& detail(TeamPanel& panel)
{
    return child<GComponent>(child<GComponent>(*panel.getContent(), "browseView"), "teamDetail");
}

GComponent& createView(TeamPanel& panel) { return child<GComponent>(*panel.getContent(), "createView"); }

std::string page(GComponent& component, const char* name)
{
    auto* controller = component.getController(name);
    REQUIRE(controller);
    return controller->getSelectedPage();
}

void tab(TeamPanel& panel, const char* name)
{
    child<GButton>(*panel.getContent(), name).dispatchEvent(UIEventType::Click);
}

void checkJoin(TeamPanel& panel, const char* expected)
{
    auto& view = detail(panel);
    CHECK(page(view, "join") == expected);
    auto& button = child<GButton>(view, "requestToJoinButton");
    REQUIRE(button.displayObject());
    CHECK((button.displayObject()->getParent() != nullptr) == (std::string(expected) == "available"));
}

void inspect(TeamPanel& panel, PartyState state = inspectedParty())
{
    Access::browse(panel, {browseSummary(state.partyId)});
    auto reply = Access::inspect(panel, 0);
    reply(true, std::move(state));
}

std::uint64_t beginModelJoin(PartyStateFixture& fixture, PartyId id = kParty)
{
    auto& session = fixture.session();
    session.rememberLeader(session.identity(), id, PartyPlayerId{2002});
    const auto action = session.beginJoin(session.identity(), id);
    REQUIRE(action != 0);
    return action;
}

GController& inviteController(InvitePlayerDialog& dialog)
{
    auto& list = child<GList>(*dialog.getContent(), "onlinePlayerList");
    REQUIRE(list.numChildren() == 1);
    auto* row = dynamic_cast<GComponent*>(list.getChildAt(0));
    REQUIRE(row);
    auto* controller = row->getController("invite");
    REQUIRE(controller);
    return *controller;
}
}  // namespace

TEST_SUITE("PartyUiState")
{
    TEST_CASE("open My Team follows captain transfers and rejects a stale promotion")
    {
        PartyStateFixture fixture;
        constexpr PartyPlayerId peer{2002};
        PartyState initial{kParty, kLocal, {{kLocal, "Alice", 1, 60, 0}, {peer, "Bob", 2, 60, 1}},
                           "Team", 1, false};
        fixture.receive(initial);
        auto panel = fixture.openTeam();
        tab(*panel, "myTeamTab");

        const auto checkTeam = [&](bool localCaptain) {
            INFO("Party revision: ", fixture.session().state().revision);
            REQUIRE(panel->getState() == UIState::Visible);
            REQUIRE(page(*panel->getContent(), "mode") == "manage");
            auto& manage = child<GComponent>(*panel->getContent(), "manageView");
            CHECK(page(manage, "membership") == (localCaptain ? "captain" : "member"));
            CHECK(child<GButton>(manage, "invitePlayersButton").isTouchable() == localCaptain);
            CHECK(child<GComponent>(manage, "joinRequestPanel").isVisible() == localCaptain);

            auto& list = child<GList>(manage, "memberList");
            REQUIRE(list.numChildren() == 2);
            int localRows = 0;
            for (int index = 0; index < list.numChildren(); ++index)
            {
                auto* row = list.getChildAt(index)->as<GComponent>();
                REQUIRE(row);
                const auto name = child<GTextField>(*row, "memberNameText").getText();
                INFO("Member: ", name);
                const bool local = name == "Alice";
                if (local)
                    ++localRows;
                else
                    REQUIRE(name == "Bob");
                CHECK(child<GTextField>(*row, "leaderMark").isVisible() == (local == localCaptain));
                auto& transfer = child<GButton>(*row, "transferCaptainButton");
                CHECK(transfer.isVisible() == (localCaptain && !local));
                if (localCaptain && !local)
                    CHECK(transfer.isTouchable());
            }
            CHECK(localRows == 1);
        };
        checkTeam(true);

        auto transferred = initial;
        transferred.leaderPlayerId = peer;
        transferred.revision = 2;
        fixture.receive(transferred);
        fixture.update();
        checkTeam(false);

        auto& session = fixture.session();
        PartyStateError error;
        CHECK_FALSE(session.receiveState(session.identity(), initial, error));
        CHECK(error == PartyStateError::StaleRevision);
        fixture.update();
        CHECK(session.state() == transferred);
        checkTeam(false);

        auto promoted = initial;
        promoted.revision = 3;
        fixture.receive(promoted);
        fixture.update();
        checkTeam(true);
    }

    TEST_CASE("fresh inspect replaces stale full and in-dungeon summary including the current captain")
    {
        PartyStateFixture fixture;
        auto panel = fixture.openTeam();
        Access::browse(*panel, {browseSummary()});
        auto reply = Access::inspect(*panel, 0);
        checkJoin(*panel, "unavailable");
        CHECK(child<GTextField>(detail(*panel), "memberCountText").getText() == "4/4");
        CHECK(child<GTextField>(detail(*panel), "leaderNameText").getText() == "队长信息待确认");

        reply(true, inspectedParty());
        checkJoin(*panel, "available");
        CHECK(child<GTextField>(detail(*panel), "teamNameText").getText() == "Fresh team");
        CHECK(child<GTextField>(detail(*panel), "memberCountText").getText() == "3/4");
        CHECK(child<GTextField>(detail(*panel), "leaderNameText").getText() == "队长：Current captain");
        auto& members = child<GList>(detail(*panel), "memberList");
        REQUIRE(members.numChildren() == 3);
        for (int index = 0; index != members.numChildren(); ++index)
        {
            auto* row = members.getChildAt(index)->as<GComponent>();
            REQUIRE(row);
            CHECK(child<GTextField>(*row, "leaderMark").isVisible() == (index == 1));
        }
    }

    TEST_CASE("inspect generation rejects repeated same-party and switched-away replies")
    {
        PartyStateFixture fixture;
        auto panel = fixture.openTeam();
        Access::browse(*panel, {browseSummary(), browseSummary(kOtherParty)});
        auto first = Access::inspect(*panel, 0);
        auto other = Access::inspect(*panel, 1);
        auto current = Access::inspect(*panel, 0);
        auto fresh = inspectedParty();
        fresh.name = "Latest selection";
        current(true, fresh);
        first(true, inspectedParty());
        other(true, inspectedParty(kOtherParty));
        CHECK(child<GTextField>(detail(*panel), "teamNameText").getText() == "Latest selection");
        checkJoin(*panel, "available");
    }

    TEST_CASE("missing failed and wrong-party inspect stay unavailable through model refresh")
    {
        PartyStateFixture fixture;
        auto panel = fixture.openTeam();
        auto summary = browseSummary();
        summary.memberCount = 1;
        summary.inDungeon = false;
        Access::browse(*panel, {summary});
        auto reply = Access::inspect(*panel, 0);
        SUBCASE("failure") { reply(false, std::nullopt); }
        SUBCASE("missing snapshot") { reply(true, std::nullopt); }
        SUBCASE("wrong party") { reply(true, inspectedParty(kOtherParty)); }
        checkJoin(*panel, "unavailable");
        PartyState empty;
        empty.revision = 1;
        fixture.receive(empty);
        fixture.update();
        checkJoin(*panel, "unavailable");
        CHECK(child<GList>(detail(*panel), "memberList").numChildren() == 0);
        CHECK(child<GTextField>(detail(*panel), "teamNameText").getText() == "Old team");
    }

    TEST_CASE("new selection blocks join until its own inspect completes")
    {
        PartyStateFixture fixture;
        auto panel = fixture.openTeam();
        inspect(*panel);
        checkJoin(*panel, "available");
        auto reply = Access::inspect(*panel, 0);
        checkJoin(*panel, "unavailable");
        child<GButton>(detail(*panel), "requestToJoinButton").dispatchEvent(UIEventType::Click);
        CHECK_FALSE(fixture.session().pendingJoin());
        checkJoin(*panel, "unavailable");
        auto state = inspectedParty();
        state.inDungeon = true;
        reply(true, state);
        checkJoin(*panel, "unavailable");
    }

    TEST_CASE("membership push before join acknowledgment keeps joining unavailable")
    {
        PartyStateFixture fixture;
        auto panel = fixture.openTeam();
        inspect(*panel);
        const auto action = beginModelJoin(fixture);
        auto reply = Access::join(*panel);
        fixture.update();
        checkJoin(*panel, "submitting");

        auto joined = inspectedParty();
        joined.members.push_back({kLocal, "Local member", 1, 60, 3});
        joined.revision = 2;
        fixture.receive(joined);
        fixture.update();
        checkJoin(*panel, "unavailable");
        CHECK_FALSE(fixture.session().acknowledgeAction(fixture.session().identity(), action, 90, 1000));
        reply(PartyOpResult{});
        CHECK_FALSE(fixture.session().pendingJoin());
        checkJoin(*panel, "unavailable");
    }

    TEST_CASE("join acknowledgment releases submitting and only a live model request remains pending")
    {
        PartyStateFixture fixture;
        auto panel = fixture.openTeam();
        inspect(*panel);
        const auto action = beginModelJoin(fixture);
        auto reply = Access::join(*panel);
        fixture.update();
        checkJoin(*panel, "submitting");
        SUBCASE("live acknowledgment then expiry")
        {
            CHECK_FALSE(fixture.session().acknowledgeAction(fixture.session().identity(), action, 91, 100));
            reply(PartyOpResult{});
            checkJoin(*panel, "pending");
            fixture.session().advanceTime(100);
            fixture.update();
            checkJoin(*panel, "available");
        }
        SUBCASE("already expired acknowledgment")
        {
            CHECK_FALSE(fixture.session().acknowledgeAction(fixture.session().identity(), action, 91, 0));
            reply(PartyOpResult{});
            checkJoin(*panel, "available");
        }
        SUBCASE("expiry before delayed UI callback")
        {
            CHECK_FALSE(fixture.session().acknowledgeAction(fixture.session().identity(), action, 91, 100));
            fixture.session().advanceTime(100);
            reply(PartyOpResult{});
            checkJoin(*panel, "available");
        }
    }

    TEST_CASE("old join acknowledgment cannot release a newer selection's in-flight request")
    {
        PartyStateFixture fixture;
        auto panel = fixture.openTeam();
        Access::browse(*panel, {browseSummary(), browseSummary(kOtherParty)});
        Access::inspect(*panel, 0)(true, inspectedParty());
        const auto oldAction = beginModelJoin(fixture);
        auto oldReply = Access::join(*panel);
        Access::inspect(*panel, 1)(true, inspectedParty(kOtherParty));
        const auto action = beginModelJoin(fixture, kOtherParty);
        auto reply = Access::join(*panel);
        CHECK_FALSE(fixture.session().acknowledgeAction(fixture.session().identity(), oldAction, 92, 100));
        oldReply(PartyOpResult{});
        checkJoin(*panel, "submitting");
        CHECK_FALSE(fixture.session().acknowledgeAction(fixture.session().identity(), action, 93, 100));
        reply(PartyOpResult{});
        checkJoin(*panel, "pending");
    }

    TEST_CASE("join click rechecks membership before the next widget update")
    {
        PartyStateFixture fixture;
        auto panel = fixture.openTeam();
        inspect(*panel);
        checkJoin(*panel, "available");
        fixture.receive(localParty());
        child<GButton>(detail(*panel), "requestToJoinButton").dispatchEvent(UIEventType::Click);
        checkJoin(*panel, "unavailable");
        CHECK_FALSE(fixture.session().pendingJoin());
    }

    TEST_CASE("create acknowledgment derives availability from membership and respects navigation")
    {
        PartyStateFixture fixture;
        auto panel = fixture.openTeam();
        tab(*panel, "createTab");
        child<GTextInput>(child<GComponent>(createView(*panel), "teamNameInput"), "title").setText("My team");
        auto reply = Access::create(*panel);
        CHECK(page(createView(*panel), "state") == "submitting");
        fixture.receive(localParty());
        fixture.update();
        CHECK(page(createView(*panel), "state") == "unavailable");
        SUBCASE("own success opens manage")
        {
            reply(PartyOpResult{});
            CHECK(page(*panel->getContent(), "mode") == "manage");
        }
        SUBCASE("failure cannot re-enable creation after membership push")
        {
            reply(PartyOpResult{1, "server error"});
            CHECK(page(*panel->getContent(), "mode") == "create");
        }
        SUBCASE("changed tab is preserved")
        {
            tab(*panel, "browseTab");
            reply(PartyOpResult{});
            CHECK(page(*panel->getContent(), "mode") == "browse");
        }
        SUBCASE("leaving and returning to create is a new navigation")
        {
            tab(*panel, "browseTab");
            tab(*panel, "createTab");
            reply(PartyOpResult{});
            CHECK(page(*panel->getContent(), "mode") == "create");
        }
        CHECK(page(createView(*panel), "state") == "unavailable");
    }

    TEST_CASE("identity change and widget teardown invalidate deferred callbacks")
    {
        PartyStateFixture fixture;
        auto panel = fixture.openTeam();
        Access::browse(*panel, {browseSummary()});
        auto inspected = Access::inspect(*panel, 0);
        tab(*panel, "createTab");
        auto created = Access::create(*panel);
        SUBCASE("new session")
        {
            fixture.session().begin(kLocal, 100);
            fixture.update();
            inspected(true, inspectedParty());
            created(PartyOpResult{});
            checkJoin(*panel, "unavailable");
            CHECK(page(createView(*panel), "state") == "idle");
            CHECK(page(*panel->getContent(), "mode") == "create");
        }
        SUBCASE("destroyed UI with retained widget")
        {
            fixture.manager().closeAll();
            REQUIRE(panel->getState() == UIState::None);
            inspected(true, inspectedParty());
            created(PartyOpResult{});
            CHECK(panel->getContent() == nullptr);
        }
    }

    TEST_CASE("outgoing invite rows project sending across rebuild and return to available after decline or expiry")
    {
        PartyStateFixture fixture;
        fixture.receive(localParty());
        auto dialog = fixture.manager().open<InvitePlayerDialog>().lock();
        REQUIRE(dialog);
        const std::vector<PartyEligiblePlayer> players{{PartyPlayerId{3001}, "Invitee", 2, 60}};
        Access::players(*dialog, players);
        CHECK(inviteController(*dialog).getSelectedPage() == "available");
        auto& session = fixture.session();
        const auto action = session.beginInvitation(session.identity(), players.front().playerId);
        REQUIRE(action != 0);
        fixture.update();
        CHECK(inviteController(*dialog).getSelectedPage() == "sending");
        Access::players(*dialog, players);
        CHECK(inviteController(*dialog).getSelectedPage() == "sending");
        CHECK_FALSE(session.acknowledgeAction(session.identity(), action, 94, 100));
        fixture.update();
        CHECK(inviteController(*dialog).getSelectedPage() == "invited");
        SUBCASE("declined")
        {
            const PartyActionResult declined{kOtherParty, 94, PartyActionKind::Invitation,
                                             players.front().playerId, "Invitee", false};
            CHECK(session.receiveActionResult(session.identity(), declined) == PartyActionDisposition::Rejected);
        }
        SUBCASE("expired") { session.advanceTime(100); }
        fixture.update();
        CHECK(inviteController(*dialog).getSelectedPage() == "available");
    }

    TEST_CASE("incoming prompt expiry blocks late responses before update and after teardown")
    {
        PartyStateFixture fixture;
        const PartyInvitation invitation{95, kParty, PartyPlayerId{2002}, "Inviter", 2, 100};
        REQUIRE(fixture.session().receiveInvitation(fixture.session().identity(), invitation));
        auto prompt = fixture.manager().open<PartyInvitePrompt>(invitation).lock();
        REQUIRE(prompt);
        ax::RefPtr<GButton> accept(prompt->getChild<GButton>("acceptInviteButton"));
        ax::RefPtr<GButton> reject(prompt->getChild<GButton>("rejectInviteButton"));
        REQUIRE_FALSE(AppContext::get().netClient()->isBusy());
        fixture.session().advanceTime(100);
        SUBCASE("expiry observed by widget update") {}
        SUBCASE("accept before widget update") { accept->dispatchEvent(UIEventType::Click); }
        SUBCASE("reject before widget update") { reject->dispatchEvent(UIEventType::Click); }
        fixture.update();
        CHECK(prompt->getState() == UIState::None);
        CHECK_FALSE(fixture.session().invitation());
        CHECK_FALSE(AppContext::get().netClient()->isBusy());
        accept->dispatchEvent(UIEventType::Click);
        reject->dispatchEvent(UIEventType::Click);
        CHECK(prompt->getContent() == nullptr);
        CHECK_FALSE(fixture.session().invitation());
        CHECK_FALSE(AppContext::get().netClient()->isBusy());
    }
}

#endif
