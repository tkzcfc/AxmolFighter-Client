#include "doctest/doctest.h"
#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "FairyGUI.h"
#    include "WidgetTestContext.h"
#    include "ui/core/FGUIPackageManager.h"

#    include <array>
#    include <initializer_list>
#    include <optional>
#    include <string>
#    include <vector>

namespace
{
using namespace fairygui;

bool ensurePartyUiGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;
    auto* view = ax::RenderViewImpl::createWithRect("PartyUiBinding", ax::Rect(0, 0, 1280, 720));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1280, 720, ResolutionPolicy::SHOW_ALL);
    return true;
}

// Borrowed PackageItems and autoreleased rows must die before their package hold.
class PartyUiPackages final
{
public:
    explicit PartyUiPackages(gameui::test::WidgetTestContext& context) : m_context(context)
    {
        if (!gameui::FGUIPackageManager::getInstance().load(m_paths))
            FAIL("Failed to load the required party UI packages");
    }

    ~PartyUiPackages()
    {
        auto* renderer = ax::Director::getInstance()->getRenderer();
        renderer->render();
        m_context.clearAutoreleasedObjects();
        renderer->render();
        gameui::FGUIPackageManager::getInstance().unload({m_paths.rbegin(), m_paths.rend()});
    }

private:
    gameui::test::WidgetTestContext& m_context;
    const std::vector<std::string> m_paths{
        "UI/Screen_Town", "UI/Res_SkillIcons", "UI/Res_BuffIcons", "UI/Screen_Battle"};
};

void checkResource(GObject& object, const char* package, const char* packageId, const char* resource, const char* id)
{
    INFO("Published resource: ", package, "/", resource);
    auto* item = object.getPackageItem();
    REQUIRE(item);
    REQUIRE(item->owner);
    CHECK(item->id == id);
    CHECK(item->name == resource);
    CHECK(item->owner->getId() == packageId);
    CHECK(item->owner->getName() == package);
    CHECK(UIPackage::getItemURL(package, resource) == std::string("ui://") + packageId + id);
}

class PartyUiFixture final
{
public:
    PartyUiFixture()
    {
        REQUIRE(ensurePartyUiGraphics());
        m_context.create();
        m_packages.emplace(m_context);
    }

    GComponent& create(const char* package, const char* packageId, const char* resource, const char* id)
    {
        INFO("Instantiate published component: ", package, "/", resource);
        auto* object = UIPackage::createObject(package, resource);
        REQUIRE(object);
        auto* component = dynamic_cast<GComponent*>(object);
        REQUIRE(component);
        m_objects.emplace_back(component);
        checkResource(*component, package, packageId, resource, id);
        return *component;
    }

    GComponent& town(const char* resource, const char* id) { return create("Screen_Town", "iejdjmxg", resource, id); }
    GComponent& battle(const char* resource, const char* id)
    {
        return create("Screen_Battle", "mipzrni9", resource, id);
    }

private:
    gameui::test::WidgetTestContext m_context;
    std::optional<PartyUiPackages> m_packages;
    std::vector<ax::RefPtr<GComponent>> m_objects;
};

template <class T>
T& child(GComponent& parent, const char* name)
{
    INFO("Binding child: ", parent.name, ".", name);
    auto* object = parent.getChild(name);
    REQUIRE(object);
    auto* typed = dynamic_cast<T*>(object);
    REQUIRE_MESSAGE(typed, "Published child must have the concrete FairyGUI type used by the client binding");
    return *typed;
}

GController& controller(GComponent& component, const char* name, std::initializer_list<const char*> pages)
{
    INFO("Published controller: ", component.name, ".", name);
    auto* result = component.getController(name);
    REQUIRE(result);
    CHECK(result->getPageCount() == static_cast<int>(pages.size()));
    const int original = result->getSelectedIndex();
    int index = 0;
    for (const auto* page : pages)
    {
        CHECK(result->getPageNameById(std::to_string(index)) == page);
        result->setSelectedPage(page);
        CHECK(result->getSelectedIndex() == index);
        CHECK(result->getSelectedPage() == page);
        ++index;
    }
    result->setSelectedIndex(original);
    return *result;
}

// GearDisplay changes native attachment, independently of the explicit visible flag.
bool attached(GObject& object)
{
    REQUIRE(object.displayObject());
    return object.displayObject()->getParent() != nullptr;
}

template <class T>
T& pooledTownRow(GList& list, const char* resource, const char* id)
{
    auto* object = list.addItemFromPool();
    REQUIRE(object);
    auto* typed = dynamic_cast<T*>(object);
    REQUIRE(typed);
    checkResource(*typed, "Screen_Town", "iejdjmxg", resource, id);
    return *typed;
}

void checkLoadStates(GComponent& view, GList& list, const char* emptyName)
{
    auto& load = controller(view, "load", {"ready", "loading", "empty", "error"});
    auto& empty = child<GTextField>(view, emptyName);
    for (const auto* page : {"ready", "loading", "empty", "error", "ready"})
    {
        load.setSelectedPage(page);
        const bool ready = std::string(page) == "ready";
        CHECK(attached(list) == ready);
        CHECK(attached(empty) == !ready);
    }
}

void checkMemberRow(GList& list)
{
    auto& row = pooledTownRow<GComponent>(list, "TeamMemberItem", "tm0004");
    child<GTextField>(row, "memberNameText").setText("Member 01");
    child<GTextField>(row, "memberStatusText").setText("Lv.12");
    CHECK(child<GTextField>(row, "memberNameText").getText() == "Member 01");
    CHECK_FALSE(child<GTextField>(row, "leaderMark").isVisible());
    auto& transfer = child<GButton>(row, "transferCaptainButton");
    CHECK_FALSE(transfer.isVisible());
    auto& kickOffline = child<GButton>(row, "kickOfflineButton");
    CHECK_FALSE(kickOffline.isVisible());
    CHECK(kickOffline.getText() == "踢出");
    REQUIRE(kickOffline.getPackageItem());
    CHECK(kickOffline.getPackageItem()->id == "edc1y");
    CHECK(kickOffline.getPackageItem()->name == "ButtonGeneral");
    REQUIRE(kickOffline.getPackageItem()->owner);
    CHECK(kickOffline.getPackageItem()->owner->getId() == "xsbz3guo");
    CHECK(kickOffline.getPackageItem()->owner->getName() == "Common_Base");
    list.ensureBoundsCorrect();
    transfer.setVisible(true);
    kickOffline.setVisible(true);
    CHECK(attached(transfer));
    CHECK(attached(kickOffline));
    const auto& name = child<GTextField>(row, "memberNameText");
    CHECK(name.getX() + name.getWidth() <= transfer.getX());
    CHECK(transfer.getX() + transfer.getWidth() <= kickOffline.getX());
    CHECK(kickOffline.getX() + kickOffline.getWidth() <= row.getWidth());
}

void checkDetail(GComponent& detail)
{
    checkResource(detail, "Screen_Town", "iejdjmxg", "TeamDetailPanel", "tm0002");
    child<GTextField>(detail, "teamNameText");
    child<GTextField>(detail, "memberCountText");
    child<GTextField>(detail, "leaderNameText");
    auto& members = child<GList>(detail, "memberList");
    CHECK(members.numChildren() == 0);
    checkMemberRow(members);
    auto& selection = controller(detail, "selection", {"empty", "selected"});
    auto& join = controller(detail, "join", {"available", "pending", "unavailable", "submitting"});
    auto& button = child<GButton>(detail, "requestToJoinButton");
    auto& status = child<GTextField>(detail, "requestStatusText");
    auto& empty = child<GTextField>(detail, "emptyText");
    selection.setSelectedPage("empty");
    CHECK(attached(empty));
    CHECK_FALSE(attached(members));
    CHECK_FALSE(attached(button));
    selection.setSelectedPage("selected");
    CHECK_FALSE(attached(empty));
    CHECK(attached(members));
    for (const auto* page : {"available", "submitting", "pending", "unavailable", "available"})
    {
        join.setSelectedPage(page);
        const bool available = std::string(page) == "available";
        CHECK(attached(button) == available);
        CHECK(attached(status) == !available);
    }
}

void checkRequests(GComponent& requests)
{
    checkResource(requests, "Screen_Town", "iejdjmxg", "JoinRequestPanel", "tm0009");
    child<GTextField>(requests, "requestCountText");
    child<GTextField>(requests, "requestStatusText");
    child<GButton>(requests, "refreshRequestsButton");
    auto& list = child<GList>(requests, "joinRequestList");
    CHECK(list.numChildren() == 0);
    checkLoadStates(requests, list, "emptyRequestsText");
    auto& row = pooledTownRow<GComponent>(list, "TeamRequestItem", "tm0010");
    child<GTextField>(row, "applicantNameText");
    child<GTextField>(row, "requestTimeText");
    child<GTextField>(row, "requestStateText");
    auto& approve = child<GButton>(row, "approveRequestButton");
    auto& reject = child<GButton>(row, "rejectRequestButton");
    auto& state = controller(row, "state", {"pending", "processing", "approved", "rejected", "expired"});
    for (const auto* page : {"pending", "processing", "approved", "rejected", "expired", "pending"})
    {
        state.setSelectedPage(page);
        const bool pending = std::string(page) == "pending";
        CHECK(attached(approve) == pending);
        CHECK(attached(reject) == pending);
        CHECK(attached(child<GTextField>(row, "requestStateText")) == !pending);
    }
}

ax::Rect authoredRect(GObject& object)
{
    CHECK(object.getScaleX() == doctest::Approx(1.0f));
    CHECK(object.getScaleY() == doctest::Approx(1.0f));
    return ax::Rect(object.getX(), object.getY(), object.getWidth(), object.getHeight());
}
}  // namespace

TEST_SUITE("PartyUiBinding")
{
    TEST_CASE("published town tree exposes the types and pages bound by TeamPanel")
    {
        PartyUiFixture fixture;
        auto& menu = fixture.town("MainMenu", "jtkp6");
        CHECK(child<GButton>(menu, "teamButton").isTouchable());

        auto& main = fixture.town("TeamMainPanel", "tm0001");
        child<GTextField>(main, "statusText");
        for (const auto* name : {"closeButton", "browseTab", "createTab", "myTeamTab"})
            child<GButton>(main, name);
        auto& mode = controller(main, "mode", {"browse", "create", "manage"});
        auto& browse = child<GComponent>(main, "browseView");
        auto& create = child<GComponent>(main, "createView");
        auto& manage = child<GComponent>(main, "manageView");
        checkResource(browse, "Screen_Town", "iejdjmxg", "TeamBrowseView", "tm0005");
        checkResource(create, "Screen_Town", "iejdjmxg", "TeamCreatePanel", "tm0006");
        checkResource(manage, "Screen_Town", "iejdjmxg", "TeamManagePanel", "tm0007");
        for (const auto* page : {"browse", "create", "manage", "browse"})
        {
            mode.setSelectedPage(page);
            CHECK(attached(browse) == (std::string(page) == "browse"));
            CHECK(attached(create) == (std::string(page) == "create"));
            CHECK(attached(manage) == (std::string(page) == "manage"));
        }

        auto& teams = child<GList>(browse, "teamList");
        CHECK(teams.numChildren() == 0);
        child<GButton>(browse, "refreshButton");
        checkLoadStates(browse, teams, "emptyListText");
        auto& team = pooledTownRow<GButton>(teams, "TeamRowItem", "tm0003");
        child<GTextField>(team, "teamNameText");
        child<GTextField>(team, "memberCountText");
        child<GTextField>(team, "leaderNameText");
        team.setSelected(true);
        CHECK(team.isSelected());
        checkDetail(child<GComponent>(browse, "teamDetail"));

        auto& nameInput = child<GComponent>(create, "teamNameInput");
        checkResource(nameInput, "Common_Base", "xsbz3guo", "InputBoxGeneral", "su8j1i");
        auto& input = child<GTextInput>(nameInput, "title");
        CHECK(input.getText().empty());
        input.setText("Team 01");
        CHECK(input.getText() == "Team 01");
        child<GTextField>(create, "createStatusText");
        auto& submit = child<GButton>(create, "createTeamButton");
        auto& state = controller(create, "state", {"idle", "submitting", "error", "unavailable"});
        for (const auto* page : {"idle", "submitting", "error", "unavailable", "idle"})
        {
            state.setSelectedPage(page);
            CHECK(attached(submit) == (std::string(page) == "idle" || std::string(page) == "error"));
        }

        child<GTextField>(manage, "teamNameText");
        child<GTextField>(manage, "memberCountText");
        auto& members = child<GList>(manage, "memberList");
        CHECK(members.numChildren() == 0);
        checkMemberRow(members);
        auto& leave = child<GButton>(manage, "leaveTeamButton");
        auto& invite = child<GButton>(manage, "invitePlayersButton");
        auto& requests = child<GComponent>(manage, "joinRequestPanel");
        checkRequests(requests);
        auto& membership = controller(manage, "membership", {"none", "member", "captain"});
        for (const auto* page : {"none", "member", "captain", "member", "none"})
        {
            membership.setSelectedPage(page);
            const bool joined = std::string(page) != "none";
            const bool captain = std::string(page) == "captain";
            CHECK(attached(members) == joined);
            CHECK(attached(leave) == joined);
            CHECK(attached(invite) == captain);
            CHECK(attached(requests) == captain);
        }
    }

    TEST_CASE("standalone detail and approval resources retain their client binding contracts")
    {
        PartyUiFixture fixture;
        checkDetail(fixture.town("TeamDetailPanel", "tm0002"));
        checkRequests(fixture.town("JoinRequestPanel", "tm0009"));
    }

    TEST_CASE("published invite dialog pools eligible-player rows with reversible pending states")
    {
        PartyUiFixture fixture;
        auto& dialog = fixture.town("InvitePlayerPanel", "tm0008");
        child<GButton>(dialog, "closeButton");
        child<GButton>(dialog, "refreshPlayersButton");
        child<GTextField>(dialog, "inviteStatusText");
        auto& players = child<GList>(dialog, "onlinePlayerList");
        CHECK(players.numChildren() == 0);
        checkLoadStates(dialog, players, "emptyPlayersText");
        auto& row = pooledTownRow<GComponent>(players, "TeamOnlinePlayerItem", "tm0011");
        child<GTextField>(row, "playerNameText");
        child<GTextField>(row, "playerStatusText");
        auto& status = child<GTextField>(row, "inviteStateText");
        auto& invite = child<GButton>(row, "invitePlayerButton");
        auto& state = controller(row, "invite", {"available", "sending", "invited", "unavailable"});
        for (const auto* page : {"available", "sending", "invited", "unavailable", "available"})
        {
            state.setSelectedPage(page);
            const bool available = std::string(page) == "available";
            CHECK(attached(invite) == available);
            CHECK(attached(status) == !available);
        }
        players.removeChildrenToPool();
        CHECK(players.numChildren() == 0);
        auto& reused = pooledTownRow<GComponent>(players, "TeamOnlinePlayerItem", "tm0011");
        auto& reusedState = controller(reused, "invite", {"available", "sending", "invited", "unavailable"});
        reusedState.setSelectedPage("invited");
        CHECK_FALSE(attached(child<GButton>(reused, "invitePlayerButton")));
        reusedState.setSelectedPage("available");
        CHECK(attached(child<GButton>(reused, "invitePlayerButton")));
    }

    TEST_CASE("published invitation prompt has accept reject and expired affordances")
    {
        PartyUiFixture fixture;
        auto& prompt = fixture.town("TeamInvitePrompt", "tm0012");
        child<GButton>(prompt, "closeButton");
        child<GTextField>(prompt, "leaderNameText");
        child<GTextField>(prompt, "teamNameText");
        child<GTextField>(prompt, "invitationStatusText");
        auto& accept = child<GButton>(prompt, "acceptInviteButton");
        auto& reject = child<GButton>(prompt, "rejectInviteButton");
        auto& state = controller(prompt, "state", {"pending", "processing", "expired", "error"});
        for (const auto* page : {"pending", "processing", "expired", "error", "pending"})
        {
            state.setSelectedPage(page);
            const bool actionable = std::string(page) == "pending" || std::string(page) == "error";
            CHECK(attached(accept) == actionable);
            CHECK(attached(reject) == actionable);
        }
    }

    TEST_CASE("published battle HUD fits three typed teammate rows above the joystick at both sizes")
    {
        PartyUiFixture fixture;
        auto& standalone = fixture.battle("PartyHud", "ph0001");
        child<GList>(standalone, "memberList");
        auto& hud = fixture.battle("BattleHudPanel", "k3hpa");
        CHECK(hud.getWidth() == 1280);
        CHECK(hud.getHeight() == 720);
        auto& party = child<GComponent>(hud, "partyHud");
        checkResource(party, "Screen_Battle", "mipzrni9", "PartyHud", "ph0001");
        CHECK_FALSE(party.isVisible());
        CHECK_FALSE(party.isTouchable());
        auto& joystick = child<GComponent>(hud, "joystick");
        auto& list = child<GList>(party, "memberList");
        CHECK_FALSE(list.isTouchable());
        CHECK(list.numChildren() == 0);
        std::array<GComponent*, 3> rows{};
        for (auto& row : rows)
        {
            auto* object = list.addItemFromPool();
            REQUIRE(object);
            row = dynamic_cast<GComponent*>(object);
            REQUIRE(row);
            checkResource(*row, "Screen_Battle", "mipzrni9", "PartyHudItem", "ph0002");
            child<GLoader>(*row, "portrait");
            child<GTextField>(*row, "memberNameText");
            CHECK_FALSE(child<GTextField>(*row, "leaderMark").isVisible());
            auto& hp = child<GProgressBar>(*row, "hpBar");
            checkResource(hp, "Screen_Battle", "mipzrni9", "PartyHpBar", "ph0003");
            child<GGraph>(hp, "bg");
            auto& fill = child<GGraph>(hp, "bar");
            hp.setMax(200);
            hp.setValue(50);
            CHECK(hp.getMax() == 200);
            CHECK(hp.getValue() == 50);
            CHECK(fill.getWidth() == doctest::Approx(hp.getWidth() * 0.25f));
            auto& state = controller(*row, "state", {"alive", "down", "disconnected"});
            auto& status = child<GTextField>(*row, "statusText");
            for (const auto* page : {"alive", "down", "disconnected", "alive"})
            {
                state.setSelectedPage(page);
                const bool alive = std::string(page) == "alive";
                CHECK(attached(hp) == alive);
                CHECK(attached(status) == !alive);
            }
        }
        CHECK(list.numChildren() == 3);
        list.ensureBoundsCorrect();
        REQUIRE_GT(list.getWidth(), 0.0f);
        REQUIRE_GT(list.getHeight(), 0.0f);
        float previousBottom = 0;
        for (const auto* row : rows)
        {
            REQUIRE_GT(row->getWidth(), 0.0f);
            REQUIRE_GT(row->getHeight(), 0.0f);
            CHECK(row->getParent() == &list);
            CHECK(row->getX() >= 0);
            CHECK(row->getY() >= previousBottom);
            CHECK(row->getX() + row->getWidth() <= list.getWidth());
            CHECK(row->getY() + row->getHeight() <= list.getHeight());
            previousBottom = row->getY() + row->getHeight();
        }
        CHECK(list.getY() + previousBottom <= party.getHeight());

        // Compare actual sibling geometry after FairyGUI applies the published relations.
        for (const auto size : {ax::Size(1280, 720), ax::Size(1136, 640), ax::Size(1280, 720)})
        {
            INFO("HUD viewport: ", size.width, "x", size.height);
            hud.setSize(size.width, size.height);
            hud.ensureBoundsCorrect();
            const auto partyBounds = authoredRect(party);
            const auto joystickBounds = authoredRect(joystick);
            REQUIRE_GT(partyBounds.size.width, 0.0f);
            REQUIRE_GT(partyBounds.size.height, 0.0f);
            REQUIRE_GT(joystickBounds.size.width, 0.0f);
            REQUIRE_GT(joystickBounds.size.height, 0.0f);
            CHECK_FALSE(partyBounds.intersectsRect(joystickBounds));
            CHECK(joystickBounds.getMinY() - partyBounds.getMaxY() >= 12);
            CHECK(partyBounds.getMinX() >= 0);
            CHECK(partyBounds.getMaxX() <= hud.getWidth());
            CHECK(partyBounds.getMinY() >= 0);
            CHECK(partyBounds.getMaxY() <= hud.getHeight());
        }
        CHECK_FALSE(party.isVisible());
        CHECK_FALSE(party.isTouchable());
    }
}

#endif
