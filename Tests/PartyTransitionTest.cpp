#include "doctest/doctest.h"

#include "ui/party/PartyDungeonLedger.h"
#include "ui/party/PartyState.h"
#include "ui/party/PartyWire.h"

#include <net/client_game.pb.h>

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL
#    include "ArtifactCacheGuard.h"
#    include "GhostRenderScene.h"
#    include "NetRecoveryTransportTest.h"
#    include "SessionRecoveryTestAccess.h"
#    include "WidgetTestContext.h"
#    include "net/gateway_client.pb.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "net/client_town.pb.h"
#    include "ui/screens/DungeonSelectScreen.h"
#    include "ui/screens/GameScreen.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/conf/tables/MapTables.h"
#    include "ui/core/Screen.h"
#    include "ui/input/InputFocus.h"
#    include "ui/battle/LocalRoleUtils.h"
#    include "ui/party/PartyClient.h"
#    include "ui/screens/TownScreen.h"
#    include "ui/town/TownSync.h"
#    include "ui/widgets/common/MessageDialog.h"
#    include "fairygui/tween/TweenManager.h"
#    include <algorithm>
#    include <chrono>
#    include <optional>
#    include <thread>
#endif

namespace
{

PB::Game::PartyDungeonStartPush validStart()
{
    PB::Game::PartyDungeonStartPush push;
    push.set_battle_id(71);
    push.set_room_id(2010101);
    push.set_copy_id(101);
    push.set_party_dungeon_id(9001);
    for (int slot = 0; slot != 2; ++slot)
    {
        auto* member = push.add_roster();
        member->set_player_id(1001 + slot);
        member->set_name("member");
        member->set_class_id(slot + 1);
        member->set_online(true);
        member->set_slot(slot);
        push.add_class_ids(slot + 1);
    }
    return push;
}

PB::Game::PartyDungeonReturnPush validReturn()
{
    PB::Game::PartyDungeonReturnPush push;
    push.set_battle_id(71);
    push.set_copy_id(101);
    push.set_party_dungeon_id(9001);
    push.set_enter_id(300);
    push.mutable_scene()->set_type(PB::Types::Map);
    push.mutable_scene()->set_map_id(41);
    push.add_players()->set_player_id(1001);
    auto* remote = push.add_players();
    remote->set_player_id(1002);
    remote->mutable_appearance()->set_class_id(2);
    remote->mutable_appearance()->set_level(1);
    return push;
}

gameui::PartyState activeParty()
{
    return gameui::PartyState{gameui::PartyId{42}, gameui::PartyPlayerId{1001},
        {{gameui::PartyPlayerId{1001}, "leader", 1, 60, 0},
         {gameui::PartyPlayerId{1002}, "member", 2, 60, 1}}, "team", 7, false};
}

}  // namespace

TEST_CASE("Party transition: validated start is bound to the current roster before launch admission")
{
    auto push = validStart();
    PB::Game::PartyDungeonStartPush decoded;
    REQUIRE(decoded.ParseFromString(push.SerializeAsString()));
    auto launch = gameui::dungeonLaunchFromPush(decoded);
    REQUIRE(launch);
    CHECK(gameui::dungeonLaunchMatchesSession(*launch, gameui::PartyPlayerId{1001}, activeParty()));
    CHECK(gameui::dungeonLaunchMatchesSession(*launch, gameui::PartyPlayerId{1002}, activeParty()));
    CHECK_FALSE(gameui::dungeonLaunchMatchesSession(*launch, gameui::PartyPlayerId{1003}, activeParty()));

    auto mismatched = activeParty();
    mismatched.members[1].classId = 4;
    CHECK_FALSE(gameui::dungeonLaunchMatchesSession(*launch, gameui::PartyPlayerId{1001}, mismatched));

    gameui::PartyDungeonLedger ledger;
    CHECK(ledger.tryStart(launch->battleId, launch->partyDungeonId, launch->copyId));
    CHECK_FALSE(ledger.tryStart(launch->battleId, launch->partyDungeonId, launch->copyId));
    CHECK(ledger.started(launch->battleId));
}

TEST_CASE("Party transition: malformed return does not consume the valid run")
{
    gameui::PartyDungeonLedger ledger;
    REQUIRE(ledger.tryStart(71, 9001, 101));
    auto malformed = validReturn();
    malformed.set_copy_id(102);
    CHECK(gameui::validDungeonReturn(malformed, gameui::PartyPlayerId{1001}));
    CHECK_FALSE(ledger.acceptReturn(malformed.battle_id(), malformed.party_dungeon_id(), malformed.copy_id()));
    CHECK(ledger.started(71));

    auto valid = validReturn();
    PB::Game::PartyDungeonReturnPush decoded;
    REQUIRE(decoded.ParseFromString(valid.SerializeAsString()));
    REQUIRE(gameui::validDungeonReturn(decoded, gameui::PartyPlayerId{1001}));
    CHECK(ledger.acceptReturn(decoded.battle_id(), decoded.party_dungeon_id(), decoded.copy_id()));
    CHECK_FALSE(ledger.acceptReturn(decoded.battle_id(), decoded.party_dungeon_id(), decoded.copy_id()));
}

TEST_CASE("Party transition: admitted run return is consumed once without a battle-end prerequisite")
{
    gameui::PartyDungeonLedger ledger;
    REQUIRE(ledger.tryStart(71, 9001, 101));
    // 1424 is the completion authority regardless of client-side battle-end timing.
    const auto returnAfterBattleEnd = validReturn();
    REQUIRE(gameui::validDungeonReturn(returnAfterBattleEnd, gameui::PartyPlayerId{1002}));
    CHECK(ledger.acceptReturn(71, 9001, 101));
    CHECK_FALSE(ledger.acceptReturn(returnAfterBattleEnd.battle_id(), returnAfterBattleEnd.party_dungeon_id(),
                                    returnAfterBattleEnd.copy_id()));
    CHECK_FALSE(ledger.tryStart(71, 9001, 101));
}

#ifdef RUNTIME_IN_AXMOL
namespace
{
// 通过受保护的分发入口把真实字节交给 AppContext 持有的唯一客户端。
class TransitionDispatch final : public gameui::PartyClient
{
public:
    template<class Push>
    static void receive(const Push& push)
    {
        std::string bytes;
        REQUIRE(push.SerializeToString(&bytes));
        auto dispatch = &TransitionDispatch::dispatchPush;
        (AppContext::get().partyClient()->*dispatch)(static_cast<std::uint16_t>(Push::Id), bytes);
    }

    // 挂接后网络层分别通知全局客户端和已注册监听的城镇。只在投递当下解析栈顶。
    template<class Push>
    static void receiveDuringLoading(const Push& push)
    {
        receive(push);
        auto* town = dynamic_cast<gameui::TownScreen*>(AppContext::get().screenManager()->getCurrentScreen());
        REQUIRE(town);
        REQUIRE(town->isLoading());
        auto dispatch = &TransitionDispatch::dispatchPush;
        (town->networkForTest().*dispatch)(static_cast<std::uint16_t>(Push::Id), push.SerializeAsString());
    }

};

PB::Game::PartyDungeonStartPush configuredStart()
{
    auto start = validStart();
    const auto& config = mugen::conf::Config::instance();
    start.set_room_id(config.get<mugen::conf::StageConfig>(config.get<mugen::conf::CopyConfig>(101).stageId).roomId);
    return start;
}

class TransitionLoadingScreen final : public gameui::Screen
{
public:
    void onUpdate(float) override { ++updates; }
    int updates = 0;

protected:
    void onPrepareLoad() override { (void)getResourceLoader(); }
};

class TownPackageConflict final
{
public:
    TownPackageConflict() : m_path("UI/Screen_Town/Screen_Town")
    {
        REQUIRE_FALSE(fairygui::UIPackage::getByName("Screen_Town"));
        REQUIRE(fairygui::UIPackage::addPackage(m_path));
    }
    ~TownPackageConflict() { fairygui::UIPackage::removePackage(m_path); }

private:
    std::string m_path;
};

class TransitionFixture final
{
public:
    TransitionFixture()
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("PartyTransition", ax::Rect(0, 0, 1280, 720));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1280, 720, ResolutionPolicy::SHOW_ALL);
        }
        m_running.emplace();
        m_context.create();
        m_scene = ax::Scene::create();
        AppContext::get().init(m_scene.get());
        // 独立场景在管理器析构前退出，验证 GRoot 清除全局引用。
        m_scene->onEnter();
        REQUIRE(fairygui::GRoot::getInstance() == fairygui::GRoot::_forceRefInst);
        auto& config = mugen::conf::Config::instance();
        if (!config.loaded())
            REQUIRE(config.load("/mugen/config/config.bin"));
        REQUIRE(config.find<mugen::conf::TownConfig>(41));
        auto* assets = mugen::AvatarAssetCache::getInstance();
        REQUIRE((assets->isLoaded() || assets->load("/mugen/config/avatar.bin")));
        auto* model = AppContext::get().gameSession();
        model->selectedCharacterID = 99;
        model->selectedCharacter.characterID = 99;
        model->selectedCharacter.classID = 1;
        model->selectedCharacter.level = 1;
        model->account.playerID = 1001;
        model->party.begin(gameui::PartyPlayerId{1001}, 99);
        gameui::PartyStateError error;
        REQUIRE(model->party.receiveState(model->party.identity(), activeParty(), error));
        auto* manager = AppContext::get().screenManager();
        const auto ticket = manager->switchScreen<TransitionLoadingScreen>();
        REQUIRE(ticket.pending());
        tick();
        REQUIRE(ticket.committed());
        m_loading = dynamic_cast<TransitionLoadingScreen*>(manager->getCurrentScreen());
        REQUIRE(m_loading);
        REQUIRE(manager->isLoading());
    }

    ~TransitionFixture()
    {
        m_scene->onExit();
        CHECK(fairygui::GRoot::getInstance() == nullptr);
    }

    gameui::PartyClient& client() { return *AppContext::get().partyClient(); }
    gameui::ScreenManager& screens() { return *AppContext::get().screenManager(); }
    gameui::Screen* loading() const { return m_loading; }
    int loadingUpdates() const { return static_cast<TransitionLoadingScreen*>(m_loading)->updates; }
    void tick() { AppContext::get().update(1.0f / 60); }
    void frames(int count)
    {
        for (int i = 0; i < count; ++i)
        {
            tick();
            fairygui::TweenManager::update(1.0f / 60);
        }
    }
    void finishLoading()
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (screens().isLoading() && std::chrono::steady_clock::now() < deadline)
        {
            ax::Director::getInstance()->getScheduler()->update(1.0f / 60);
            tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE_FALSE(screens().isLoading());
    }
    void requireTown(std::uint64_t enterId)
    {
        auto* town = dynamic_cast<gameui::TownScreen*>(screens().getCurrentScreen());
        REQUIRE(town);
        REQUIRE(town->acceptsNewerServerEnter(enterId) == false);
        REQUIRE(town->acceptsNewerServerEnter(enterId + 1) == true);
    }
    const gameui::TownSync& townSync()
    {
        auto* town = dynamic_cast<gameui::TownScreen*>(screens().getCurrentScreen());
        REQUIRE(town);
        REQUIRE(town->townSyncForTest());
        return *town->townSyncForTest();
    }
    void requireBattle(std::uint32_t battleId)
    {
        auto* game = dynamic_cast<gameui::GameScreen*>(screens().getCurrentScreen());
        REQUIRE(game);
        REQUIRE(game->isPartyBattle(battleId));
    }
    gameui::MessageDialog* returnFailureDialog()
    {
        return dynamic_cast<gameui::MessageDialog*>(screens().getUIManager()->getTopRenderedWidget());
    }

private:
    std::optional<ghost_render_test::SceneScope> m_running;
    ax::RefPtr<ax::Scene> m_scene;
    gameui::test::WidgetTestContext m_context;
    gameui::Screen* m_loading = nullptr;
};
}

#if _AX_TESTS
namespace
{
class PartyConnection final
{
public:
    explicit PartyConnection(bool captain) : m_captain(captain)
    {
        const auto player = captain ? 1001 : 1002;
        m_login.set_player_id(player);
        m_login.set_nickname("PartyTest");
        m_login.mutable_account_info()->set_player_id(player);
        m_login.mutable_account_info()->set_account("party-test");
        m_login.mutable_account_info()->set_nickname("PartyTest");
        m_login.mutable_server_config()->set_max_character_count(4);
        m_selection.mutable_inventory();
        auto* character = m_selection.mutable_character();
        character->set_character_id(kCharacter);
        character->set_name("PartyTest");
        character->set_class_id(captain ? 1 : 2);
        character->set_profession_id(captain ? 11 : 21);
        character->set_level(60);
    }

    void selectParty()
    {
        auto& app = AppContext::get();
        app.connectToServer("localhost", 17000);
        authenticate();
        auto success = [](std::string error) { REQUIRE(error.empty()); };
        REQUIRE(app.login("party-test", "fixture-pass", success));
        reply(m_login);
        REQUIRE(app.selectCharacter(kCharacter, success));
        reply(m_selection);
        auto& party = app.gameSession()->party;
        gameui::PartyStateError error;
        REQUIRE(party.receiveState(party.identity(), activeParty(), error));
        REQUIRE(gameui::partyOnlineCaptain(party.state(), party.identity().playerId) == m_captain);
    }

    void enterTown(TransitionFixture& fixture)
    {
        auto& app = AppContext::get();
        app.enterSelectedCharacter();
        const auto ticket = SessionRecoveryTestAccess::ticket(app);
        REQUIRE(ticket.pending());
        fixture.tick();
        REQUIRE(ticket.committed());
        fixture.finishLoading();
        PB::Game::EnterSceneResp entered;
        entered.set_enter_id(fixture.townSync().currentEnterId());
        REQUIRE(entered.enter_id() > 0);
        reply(entered);
        REQUIRE(fixture.townSync().isReady());
    }

    void deliverStart(int32_t serial, const PB::Game::PartyEnterDungeonResp& response)
    {
        Wire::receive(*AppContext::get().netClient(), m_connection, serial, response.SerializeAsString(),
                      net::CMD_BUSINESS, static_cast<uint16_t>(PB::Game::PartyEnterDungeonResp::Id));
    }

    int32_t startDungeon(std::int32_t copyId, std::int32_t roomId, gameui::PartyClient::OpCallback callback)
    {
        AppContext::get().partyClient()->startDungeon(copyId, roomId, std::move(callback));
        const auto serial = Wire::lastSerial(*AppContext::get().netClient());
        REQUIRE(Wire::pending(*AppContext::get().netClient(), serial));
        Wire::sent(*AppContext::get().netClient(), serial);
        return serial;
    }

    void deliverStartResponse(int32_t serial, const PB::Game::PartyEnterDungeonResp& response)
    {
        deliverStart(serial, response);
    }

    void recover(TransitionFixture& fixture)
    {
        auto& app = AppContext::get();
        auto& party = fixture.client().session();
        const auto old = party.identity();
        const auto ticket = fixture.client().ticketForTest();
        const bool wasPending = ticket.pending();
        Wire::event(*app.netClient(), m_connection, net::YasioClient::Event::Disconnect);
        REQUIRE_FALSE(app.gatewayAuthenticated());
        CHECK(party.identity().characterId == 0);
        CHECK_FALSE(gameui::partyActive(party.state()));
        CHECK_FALSE(party.dungeonParticipation());
        CHECK_FALSE(party.launchPending());
        CHECK(party.pendingReturnCount() == 0);
        CHECK(fixture.client().ticketForTest().status() == gameui::NavigationStatus::Empty);
        if (wasPending)
            CHECK(ticket.status() == gameui::NavigationStatus::Cancelled);

        authenticate();
        reply(m_login);
        reply(m_selection);
        REQUIRE_FALSE(party.matches(old));
        REQUIRE(party.identity().playerId == old.playerId);
        REQUIRE(party.identity().characterId == old.characterId);
        const auto town = SessionRecoveryTestAccess::ticket(app);
        REQUIRE(town.pending());
        fixture.tick();
        REQUIRE(town.committed());
        fixture.requireTown(0);
        fixture.finishLoading();
        PB::Game::EnterSceneResp entered;
        entered.set_enter_id(fixture.townSync().currentEnterId());
        REQUIRE(entered.enter_id() > 0);
        REQUIRE_FALSE(fixture.townSync().isReady());
        reply(entered);
        REQUIRE(fixture.townSync().isReady());
        CHECK_FALSE(party.dungeonParticipation());
        CHECK_FALSE(party.launchPending());
        CHECK(party.pendingReturnCount() == 0);
        CHECK(fixture.client().returnCandidateAttemptsForTest() == 0);
    }

private:
    using Wire = net::NetRecoveryTransportTest;
    static constexpr int64_t kCharacter = 91000004001LL;

    void authenticate()
    {
        auto& app = AppContext::get();
        auto& client = *app.netClient();
        Wire::begin(client, ++m_connection, [](bool success, auto) {
            REQUIRE(success);
            SessionRecoveryTestAccess::connected(AppContext::get());
        });
        Wire::event(client, m_connection, net::YasioClient::Event::ConnectSuccess);
        PB::GatewayClient::ServerStatusPush status;
        auto* service = status.add_services();
        service->set_service_id(0);
        service->set_instance_id(1);
        service->set_online(true);
        reply(status, net::CMD_GATEWAY_MESSAGE);
        REQUIRE(app.gatewayAuthenticated());
    }

    template<class Message>
    void reply(const Message& message, uint8_t command = net::CMD_BUSINESS)
    {
        auto& client = *AppContext::get().netClient();
        const auto serial = Wire::lastSerial(client);
        REQUIRE(Wire::pending(client, serial));
        Wire::sent(client, serial);
        Wire::receive(client, m_connection, serial, message.SerializeAsString(), command,
                      static_cast<uint16_t>(Message::Id));
    }

    bool m_captain;
    int m_connection = 0;
    PB::Game::LoginResp m_login;
    PB::Game::SelectCharacterResp m_selection;
    gameui::test::ArtifactCacheGuard m_cache{kCharacter};
};

void checkDisconnectedRun(TransitionFixture& fixture)
{
    auto& party = fixture.client().session();
    auto* town = fixture.screens().getCurrentScreen();
    const auto enterId = fixture.townSync().currentEnterId();
    auto returned = validReturn();
    returned.set_enter_id(std::max<std::uint64_t>(enterId, returned.enter_id()) + 1);
    REQUIRE(gameui::validDungeonReturn(returned, party.identity().playerId));
    fixture.requireTown(enterId);
    TransitionDispatch::receive(returned);
    CHECK(party.pendingReturnCount() == 0);
    fixture.tick();
    REQUIRE(fixture.screens().getCurrentScreen() == town);
    CHECK_FALSE(fixture.screens().isLeaving(*town));
    CHECK(fixture.client().returnCandidateAttemptsForTest() == 0);
    fixture.requireTown(enterId);

    // 同一入场号和副本，只有独立新场次可以在开战前恢复。
    returned.set_battle_id(72);
    returned.set_party_dungeon_id(9002);
    TransitionDispatch::receive(returned);
    REQUIRE(party.pendingReturnCount() == 1);
    fixture.tick();
    fixture.requireTown(returned.enter_id());
    fixture.client().update();
    CHECK(party.pendingReturnCount() == 0);
    CHECK(fixture.client().returnCandidateAttemptsForTest() == 1);
}
}  // namespace

TEST_SUITE("PartyDisconnect")
{
    TEST_CASE("captain and member recover from an attached party battle through ordinary town entry")
    {
        bool captain = false;
        SUBCASE("captain") { captain = true; }
        SUBCASE("member") { captain = false; }
        TransitionFixture fixture;
        fixture.finishLoading();
        PartyConnection connection(captain);
        connection.selectParty();
        TransitionDispatch::receive(configuredStart());
        fixture.tick();
        fixture.requireBattle(71);
        fixture.client().update();
        REQUIRE(fixture.client().session().dungeonParticipation());
        REQUIRE_FALSE(fixture.client().session().launchPending());
        connection.recover(fixture);
        checkDisconnectedRun(fixture);
    }

    TEST_CASE("restored roster rejects the disconnected start but admits a new run with the same classes")
    {
        TransitionFixture fixture;
        fixture.finishLoading();
        PartyConnection connection(false);
        connection.selectParty();
        auto& party = fixture.client().session();
        const auto start = configuredStart();
        TransitionDispatch::receive(start);
        fixture.tick();
        fixture.requireBattle(start.battle_id());
        fixture.client().update();
        REQUIRE(party.dungeonParticipation());
        REQUIRE(party.dungeonParticipation()->runId == start.party_dungeon_id());
        connection.recover(fixture);

        gameui::PartyStateError error;
        REQUIRE(party.receiveState(party.identity(), activeParty(), error));
        const auto launch = gameui::dungeonLaunchFromPush(start);
        REQUIRE(launch);
        REQUIRE(gameui::dungeonLaunchMatchesSession(*launch, party.identity().playerId, party.state()));
        auto* town = fixture.screens().getCurrentScreen();
        const auto enterId = fixture.townSync().currentEnterId();
        TransitionDispatch::receive(start);
        CHECK_FALSE(party.dungeonParticipation());
        CHECK_FALSE(party.launchPending());
        fixture.client().update();
        CHECK(fixture.client().ticketForTest().status() == gameui::NavigationStatus::Empty);
        CHECK_FALSE(fixture.screens().isLeaving(*town));
        fixture.tick();
        REQUIRE(fixture.screens().getCurrentScreen() == town);
        fixture.requireTown(enterId);
        CHECK_FALSE(party.dungeonParticipation());
        CHECK_FALSE(party.launchPending());

        auto next = start;
        next.set_battle_id(72);
        next.set_party_dungeon_id(9002);
        TransitionDispatch::receive(next);
        REQUIRE(party.dungeonParticipation());
        CHECK(party.dungeonParticipation()->battleId == next.battle_id());
        CHECK(party.dungeonParticipation()->runId == next.party_dungeon_id());
        REQUIRE(party.launchPending());
        fixture.client().update();
        const auto ticket = fixture.client().ticketForTest();
        REQUIRE(ticket.pending());
        fixture.tick();
        REQUIRE(ticket.committed());
        fixture.requireBattle(next.battle_id());
    }

    TEST_CASE("disconnect cancels queued party tickets and rejects a newer enter id for the old run")
    {
        TransitionFixture fixture;
        fixture.finishLoading();
        PartyConnection connection(true);
        connection.selectParty();
        TransitionDispatch::receive(configuredStart());
        auto& party = fixture.client().session();
        SUBCASE("queued battle") { REQUIRE(party.launchPending()); }
        SUBCASE("accepted return awaiting delivery")
        {
            TransitionDispatch::receive(validReturn());
            REQUIRE_FALSE(party.dungeonParticipation());
            REQUIRE(party.pendingReturnCount() == 1);
        }
        fixture.client().update();
        REQUIRE(fixture.client().ticketForTest().pending());
        REQUIRE(fixture.screens().isLeaving(*fixture.loading()));
        connection.recover(fixture);
        checkDisconnectedRun(fixture);
    }

    TEST_CASE("captain disconnects after dungeon acceptance but before the start push")
    {
        TransitionFixture fixture;
        fixture.finishLoading();
        PartyConnection connection(true);
        connection.selectParty();
        const auto start = configuredStart();
        PB::Game::PartyEnterDungeonResp accepted;
        int completions = 0;
        const auto requestSerial = connection.startDungeon(start.copy_id(), start.room_id(), [&](const auto& result) {
            CHECK(result.accepted());
            ++completions;
        });
        REQUIRE(fixture.client().dungeonStartState() == gameui::PartyDungeonStartState::Requesting);
        accepted.set_battle_id(start.battle_id());
        accepted.set_party_dungeon_id(start.party_dungeon_id());
        accepted.set_copy_id(start.copy_id());
        accepted.set_room_id(start.room_id());
        connection.deliverStartResponse(requestSerial, accepted);
        REQUIRE(completions == 1);
        REQUIRE(fixture.client().dungeonStartState() == gameui::PartyDungeonStartState::AwaitingEntry);
        REQUIRE_FALSE(fixture.client().session().dungeonParticipation());
        connection.recover(fixture);
        checkDisconnectedRun(fixture);
    }
}
namespace
{
using StartState = gameui::PartyDungeonStartState;
using StartWire = net::NetRecoveryTransportTest;

class DungeonStartFixture
{
public:
    explicit DungeonStartFixture(bool captain = true) : m_connection(captain)
    {
        m_scene.finishLoading();
        m_connection.selectParty();
        if (!captain)
            changeCaptain(gameui::PartyPlayerId{1002});
        m_connection.enterTown(m_scene);
        m_scene.frames(2);
        m_initialTownEnterId = m_scene.townSync().currentEnterId();
        openDungeon();
    }

    gameui::PartyClient& client() { return m_scene.client(); }
    net::NetClient& transport() { return *AppContext::get().netClient(); }
    int32_t serial() { return StartWire::lastSerial(transport()); }
    std::uint64_t wideEnterId() const { return (std::uint64_t{1} << 32) + m_initialTownEnterId + 1; }

    void openDungeon(gameui::DungeonSelectParams params = {})
    {
        auto& screens = m_scene.screens();
        m_town = dynamic_cast<gameui::TownScreen*>(screens.getCurrentScreen());
        REQUIRE(m_town);
        const auto push = screens.pushFrom<gameui::DungeonSelectScreen>(*m_town, std::move(params));
        m_scene.tick();
        REQUIRE(push.committed());
        m_scene.tick();
        REQUIRE_FALSE(screens.getUIManager()->hasRenderedWidget());
        REQUIRE_FALSE(page().isLoadingCovered());
    }

    gameui::DungeonSelectScreen& page()
    {
        auto* screen = dynamic_cast<gameui::DungeonSelectScreen*>(m_scene.screens().getCurrentScreen());
        REQUIRE(screen);
        return *screen;
    }

    fairygui::GComponent* container() { return page().getChild<fairygui::GLoader>("container")->getComponent(); }
    fairygui::GComponent* detail() { return container()->getChild("detail")->as<fairygui::GComponent>(); }
    fairygui::GButton* startButton() { return detail()->getChild("btnStart")->as<fairygui::GButton>(); }
    fairygui::GTextField* hint() { return detail()->getChild("partyStatusText")->as<fairygui::GTextField>(); }

    void back(bool escape)
    {
        auto& screen = page();
        auto* button = screen.getChild<fairygui::GButton>("btnBack");
        REQUIRE(button->isVisible());
        REQUIRE(button->isTouchable());
        if (escape)
        {
            ax::EventKeyboard key(ax::EventKeyboard::KeyCode::KEY_ESCAPE, true, false);
            ax::Director::getInstance()->getEventDispatcher()->dispatchEvent(&key);
            REQUIRE(key.isStopped());
        }
        else
            button->dispatchEvent(fairygui::UIEventType::Click);
        REQUIRE(m_scene.screens().isLeaving(screen));
        m_scene.tick();
        REQUIRE(m_scene.screens().getCurrentScreen() == m_town);
        REQUIRE_FALSE(m_scene.returnFailureDialog());
    }

    void submit()
    {
        REQUIRE(client().canStartDungeon());
        REQUIRE(startButton()->isTouchable());
        REQUIRE_FALSE(detail()->getChild("btnPractice")->isTouchable());
        // 回执和推送对应页面实际选中的副本，不能假定目录第一项的编号。
        auto* copies = container()->getChild("copyList")->as<fairygui::GList>();
        int32_t copyId = 0;
        for (int i = 0; i < copies->numChildren(); ++i)
        {
            auto* row = copies->getChildAt(i)->as<fairygui::GComponent>();
            if (row->getChild("selection")->isVisible())
                copyId = static_cast<int32_t>(reinterpret_cast<intptr_t>(row->getData()));
        }
        REQUIRE(copyId > 0);
        const auto& config = mugen::conf::Config::instance();
        m_start.set_copy_id(copyId);
        m_start.set_room_id(config.get<mugen::conf::StageConfig>(config.get<mugen::conf::CopyConfig>(copyId).stageId).roomId);
        const auto before = serial();
        startButton()->dispatchEvent(fairygui::UIEventType::Click);
        m_request = serial();
        REQUIRE(m_request == before + 1);
        REQUIRE(StartWire::pending(transport(), m_request));
        StartWire::sent(transport(), m_request);
        CHECK(client().dungeonStartState() == StartState::Requesting);
        // 同帧再次触发监听，覆盖按钮样式刷新之前的提交窗口。
        startButton()->dispatchEvent(fairygui::UIEventType::Click);
        CHECK(serial() == m_request);
        m_scene.tick();
        checkWait(StartState::Requesting, "正在请求");
    }

    void selectDifferentCopy()
    {
        auto* chapters = container()->getChild("chapterList")->as<fairygui::GList>();
        auto* copies = container()->getChild("copyList")->as<fairygui::GList>();
        const auto original = selectedCopyId();
        const auto& config = mugen::conf::Config::instance();
        const auto originalRoom = config.get<mugen::conf::StageConfig>(
            config.get<mugen::conf::CopyConfig>(original).stageId).roomId;
        for (int chapterIndex = 0; chapterIndex < chapters->numChildren(); ++chapterIndex)
        {
            chapters->getChildAt(chapterIndex)->dispatchEvent(fairygui::UIEventType::Click);
            for (int copyIndex = 0; copyIndex < copies->numChildren(); ++copyIndex)
            {
                auto* row = copies->getChildAt(copyIndex)->as<fairygui::GComponent>();
                const auto copyId = static_cast<int32_t>(reinterpret_cast<intptr_t>(row->getData()));
                const auto roomId = config.get<mugen::conf::StageConfig>(config.get<mugen::conf::CopyConfig>(copyId).stageId).roomId;
                if (copyId != original && roomId != originalRoom)
                {
                    row->dispatchEvent(fairygui::UIEventType::Click);
                    REQUIRE(selectedCopyId() == copyId);
                    m_start.set_copy_id(copyId);
                    m_start.set_room_id(roomId);
                    return;
                }
            }
        }
        FAIL("dungeon catalog must contain a copy in a different configured room");
    }

    int32_t selectedCopyId()
    {
        auto* copies = container()->getChild("copyList")->as<fairygui::GList>();
        for (int i = 0; i < copies->numChildren(); ++i)
        {
            auto* row = copies->getChildAt(i)->as<fairygui::GComponent>();
            if (row->getChild("selection")->isVisible())
                return static_cast<int32_t>(reinterpret_cast<intptr_t>(row->getData()));
        }
        return 0;
    }

    void changeCaptain(gameui::PartyPlayerId leader)
    {
        auto& party = client().session();
        auto state = party.state();
        state.leaderPlayerId = leader;
        ++state.revision;
        gameui::PartyStateError error;
        REQUIRE(party.receiveState(party.identity(), std::move(state), error));
        m_scene.tick();
    }

    void makeNewStartDistinct()
    {
        m_start.set_battle_id(72);
        m_start.set_party_dungeon_id(9002);
    }

    void rotateCaptainAndPrepareNewCaptainStart(bool timeoutOld)
    {
        submit();
        m_oldStart = m_start;
        m_oldRequest = m_request;
        if (timeoutOld)
        {
            m_oldCallback = StartWire::snapshot(transport(), m_oldRequest);
            StartWire::tick(transport(), 11);
            REQUIRE(client().dungeonStartState() == StartState::Unknown);
        }
        changeCaptain(gameui::PartyPlayerId{1002});
        CHECK(client().dungeonStartState() == StartState::Idle);
        CHECK_FALSE(client().canStartDungeon());
        CHECK(client().session().state().leaderPlayerId == gameui::PartyPlayerId{1002});
        selectDifferentCopy();
        makeNewStartDistinct();
        REQUIRE(m_start.copy_id() != m_oldStart.copy_id());
        REQUIRE(m_start.room_id() != m_oldStart.room_id());
        REQUIRE(m_start.battle_id() != m_oldStart.battle_id());
        REQUIRE(m_start.party_dungeon_id() != m_oldStart.party_dungeon_id());
        CHECK(serial() == m_oldRequest);
    }

    PB::Game::PartyEnterDungeonResp responseFor(const PB::Game::PartyDungeonStartPush& start)
    {
        PB::Game::PartyEnterDungeonResp response;
        response.set_code(0);
        response.set_copy_id(start.copy_id());
        response.set_room_id(start.room_id());
        response.set_battle_id(start.battle_id());
        response.set_party_dungeon_id(start.party_dungeon_id());
        return response;
    }

    void deliverOldResponse()
    {
        const auto response = responseFor(m_oldStart);
        if (m_oldCallback)
            (*m_oldCallback)(true, static_cast<uint16_t>(PB::Game::PartyEnterDungeonResp::Id), response.SerializeAsString());
        else
            m_connection.deliverStartResponse(m_oldRequest, response);
    }

    void checkNoSecondEntry(gameui::Screen* expectedScreen)
    {
        REQUIRE(expectedScreen);
        CHECK(m_scene.screens().getCurrentScreen() == expectedScreen);
        CHECK_FALSE(m_scene.screens().isLeaving(*expectedScreen));
        CHECK_FALSE(client().session().launchPending());
        CHECK(client().dungeonStartState() == StartState::Idle);
        REQUIRE(client().session().dungeonParticipation());
        CHECK(client().session().dungeonParticipation()->battleId == m_start.battle_id());
        CHECK(client().session().dungeonParticipation()->runId == m_start.party_dungeon_id());
        CHECK(client().session().dungeonParticipation()->copyId == m_start.copy_id());
        CHECK_FALSE(client().ticketForTest().pending());
    }

    void checkWait(StartState state, const char* title)
    {
        REQUIRE(client().dungeonStartState() == state);
        CHECK_FALSE(client().canStartDungeon());
        CHECK(startButton()->getTitle() == title);
        REQUIRE(hint());
        CHECK(hint()->isVisible());
        if (state != StartState::Unknown)
            CHECK(hint()->getText() == "返回城镇后，请求仍然有效。");
        CHECK(startButton()->isGrayed());
        CHECK_FALSE(startButton()->isTouchable());
        CHECK_FALSE(detail()->getChild("btnPractice")->isTouchable());
        startButton()->dispatchEvent(fairygui::UIEventType::Click);
        bool rejected = false;
        client().startDungeon(m_start.copy_id(), m_start.room_id(), [&](const auto& result) {
            rejected = !result.accepted();
        });
        REQUIRE(rejected);
        CHECK(serial() == m_request);
        CHECK_FALSE(m_scene.screens().isLeaving(page()));
    }

    PB::Game::PartyEnterDungeonResp accepted()
    {
        return responseFor(m_start);
    }

    void respond(int32_t code = 0)
    {
        auto response = code ? PB::Game::PartyEnterDungeonResp{} : accepted();
        response.set_code(code);
        m_connection.deliverStart(m_request, response);
        REQUIRE_FALSE(StartWire::pending(transport(), m_request));
    }

    void pushPartyState(const gameui::PartyState& state)
    {
        PB::Game::PartyStatePush push;
        push.set_party_id(state.partyId.value);
        push.set_leader_player_id(state.leaderPlayerId.value);
        push.set_name(state.name);
        push.set_revision(state.revision);
        push.set_in_dungeon(state.inDungeon);
        for (const auto& member : state.members)
        {
            auto* wire = push.add_members();
            wire->set_player_id(member.playerId.value);
            wire->set_name(member.displayName);
            wire->set_class_id(member.classId);
            wire->set_level(member.level);
            wire->set_slot(member.slot);
            wire->set_profession_id(member.professionId);
            wire->set_online(member.online);
        }
        TransitionDispatch::receive(push);
        REQUIRE(client().session().state() == state);
    }

    PB::Game::PartyDungeonReturnPush matchingReturn()
    {
        auto returned = validReturn();
        returned.set_battle_id(m_start.battle_id());
        returned.set_party_dungeon_id(m_start.party_dungeon_id());
        returned.set_copy_id(m_start.copy_id());
        returned.set_enter_id(wideEnterId());
        return returned;
    }

    PB::Game::PartyDungeonReturnPush returnFor(std::uint32_t battleId, std::uint64_t runId,
                                               std::int32_t copyId, std::uint64_t enterId)
    {
        auto returned = validReturn();
        returned.set_battle_id(battleId);
        returned.set_party_dungeon_id(runId);
        returned.set_copy_id(copyId);
        returned.set_enter_id(enterId);
        return returned;
    }

    void exitDungeonBeforeReply()
    {
        auto state = client().session().state();
        state.inDungeon = true;
        ++state.revision;
        pushPartyState(state);
        state.inDungeon = false;
        ++state.revision;
        pushPartyState(state);
        REQUIRE(client().dungeonStartState() == StartState::Idle);
        REQUIRE(StartWire::pending(transport(), m_request));
    }

    void requireSingleStartCommit()
    {
        TransitionDispatch::receive(m_start);
        REQUIRE(client().session().launchPending());
        client().update();
        const auto entry = client().ticketForTest();
        REQUIRE(entry.pending());
        m_scene.tick();
        REQUIRE(entry.committed());
        m_scene.requireBattle(m_start.battle_id());
        client().update();
        checkNoSecondEntry(m_scene.screens().getCurrentScreen());
    }

    void requireOneTownReturn(std::uint64_t enterId)
    {
        auto& party = client().session();
        REQUIRE_FALSE(party.launchPending());
        REQUIRE_FALSE(party.dungeonParticipation());
        REQUIRE_FALSE(client().ticketForTest().pending());
        client().update();
        REQUIRE(party.pendingBeforeStartReturns().empty());
        REQUIRE(party.pendingReturnCount() == 1);
        REQUIRE(party.findDungeonReturn(enterId));
        REQUIRE_FALSE(party.launchPending());
        REQUIRE_FALSE(party.dungeonParticipation());
        const auto ticket = client().ticketForTest();
        REQUIRE(ticket.pending());
        m_scene.tick();
        REQUIRE(ticket.committed());
        m_scene.requireTown(enterId);
        m_scene.finishLoading();
        client().update();
        CHECK(m_scene.townSync().currentEnterId() == enterId);
        CHECK(client().dungeonStartState() == StartState::Idle);
        CHECK(party.pendingReturnCount() == 0);
        CHECK(client().returnCandidateAttemptsForTest() == 1);
        CHECK_FALSE(client().ticketForTest().pending());
        CHECK_FALSE(party.dungeonParticipation());
        CHECK_FALSE(party.launchPending());
    }

    void enterOnce()
    {
        const auto& start = m_start;
        TransitionDispatch::receive(start);
        REQUIRE(client().session().launchPending());
        client().update();
        const auto entry = client().ticketForTest();
        REQUIRE(entry.pending());
        TransitionDispatch::receive(start);
        m_scene.tick();
        REQUIRE(entry.committed());
        m_scene.requireBattle(start.battle_id());
        client().update();
        CHECK_FALSE(client().session().launchPending());
        REQUIRE(client().session().dungeonParticipation());
        CHECK(client().dungeonStartState() == StartState::Idle);
        auto* battle = m_scene.screens().getCurrentScreen();
        TransitionDispatch::receive(start);
        client().update();
        CHECK_FALSE(client().session().launchPending());
        CHECK_FALSE(client().ticketForTest().pending());
        CHECK_FALSE(m_scene.screens().isLeaving(*battle));
        CHECK(serial() == m_request);
    }

protected:
    TransitionFixture m_scene;
    PartyConnection m_connection{true};
    PB::Game::PartyDungeonStartPush m_start = configuredStart();
    PB::Game::PartyDungeonStartPush m_oldStart;
    gameui::TownScreen* m_town = nullptr;
    int32_t m_request = 0;
    int32_t m_oldRequest = 0;
    std::optional<net::RequestCallback> m_oldCallback;
    std::uint64_t m_initialTownEnterId = 0;
};

}  // namespace

TEST_SUITE("DungeonPartyStart")
{
    TEST_CASE_FIXTURE(DungeonStartFixture, "Back and Escape preserve both waits across reopen and admit one town launch")
    {
        submit();
        bool escape = false;
        SUBCASE("Back during request and Escape after acceptance") { escape = false; }
        SUBCASE("Escape during request and Back after acceptance") { escape = true; }
        back(escape);
        REQUIRE(StartWire::pending(transport(), m_request));
        openDungeon();
        checkWait(StartState::Requesting, "正在请求");
        respond();
        m_scene.tick();
        checkWait(StartState::AwaitingEntry, "等待入场");
        back(!escape);
        openDungeon();
        checkWait(StartState::AwaitingEntry, "等待入场");
        auto unrelated = m_start;
        unrelated.set_party_dungeon_id(9002);
        TransitionDispatch::receive(unrelated);
        CHECK_FALSE(client().session().dungeonParticipation());
        CHECK_FALSE(client().session().launchPending());
        checkWait(StartState::AwaitingEntry, "等待入场");
        back(escape);
        enterOnce();
        auto returned = validReturn();
        returned.set_copy_id(m_start.copy_id());
        TransitionDispatch::receive(returned);
        TransitionDispatch::receive(returned);
        REQUIRE(client().session().pendingReturnCount() == 1);
        m_scene.tick();
        m_scene.requireTown(returned.enter_id());
        client().update();
        returned.set_enter_id(returned.enter_id() + 1);
        TransitionDispatch::receive(returned);
        m_scene.tick();
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK(client().returnCandidateAttemptsForTest() == 1);
        m_scene.requireTown(returned.enter_id() - 1);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "start before response wins over late success or rejection after Back")
    {
        submit();
        back(false);
        enterOnce();
        REQUIRE(StartWire::pending(transport(), m_request));
        auto* battle = m_scene.screens().getCurrentScreen();
        const auto opened = m_scene.screens().getUIManager()->openSequence();
        SUBCASE("late success") { respond(); }
        SUBCASE("late rejection") { respond(409); }
        m_connection.deliverStart(m_request, accepted());
        TransitionDispatch::receive(m_start);
        m_scene.tick();
        REQUIRE(m_scene.screens().getCurrentScreen() == battle);
        CHECK_FALSE(m_scene.screens().isLeaving(*battle));
        CHECK_FALSE(client().session().launchPending());
        CHECK(client().dungeonStartState() == StartState::Idle);
        CHECK(m_scene.screens().getUIManager()->openSequence() == opened);
        CHECK(serial() == m_request);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "pre-start town return closes the request before a late response and start")
    {
        submit();
        back(false);
        auto returned = validReturn();
        returned.set_copy_id(m_start.copy_id());
        returned.set_enter_id(m_scene.townSync().currentEnterId() + 1);
        TransitionDispatch::receive(returned);
        REQUIRE(client().session().pendingReturnCount() == 1);
        REQUIRE(client().dungeonStartState() == StartState::Idle);
        REQUIRE(StartWire::pending(transport(), m_request));
        respond();
        TransitionDispatch::receive(m_start);
        m_scene.tick();
        m_scene.requireTown(returned.enter_id());
        client().update();
        CHECK(client().dungeonStartState() == StartState::Idle);
        CHECK_FALSE(client().session().dungeonParticipation());
        CHECK_FALSE(client().session().launchPending());
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK(client().returnCandidateAttemptsForTest() == 1);
        CHECK(serial() == m_request);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "captain transfer retires old request before new captain's different-copy push wins")
    {
        rotateCaptainAndPrepareNewCaptainStart(false);
        const auto oldStart = m_oldStart;
        TransitionDispatch::receive(m_start);
        REQUIRE(client().session().launchPending());
        client().update();
        const auto newEntry = client().ticketForTest();
        REQUIRE(newEntry.pending());
        m_scene.tick();
        REQUIRE(newEntry.committed());
        m_scene.requireBattle(m_start.battle_id());
        auto* battle = m_scene.screens().getCurrentScreen();
        REQUIRE(client().session().dungeonParticipation());
        CHECK(client().session().dungeonParticipation()->copyId == m_start.copy_id());
        deliverOldResponse();
        TransitionDispatch::receive(oldStart);
        TransitionDispatch::receive(oldStart);
        TransitionDispatch::receive(m_start);
        client().update();
        checkNoSecondEntry(battle);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "timed out old request cannot override new captain's different-room push")
    {
        rotateCaptainAndPrepareNewCaptainStart(true);
        TransitionDispatch::receive(m_start);
        REQUIRE(client().session().launchPending());
        client().update();
        const auto newEntry = client().ticketForTest();
        REQUIRE(newEntry.pending());
        m_scene.tick();
        REQUIRE(newEntry.committed());
        m_scene.requireBattle(m_start.battle_id());
        auto* battle = m_scene.screens().getCurrentScreen();
        deliverOldResponse();
        TransitionDispatch::receive(m_oldStart);
        TransitionDispatch::receive(m_start);
        client().update();
        checkNoSecondEntry(battle);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "captain transfer pre-start return wins on town after page Back")
    {
        rotateCaptainAndPrepareNewCaptainStart(false);
        auto returned = validReturn();
        returned.set_battle_id(m_start.battle_id());
        returned.set_party_dungeon_id(m_start.party_dungeon_id());
        returned.set_copy_id(m_start.copy_id());
        returned.set_enter_id(wideEnterId());
        back(false);
        TransitionDispatch::receive(returned);
        REQUIRE(client().session().pendingReturnCount() == 1);
        REQUIRE(client().dungeonStartState() == StartState::Idle);
        deliverOldResponse();
        TransitionDispatch::receive(m_oldStart);
        TransitionDispatch::receive(m_start);
        m_scene.tick();
        if (m_scene.screens().isLoading())
            m_scene.finishLoading();
        m_scene.requireTown(returned.enter_id());
        CHECK(m_scene.townSync().currentEnterId() == returned.enter_id());
        client().update();
        CHECK(client().dungeonStartState() == StartState::Idle);
        CHECK_FALSE(client().session().dungeonParticipation());
        CHECK_FALSE(client().session().launchPending());
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK(client().returnCandidateAttemptsForTest() == 1);
        CHECK_FALSE(client().ticketForTest().pending());
        CHECK(serial() == m_request);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "open-page pre-start return waits for town Back then closes the new request")
    {
        rotateCaptainAndPrepareNewCaptainStart(true);
        const auto prepared = m_start;
        changeCaptain(client().session().identity().playerId);
        submit();
        REQUIRE(m_request != m_oldRequest);
        REQUIRE(m_start.copy_id() == prepared.copy_id());
        REQUIRE(m_start.room_id() == prepared.room_id());
        deliverOldResponse();
        REQUIRE(StartWire::pending(transport(), m_request));
        REQUIRE(client().dungeonStartState() == StartState::Requesting);
        auto returned = validReturn();
        returned.set_battle_id(m_start.battle_id());
        returned.set_party_dungeon_id(m_start.party_dungeon_id());
        returned.set_copy_id(m_start.copy_id());
        returned.set_enter_id(wideEnterId());
        TransitionDispatch::receive(returned);
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK(client().dungeonStartState() == StartState::Requesting);
        CHECK_FALSE(m_scene.screens().isLeaving(page()));
        back(true);
        // Back 所在帧先更新队伍再弹出选关页，下一次队伍更新才能用城镇水位核验候选。
        client().update();
        REQUIRE(client().ticketForTest().pending());
        REQUIRE(client().session().pendingReturnCount() == 1);
        REQUIRE(client().dungeonStartState() == StartState::Idle);
        respond();
        CHECK(client().dungeonStartState() == StartState::Idle);
        TransitionDispatch::receive(m_oldStart);
        TransitionDispatch::receive(m_start);
        m_scene.tick();
        if (m_scene.screens().isLoading())
            m_scene.finishLoading();
        m_scene.requireTown(returned.enter_id());
        CHECK(m_scene.townSync().currentEnterId() == returned.enter_id());
        client().update();
        CHECK(client().dungeonStartState() == StartState::Idle);
        CHECK_FALSE(client().session().dungeonParticipation());
        CHECK_FALSE(client().session().launchPending());
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK(client().returnCandidateAttemptsForTest() == 1);
        CHECK_FALSE(client().ticketForTest().pending());
        CHECK(serial() == m_request);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "town return with a wide enter id is handled while the dungeon page is open or closed")
    {
        bool closePage = false;
        SUBCASE("page open") {}
        SUBCASE("page closed") { closePage = true; }
        submit();
        if (closePage)
            back(false);

        auto returned = validReturn();
        returned.set_copy_id(m_start.copy_id());
        const std::uint64_t enterId = wideEnterId();
        returned.set_enter_id(enterId);
        TransitionDispatch::receive(returned);
        if (!closePage)
        {
            CHECK(client().session().pendingReturnCount() == 0);
            CHECK(client().dungeonStartState() == StartState::Requesting);
            back(false);
            client().update();
            REQUIRE(client().ticketForTest().pending());
        }
        REQUIRE(client().session().pendingReturnCount() == 1);
        REQUIRE(client().dungeonStartState() == StartState::Idle);
        m_scene.tick();
        if (m_scene.screens().isLoading())
            m_scene.finishLoading();
        m_scene.requireTown(enterId);
        client().update();
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK(client().returnCandidateAttemptsForTest() == 1);
        CHECK(m_scene.townSync().currentEnterId() == enterId);
        CHECK(serial() == m_request);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "accepted return wins over matching start between Back and the next party update")
    {
        submit();
        respond();
        REQUIRE(client().dungeonStartState() == StartState::AwaitingEntry);
        auto& party = client().session();
        const auto returned = matchingReturn();
        TransitionDispatch::receive(returned);
        const auto candidates = party.pendingBeforeStartReturns();
        REQUIRE(candidates.size() == 1);
        REQUIRE(candidates.front().enterId == returned.enter_id());
        client().update();
        const auto deferred = party.pendingBeforeStartReturns();
        REQUIRE(deferred.size() == 1);
        CHECK(deferred.front().id == candidates.front().id);
        CHECK(party.pendingReturnCount() == 0);
        CHECK_FALSE(client().ticketForTest().pending());
        back(false);
        REQUIRE(m_town->acceptsNewerServerEnter(returned.enter_id()) == true);
        REQUIRE(party.pendingBeforeStartReturns().size() == 1);
        // 弹页后、下一次队伍更新前，入战推送本身必须先处理可核验的返城。
        TransitionDispatch::receive(m_start);
        REQUIRE(party.pendingReturnCount() == 1);
        requireOneTownReturn(returned.enter_id());
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "acknowledged personal return survives the same party leaving its dungeon")
    {
        submit();
        respond();
        REQUIRE(client().dungeonStartState() == StartState::AwaitingEntry);
        auto state = client().session().state();
        state.inDungeon = true;
        ++state.revision;
        pushPartyState(state);
        const auto returned = matchingReturn();
        bool returnFirst = false;
        bool lateStart = false;
        SUBCASE("personal return before party exit") { returnFirst = true; }
        SUBCASE("personal return after party exit") {}
        SUBCASE("obsolete start between party exit and personal return") { lateStart = true; }
        if (returnFirst)
        {
            TransitionDispatch::receive(returned);
            REQUIRE(client().session().pendingBeforeStartReturns().size() == 1);
        }
        state.inDungeon = false;
        ++state.revision;
        pushPartyState(state);
        if (lateStart)
        {
            TransitionDispatch::receive(m_start);
            REQUIRE_FALSE(client().session().dungeonParticipation());
            REQUIRE_FALSE(client().session().launchPending());
            REQUIRE_FALSE(client().ticketForTest().pending());
        }
        if (!returnFirst)
            TransitionDispatch::receive(returned);
        REQUIRE(client().session().pendingBeforeStartReturns().size() == 1);
        back(false);
        requireOneTownReturn(returned.enter_id());
        TransitionDispatch::receive(m_start);
        client().update();
        CHECK_FALSE(client().session().dungeonParticipation());
        CHECK_FALSE(client().session().launchPending());
        CHECK_FALSE(client().ticketForTest().pending());
        CHECK(client().returnCandidateAttemptsForTest() == 1);
        m_scene.requireTown(returned.enter_id());
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "zero town watermark during loading retains the deferred return candidate")
    {
        submit();
        respond();
        const auto returned = matchingReturn();
        TransitionDispatch::receive(returned);
        REQUIRE(client().session().pendingBeforeStartReturns().size() == 1);
        back(false);

        auto* sync = const_cast<gameui::TownSync*>(m_town->townSyncForTest());
        REQUIRE(sync);
        sync->clear();
        CHECK(sync->currentEnterId() == 0);
        CHECK_FALSE(sync->isReady());
        client().update();
        REQUIRE(client().session().pendingBeforeStartReturns().size() == 1);
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK(client().dungeonStartState() == StartState::AwaitingEntry);
        CHECK_FALSE(client().session().dungeonLedger().started(returned.battle_id()));
        CHECK_FALSE(client().ticketForTest().pending());

        const auto verifiedEnterId = sync->beginServerEnterAttempt(returned.enter_id() - 1);
        REQUIRE(verifiedEnterId != 0);
        CHECK(verifiedEnterId < returned.enter_id());
        PB::Game::EnterSceneResp entered;
        entered.set_enter_id(verifiedEnterId);
        REQUIRE(sync->applyEnterPlayers(entered));
        REQUIRE(sync->isReady());
        REQUIRE(client().session().pendingBeforeStartReturns().size() == 1);
        requireOneTownReturn(returned.enter_id());
        REQUIRE(client().session().pendingBeforeStartReturns().empty());
        CHECK(client().session().dungeonLedger().started(returned.battle_id()));
        CHECK(client().returnCandidateAttemptsForTest() == 1);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "matching start before town watermark resolution waits while DungeonSelect is current")
    {
        const auto returned = matchingReturn();
        TransitionDispatch::receive(returned);
        REQUIRE(client().session().pendingBeforeStartReturns().size() == 1);
        TransitionDispatch::receive(m_start);
        CHECK_FALSE(client().session().dungeonParticipation());
        CHECK_FALSE(client().session().launchPending());
        CHECK_FALSE(client().ticketForTest().pending());

        auto unrelated = m_start;
        unrelated.set_battle_id(m_start.battle_id() + 1);
        unrelated.set_party_dungeon_id(m_start.party_dungeon_id() + 1);
        TransitionDispatch::receive(unrelated);
        REQUIRE(client().session().dungeonParticipation());
        CHECK(client().session().dungeonParticipation()->battleId == unrelated.battle_id());
        CHECK(client().session().dungeonParticipation()->runId == unrelated.party_dungeon_id());
        CHECK(client().session().launchPending());
        client().update();
        REQUIRE(client().ticketForTest().pending());
        CHECK(client().ticketForTest().id() != 0);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "stale return candidate does not suppress its otherwise valid start push")
    {
        const auto returned = matchingReturn();
        TransitionDispatch::receive(returned);
        REQUIRE(client().session().pendingBeforeStartReturns().size() == 1);
        const auto staleWatermark = returned.enter_id() + 1;
        back(false);
        REQUIRE(m_town->townSyncForTest());
        auto* sync = const_cast<gameui::TownSync*>(m_town->townSyncForTest());
        sync->beginServerEnterAttempt(staleWatermark);
        REQUIRE(m_town->acceptsNewerServerEnter(returned.enter_id()) == false);

        TransitionDispatch::receive(m_start);
        REQUIRE(client().session().pendingBeforeStartReturns().empty());
        REQUIRE(client().session().dungeonParticipation());
        CHECK(client().session().dungeonParticipation()->battleId == m_start.battle_id());
        CHECK(client().session().dungeonParticipation()->runId == m_start.party_dungeon_id());
        CHECK(client().session().launchPending());
        client().update();
        REQUIRE(client().ticketForTest().pending());
        CHECK(client().ticketForTest().id() != 0);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "one start received on dungeon select resumes after stale return or is cancelled by fresh return")
    {
        bool freshReturn = false;
        SUBCASE("stale return resumes start") {}
        SUBCASE("fresh return cancels start") { freshReturn = true; }
        submit();
        respond();
        auto returned = matchingReturn();
        TransitionDispatch::receive(returned);
        REQUIRE(client().session().pendingBeforeStartReturns().size() == 1);
        // 入战只推送一次；选关页上的候选必须保留该推送，等城镇水位可核验后决断。
        TransitionDispatch::receive(m_start);
        REQUIRE(client().session().pendingBeforeStartReturns().size() == 1);
        CHECK_FALSE(client().session().dungeonParticipation());
        CHECK_FALSE(client().session().launchPending());
        CHECK_FALSE(client().ticketForTest().pending());
        REQUIRE_FALSE(m_scene.screens().isLeaving(page()));

        if (!freshReturn)
        {
            auto* sync = const_cast<gameui::TownSync*>(m_town->townSyncForTest());
            REQUIRE(sync);
            sync->beginServerEnterAttempt(returned.enter_id() + 1);
        }
        back(false);
        if (freshReturn)
        {
            CHECK_FALSE(client().session().dungeonParticipation());
            CHECK_FALSE(client().session().launchPending());
            requireOneTownReturn(returned.enter_id());
        }
        else
        {
            client().update();
            REQUIRE(client().session().pendingBeforeStartReturns().empty());
            REQUIRE(client().session().dungeonParticipation());
            CHECK(client().session().dungeonParticipation()->battleId == m_start.battle_id());
            CHECK(client().session().launchPending());
            const auto entry = client().ticketForTest();
            REQUIRE(entry.pending());
            m_scene.tick();
            REQUIRE(entry.committed());
            m_scene.requireBattle(m_start.battle_id());
            client().update();
            CHECK_FALSE(client().session().launchPending());
            CHECK_FALSE(client().ticketForTest().pending());
            CHECK(client().session().pendingReturnCount() == 0);
        }
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "same-party captain replacement starts same copy despite the retired request")
    {
        submit();
        const auto oldRequest = m_request;
        const auto oldResponse = accepted();
        const auto oldCallback = StartWire::snapshot(transport(), oldRequest);
        const auto oldCopy = m_start.copy_id();
        const auto oldRoom = m_start.room_id();
        auto state = client().session().state();
        state.leaderPlayerId = gameui::PartyPlayerId{1002};
        ++state.revision;
        pushPartyState(state);
        CHECK(client().dungeonStartState() == StartState::Idle);

        m_scene.tick();
        CHECK_FALSE(client().canStartDungeon());
        REQUIRE(client().session().state().leaderPlayerId == gameui::PartyPlayerId{1002});
        REQUIRE(selectedCopyId() == oldCopy);
        CHECK(serial() == oldRequest);

        auto startB = m_start;
        startB.set_battle_id(78);
        startB.set_party_dungeon_id(9008);
        REQUIRE(startB.copy_id() == oldCopy);
        REQUIRE(startB.room_id() == oldRoom);
        TransitionDispatch::receive(startB);
        REQUIRE(client().session().launchPending());
        client().update();
        const auto entryB = client().ticketForTest();
        REQUIRE(entryB.pending());
        m_scene.tick();
        REQUIRE(entryB.committed());
        m_scene.requireBattle(startB.battle_id());
        client().update();

        oldCallback(true, static_cast<uint16_t>(PB::Game::PartyEnterDungeonResp::Id), oldResponse.SerializeAsString());
        REQUIRE(client().session().dungeonParticipation());
        CHECK(client().session().dungeonParticipation()->battleId == startB.battle_id());
        CHECK_FALSE(client().session().launchPending());
        CHECK_FALSE(client().ticketForTest().pending());
        CHECK(client().session().state().leaderPlayerId == gameui::PartyPlayerId{1002});
        CHECK(serial() == oldRequest);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "known exited run cannot claim a same-room request before its reply")
    {
        submit();
        const auto startA = m_start;
        const auto requestA = m_request;
        exitDungeonBeforeReply();
        respond();
        REQUIRE(client().dungeonStartState() == StartState::Idle);
        m_scene.tick();

        makeNewStartDistinct();
        submit();
        REQUIRE(m_request != requestA);
        REQUIRE(m_start.copy_id() == startA.copy_id());
        REQUIRE(m_start.room_id() == startA.room_id());
        REQUIRE(m_start.battle_id() != startA.battle_id());
        REQUIRE(m_start.party_dungeon_id() != startA.party_dungeon_id());
        TransitionDispatch::receive(startA);
        REQUIRE(client().dungeonStartState() == StartState::Requesting);
        REQUIRE(StartWire::pending(transport(), m_request));
        CHECK_FALSE(client().session().dungeonLedger().started(startA.battle_id()));
        REQUIRE_FALSE(client().session().dungeonParticipation());
        REQUIRE_FALSE(client().session().launchPending());
        CHECK_FALSE(client().ticketForTest().pending());

        respond();
        REQUIRE(client().dungeonStartState() == StartState::AwaitingEntry);
        requireSingleStartCommit();
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "new captain can start the same room after exit with a known or unanswered old request")
    {
        submit();
        const auto startA = m_start;
        exitDungeonBeforeReply();
        bool known = false;
        SUBCASE("late success identifies the old run before captain change")
        {
            respond();
            known = true;
        }
        SUBCASE("old request remains unanswered through the new captain's start") {}

        auto state = client().session().state();
        state.leaderPlayerId = gameui::PartyPlayerId{1002};
        ++state.revision;
        pushPartyState(state);
        m_scene.tick();
        REQUIRE_FALSE(client().canStartDungeon());
        REQUIRE(client().dungeonStartState() == StartState::Idle);
        REQUIRE(serial() == m_request);
        if (known)
        {
            TransitionDispatch::receive(startA);
            CHECK_FALSE(client().session().dungeonLedger().started(startA.battle_id()));
            REQUIRE_FALSE(client().session().dungeonParticipation());
            REQUIRE_FALSE(client().session().launchPending());
            CHECK_FALSE(client().ticketForTest().pending());
        }
        else
            REQUIRE(StartWire::pending(transport(), m_request));

        makeNewStartDistinct();
        REQUIRE(m_start.copy_id() == startA.copy_id());
        REQUIRE(m_start.room_id() == startA.room_id());
        requireSingleStartCommit();
        if (!known)
        {
            auto* battle = m_scene.screens().getCurrentScreen();
            m_connection.deliverStart(m_request, responseFor(startA));
            REQUIRE_FALSE(StartWire::pending(transport(), m_request));
            client().update();
            checkNoSecondEntry(battle);
        }
        CHECK(client().session().state().leaderPlayerId == gameui::PartyPlayerId{1002});
        CHECK(serial() == m_request);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "ordinary revision preserves an unknown or return-only run candidate until Back")
    {
        submit();
        auto expected = StartState::Unknown;
        SUBCASE("transport timeout leaves the request unknown")
        {
            StartWire::tick(transport(), 11);
            REQUIRE_FALSE(StartWire::pending(transport(), m_request));
        }
        SUBCASE("late success identifies a return-only run after exit")
        {
            exitDungeonBeforeReply();
            respond();
            expected = StartState::Idle;
        }
        REQUIRE(client().dungeonStartState() == expected);
        REQUIRE_FALSE(m_scene.screens().isLeaving(page()));
        const auto returned = matchingReturn();
        TransitionDispatch::receive(returned);
        const auto before = client().session().pendingBeforeStartReturns();
        REQUIRE(before.size() == 1);
        REQUIRE(before.front().enterId == returned.enter_id());
        auto state = client().session().state();
        ++state.revision;
        pushPartyState(state);
        const auto after = client().session().pendingBeforeStartReturns();
        REQUIRE(after.size() == 1);
        CHECK(after.front().id == before.front().id);
        CHECK(after.front().enterId == returned.enter_id());
        CHECK(client().dungeonStartState() == expected);
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK_FALSE(client().ticketForTest().pending());
        back(false);
        requireOneTownReturn(returned.enter_id());
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "timed-out dungeon request returns once whether personal return precedes or follows party exit")
    {
        submit();
        auto& party = client().session();
        auto state = party.state();
        state.inDungeon = true;
        ++state.revision;
        pushPartyState(state);
        REQUIRE(StartWire::pending(transport(), m_request));
        REQUIRE(client().dungeonStartState() == StartState::Requesting);

        const auto returned = matchingReturn();
        std::uint64_t candidateId = 0;
        const auto timeout = [&] {
            REQUIRE(StartWire::pending(transport(), m_request));
            StartWire::tick(transport(), 11);
            REQUIRE_FALSE(StartWire::pending(transport(), m_request));
            const auto expected = state.inDungeon ? StartState::Unknown : StartState::Idle;
            REQUIRE(client().dungeonStartState() == expected);
        };
        const auto exitDungeon = [&] {
            state.inDungeon = false;
            ++state.revision;
            pushPartyState(state);
        };
        const auto personalReturn = [&] {
            TransitionDispatch::receive(returned);
            const auto candidates = party.pendingBeforeStartReturns();
            REQUIRE(candidates.size() == 1);
            REQUIRE(candidates.front().enterId == returned.enter_id());
            candidateId = candidates.front().id;
        };
        SUBCASE("timeout -> 1424 -> inDungeon=false")
        {
            timeout();
            personalReturn();
            exitDungeon();
        }
        SUBCASE("timeout -> inDungeon=false -> 1424")
        {
            timeout();
            exitDungeon();
            personalReturn();
        }
        SUBCASE("inDungeon=false -> 1424 -> timeout")
        {
            exitDungeon();
            personalReturn();
            timeout();
        }
        SUBCASE("inDungeon=false -> timeout -> 1424")
        {
            exitDungeon();
            timeout();
            personalReturn();
        }
        SUBCASE("1424 -> timeout -> inDungeon=false")
        {
            personalReturn();
            timeout();
            exitDungeon();
        }
        SUBCASE("1424 -> inDungeon=false -> timeout")
        {
            personalReturn();
            exitDungeon();
            timeout();
        }
        REQUIRE_FALSE(m_scene.screens().isLeaving(page()));
        const auto retained = party.pendingBeforeStartReturns();
        REQUIRE(retained.size() == 1);
        CHECK(retained.front().id == candidateId);

        TransitionDispatch::receive(m_start);
        REQUIRE_FALSE(party.dungeonParticipation());
        REQUIRE_FALSE(party.launchPending());
        CHECK_FALSE(party.dungeonLedger().started(m_start.battle_id()));
        CHECK_FALSE(client().ticketForTest().pending());
        CHECK(party.pendingReturnCount() == 0);
        REQUIRE(party.pendingBeforeStartReturns().size() == 1);
        back(false);
        REQUIRE(m_town->acceptsNewerServerEnter(returned.enter_id()) == true);
        requireOneTownReturn(returned.enter_id());
        m_scene.tick();
        m_scene.requireTown(returned.enter_id());
        CHECK(client().returnCandidateAttemptsForTest() == 1);
        CHECK(party.pendingBeforeStartReturns().empty());
        CHECK(party.pendingReturnCount() == 0);
        CHECK_FALSE(party.dungeonParticipation());
        CHECK_FALSE(party.launchPending());
        CHECK_FALSE(client().ticketForTest().pending());
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "same-party ordinary revision retains return candidate while request awaits acknowledgement")
    {
        submit();
        const auto returned = matchingReturn();
        TransitionDispatch::receive(returned);
        const auto before = client().session().pendingBeforeStartReturns();
        REQUIRE(before.size() == 1);
        auto state = client().session().state();
        ++state.revision;
        pushPartyState(state);
        const auto after = client().session().pendingBeforeStartReturns();
        REQUIRE(after.size() == 1);
        CHECK(after.front().id == before.front().id);
        CHECK(client().dungeonStartState() == StartState::Requesting);
        CHECK(client().session().pendingReturnCount() == 0);
        respond();
        CHECK(client().dungeonStartState() == StartState::AwaitingEntry);
        REQUIRE(client().session().pendingBeforeStartReturns().size() == 1);
        back(false);
        requireOneTownReturn(returned.enter_id());
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "reconnect zero-watermark retains both candidates and accepts newer once without retransmission")
    {
        submit();
        const auto copyId = m_start.copy_id();
        respond();
        m_connection.recover(m_scene);
        const auto watermark = m_scene.townSync().currentEnterId();
        REQUIRE(watermark > 0);
        openDungeon();
        auto* sync = const_cast<gameui::TownSync*>(m_town->townSyncForTest());
        REQUIRE(sync);
        sync->clear();
        CHECK(sync->currentEnterId() == 0);

        const auto older = returnFor(76, 9006, copyId, watermark + 1);
        const auto newer = returnFor(77, 9007, copyId, watermark + 2);
        TransitionDispatch::receive(older);
        REQUIRE(client().session().pendingBeforeStartReturns().size() == 1);
        TransitionDispatch::receive(newer);
        REQUIRE(client().session().pendingBeforeStartReturns().size() == 2);
        CHECK(client().session().hasBeforeStartReturn(older.battle_id(), older.party_dungeon_id(), older.copy_id()));
        CHECK(client().session().hasBeforeStartReturn(newer.battle_id(), newer.party_dungeon_id(), newer.copy_id()));
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK_FALSE(client().ticketForTest().pending());

        const auto verifiedEnterId = sync->beginServerEnterAttempt(older.enter_id());
        REQUIRE(verifiedEnterId == older.enter_id());
        PB::Game::EnterSceneResp entered;
        entered.set_enter_id(verifiedEnterId);
        REQUIRE(sync->applyEnterPlayers(entered));
        REQUIRE(sync->isReady());
        back(false);
        requireOneTownReturn(newer.enter_id());
        CHECK_FALSE(client().session().dungeonLedger().started(older.battle_id()));
        CHECK(client().session().dungeonLedger().started(newer.battle_id()));
        client().update();
        m_scene.tick();
        CHECK(client().returnCandidateAttemptsForTest() == 1);
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK_FALSE(client().ticketForTest().pending());
        m_scene.requireTown(newer.enter_id());
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "late accepted A after party exit does not block B exact return")
    {
        submit();
        const auto responseA = accepted();
        const auto requestA = m_request;
        const auto callbackA = StartWire::snapshot(transport(), requestA);
        auto state = client().session().state();
        state.inDungeon = true;
        ++state.revision;
        pushPartyState(state);
        state.inDungeon = false;
        ++state.revision;
        pushPartyState(state);
        REQUIRE(client().dungeonStartState() == StartState::Idle);
        m_scene.tick();

        makeNewStartDistinct();
        submit();
        const auto requestB = m_request;
        REQUIRE(requestB != requestA);
        m_connection.deliverStart(requestB, accepted());
        REQUIRE_FALSE(StartWire::pending(transport(), requestB));
        CHECK(client().dungeonStartState() == StartState::AwaitingEntry);
        const auto startB = m_start;
        TransitionDispatch::receive(startB);
        REQUIRE(client().session().launchPending());
        client().update();
        const auto entryB = client().ticketForTest();
        REQUIRE(entryB.pending());
        m_scene.tick();
        REQUIRE(entryB.committed());
        m_scene.requireBattle(startB.battle_id());
        client().update();

        callbackA(true, static_cast<uint16_t>(PB::Game::PartyEnterDungeonResp::Id), responseA.SerializeAsString());
        REQUIRE(client().session().dungeonParticipation());
        CHECK(client().session().dungeonParticipation()->battleId == startB.battle_id());
        CHECK(client().session().dungeonParticipation()->runId == startB.party_dungeon_id());
        CHECK(client().session().dungeonParticipation()->copyId == startB.copy_id());
        auto returnedB = returnFor(startB.battle_id(), startB.party_dungeon_id(), startB.copy_id(), wideEnterId());
        TransitionDispatch::receive(returnedB);
        REQUIRE(client().session().pendingReturnCount() == 1);
        CHECK(client().session().findDungeonReturn(returnedB.enter_id()));
        CHECK_FALSE(client().session().dungeonParticipation());
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "reconnected permit survives stale enter id and is consumed by the accepted return")
    {
        submit();
        const auto copyId = m_start.copy_id();
        respond();
        m_connection.recover(m_scene);
        auto& party = client().session();
        const auto identity = party.identity();
        REQUIRE(identity.generation != 0);
        REQUIRE_FALSE(gameui::partyActive(party.state()));
        const auto watermark = m_scene.townSync().currentEnterId();
        REQUIRE(watermark > 0);

        const auto stale = returnFor(72, 9002, copyId, watermark);
        TransitionDispatch::receive(stale);
        CHECK(party.pendingBeforeStartReturns().empty());
        CHECK(party.pendingReturnCount() == 0);
        CHECK_FALSE(party.dungeonLedger().started(stale.battle_id()));

        const auto accepted = returnFor(73, 9003, copyId, watermark + 1);
        TransitionDispatch::receive(accepted);
        REQUIRE(party.pendingBeforeStartReturns().empty());
        REQUIRE(party.pendingReturnCount() == 1);
        CHECK(party.findDungeonReturn(accepted.enter_id()));
        CHECK(party.dungeonLedger().started(accepted.battle_id()));
        CHECK_FALSE(party.dungeonLedger().started(stale.battle_id()));
        requireOneTownReturn(accepted.enter_id());

        const auto reusedPermit = returnFor(74, 9004, copyId, accepted.enter_id() + 1);
        TransitionDispatch::receive(reusedPermit);
        CHECK(party.pendingBeforeStartReturns().empty());
        CHECK(party.pendingReturnCount() == 0);
        CHECK_FALSE(party.dungeonLedger().started(reusedPermit.battle_id()));
        CHECK(client().returnCandidateAttemptsForTest() == 1);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "reconnect permit cannot rebind to a later same-character generation")
    {
        submit();
        const auto copyId = m_start.copy_id();
        respond();
        m_connection.recover(m_scene);
        const auto firstRecovery = client().session().identity();
        m_connection.recover(m_scene);
        const auto laterRecovery = client().session().identity();
        REQUIRE(laterRecovery.playerId == firstRecovery.playerId);
        REQUIRE(laterRecovery.characterId == firstRecovery.characterId);
        REQUIRE(laterRecovery.generation != firstRecovery.generation);
        REQUIRE_FALSE(gameui::partyActive(client().session().state()));

        const auto enterId = m_scene.townSync().currentEnterId() + 1;
        const auto unrelated = returnFor(74, 9004, copyId, enterId);
        TransitionDispatch::receive(unrelated);
        CHECK(client().session().pendingBeforeStartReturns().empty());
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK_FALSE(client().session().dungeonLedger().started(unrelated.battle_id()));
        client().update();
        CHECK_FALSE(client().ticketForTest().pending());
        CHECK(client().returnCandidateAttemptsForTest() == 0);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "a subsequent real dungeon request cannot reuse the recovery return permit")
    {
        submit();
        const auto oldCopyId = m_start.copy_id();
        const auto oldBattleId = m_start.battle_id();
        const auto oldRunId = m_start.party_dungeon_id();
        respond();
        client().invalidateBattleSession();
        REQUIRE_FALSE(client().session().dungeonParticipation());
        REQUIRE(client().dungeonStartState() == StartState::Idle);
        REQUIRE(client().canStartDungeon());
        back(false);
        openDungeon();
        m_scene.tick();
        REQUIRE(startButton()->isTouchable());

        selectDifferentCopy();
        makeNewStartDistinct();
        submit();
        REQUIRE(m_start.copy_id() != oldCopyId);
        REQUIRE(StartWire::pending(transport(), m_request));
        const auto oldReturn = returnFor(oldBattleId, oldRunId, oldCopyId, wideEnterId());
        TransitionDispatch::receive(oldReturn);
        CHECK(client().session().pendingBeforeStartReturns().empty());
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK(client().dungeonStartState() == StartState::Requesting);
        CHECK(StartWire::pending(transport(), m_request));
        respond();
        CHECK(client().dungeonStartState() == StartState::AwaitingEntry);
        CHECK(client().session().pendingBeforeStartReturns().empty());
        CHECK(client().session().pendingReturnCount() == 0);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "reconnect permit is invalidated when authoritative party context changes")
    {
        submit();
        const auto copyId = m_start.copy_id();
        respond();
        m_connection.recover(m_scene);
        pushPartyState(activeParty());
        auto party42 = client().session().state();
        gameui::PartyState tombstone;
        tombstone.partyId = party42.partyId;
        tombstone.revision = party42.revision + 1;
        pushPartyState(tombstone);
        gameui::PartyState party43;
        party43.partyId = gameui::PartyId{43};
        party43.leaderPlayerId = gameui::PartyPlayerId{1002};
        party43.members = {{gameui::PartyPlayerId{1002}, "remote", 2, 60, 0}};
        party43.name = "other team";
        party43.revision = 1;
        REQUIRE(party43.members.front().playerId != client().session().identity().playerId);
        pushPartyState(party43);
        const auto unrelated = returnFor(75, 9005, copyId, m_scene.townSync().currentEnterId() + 1);
        TransitionDispatch::receive(unrelated);
        CHECK(client().session().pendingBeforeStartReturns().empty());
        CHECK(client().session().pendingReturnCount() == 0);
        CHECK_FALSE(client().session().dungeonLedger().started(unrelated.battle_id()));
        client().update();
        CHECK_FALSE(client().ticketForTest().pending());
        CHECK(client().returnCandidateAttemptsForTest() == 0);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "late accepted response after party dungeon exit authorizes return but rejects start")
    {
        submit();
        const auto response = accepted();
        auto state = client().session().state();
        state.inDungeon = true;
        ++state.revision;
        pushPartyState(state);
        state.inDungeon = false;
        ++state.revision;
        pushPartyState(state);
        CHECK(client().dungeonStartState() == StartState::Idle);

        m_connection.deliverStart(m_request, response);
        CHECK(client().dungeonStartState() == StartState::Idle);
        TransitionDispatch::receive(m_start);
        CHECK_FALSE(client().session().dungeonParticipation());
        CHECK_FALSE(client().session().launchPending());
        CHECK_FALSE(client().ticketForTest().pending());

        const auto returned = matchingReturn();
        TransitionDispatch::receive(returned);
        REQUIRE(client().session().pendingBeforeStartReturns().size() == 1);
        back(false);
        requireOneTownReturn(returned.enter_id());
        TransitionDispatch::receive(m_start);
        client().update();
        CHECK_FALSE(client().session().dungeonParticipation());
        CHECK_FALSE(client().session().launchPending());
        CHECK_FALSE(client().ticketForTest().pending());
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "idle return candidate cannot follow the same roster into another party before Back")
    {
        auto& party = client().session();
        REQUIRE(client().dungeonStartState() == StartState::Idle);
        const auto returned = matchingReturn();
        TransitionDispatch::receive(returned);
        REQUIRE(party.pendingBeforeStartReturns().size() == 1);
        auto replacement = party.state();
        gameui::PartyState tombstone;
        tombstone.partyId = replacement.partyId;
        tombstone.revision = replacement.revision + 1;
        pushPartyState(tombstone);
        replacement.partyId = gameui::PartyId{43};
        replacement.revision = 1;
        pushPartyState(replacement);
        REQUIRE(party.pendingBeforeStartReturns().empty());
        TransitionDispatch::receive(returned);
        CHECK(party.pendingBeforeStartReturns().empty());
        CHECK(party.pendingReturnCount() == 0);
        CHECK_FALSE(party.dungeonLedger().started(returned.battle_id()));
        back(false);
        client().update();
        CHECK_FALSE(client().ticketForTest().pending());
        m_scene.tick();
        REQUIRE(m_scene.screens().getCurrentScreen() == m_town);
        m_scene.requireTown(m_initialTownEnterId);
        CHECK_FALSE(party.dungeonLedger().started(returned.battle_id()));
        CHECK(party.pendingReturnCount() == 0);
        CHECK(client().returnCandidateAttemptsForTest() == 0);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "timeout after close remains unknown across reopen until authoritative entry")
    {
        submit();
        back(true);
        StartWire::tick(transport(), 11);
        REQUIRE_FALSE(StartWire::pending(transport(), m_request));
        REQUIRE(client().dungeonStartState() == StartState::Unknown);
        CHECK_FALSE(m_scene.returnFailureDialog());
        openDungeon();
        checkWait(StartState::Unknown, "结果待确认");
        back(false);
        enterOnce();
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "explicit rejection after Back releases the request without a town dialog")
    {
        submit();
        back(false);
        const auto opened = m_scene.screens().getUIManager()->openSequence();
        respond(409);
        m_scene.tick();
        CHECK(m_scene.screens().getCurrentScreen() == m_town);
        CHECK(m_scene.screens().getUIManager()->openSequence() == opened);
        CHECK(client().dungeonStartState() == StartState::Idle);
        openDungeon();
        CHECK(serial() == m_request);
        submit();
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "rejection explains the reason and preserves chapter, copy and scroll for retry")
    {
        auto* chapters = container()->getChild("chapterList")->as<fairygui::GList>();
        auto* copies = container()->getChild("copyList")->as<fairygui::GList>();
        REQUIRE(chapters->numChildren() > 1);
        chapters->getChildAt(1)->dispatchEvent(fairygui::UIEventType::Click);
        REQUIRE(copies->numChildren() > 1);
        copies->getChildAt(1)->dispatchEvent(fairygui::UIEventType::Click);
        chapters->ensureBoundsCorrect();
        auto* scroll = chapters->getScrollPane();
        REQUIRE(scroll);
        scroll->scrollBottom();
        const float pos = scroll->getPosY();
        REQUIRE(pos > 0);
        const std::string chapter(detail()->getChild("chapterName")->getText());
        const std::string copy(detail()->getChild("copyName")->getText());
        submit();
        respond(409);
        m_scene.frames(60);
        auto* dialog = m_scene.returnFailureDialog();
        REQUIRE(dialog);
        CHECK(dialog->getChild<fairygui::GLabel>("textContent")->getText() == "状态切换中，请稍后再试");
        dialog->getChild<fairygui::GButton>("confirmButtonCenter")->dispatchEvent(fairygui::UIEventType::Click);
        m_scene.frames(60);
        REQUIRE_FALSE(m_scene.returnFailureDialog());
        REQUIRE(client().dungeonStartState() == StartState::Idle);
        CHECK(detail()->getChild("chapterName")->getText() == chapter);
        CHECK(detail()->getChild("copyName")->getText() == copy);
        CHECK(chapters->getChildAt(1)->as<fairygui::GComponent>()->getChild("selection")->isVisible());
        CHECK(copies->getChildAt(1)->as<fairygui::GComponent>()->getChild("selection")->isVisible());
        CHECK(scroll->getPosY() == doctest::Approx(pos));
        CHECK(serial() == m_request);
        submit();
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "open page rechecks captain and online status before the next refresh")
    {
        auto& party = client().session();
        auto state = activeParty();
        const auto before = serial();
        gameui::PartyStateError error;
        state.leaderPlayerId = gameui::PartyPlayerId{1002};
        ++state.revision;
        REQUIRE(party.receiveState(party.identity(), state, error));
        startButton()->dispatchEvent(fairygui::UIEventType::Click);
        m_scene.tick();
        CHECK(serial() == before);
        CHECK_FALSE(startButton()->isTouchable());
        CHECK(hint()->getText() == "组队中仅队长可以开始副本");
        auto* roster = container()->getChild("partyRosterText")->as<fairygui::GTextField>();
        CHECK(roster->getText().find("队长：member") != std::string::npos);
        state.leaderPlayerId = gameui::PartyPlayerId{1001};
        state.members[1].online = false;
        ++state.revision;
        REQUIRE(party.receiveState(party.identity(), state, error));
        m_scene.tick();
        CHECK(roster->getText().find("member（离线）") != std::string::npos);
        CHECK(hint()->getText() == "有离线队员，无法开始新副本");
        CHECK_FALSE(startButton()->isTouchable());
        detail()->getChild("btnPractice")->dispatchEvent(fairygui::UIEventType::Click);
        CHECK_FALSE(m_scene.screens().isLeaving(page()));
        CHECK(serial() == before);
        state.members[1].online = true;
        ++state.revision;
        REQUIRE(party.receiveState(party.identity(), state, error));
        m_scene.tick();
        submit();
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "extracted response cannot claim the same character's replacement request")
    {
        submit();
        const auto old = StartWire::snapshot(transport(), m_request);
        const auto oldResponse = accepted();
        m_connection.recover(m_scene);
        REQUIRE(client().dungeonStartState() == StartState::Idle);
        auto& party = client().session();
        gameui::PartyStateError error;
        REQUIRE(party.receiveState(party.identity(), activeParty(), error));
        openDungeon();
        // 同角色重进相同副本，旧成功回执隔离的场次不能复用。
        makeNewStartDistinct();
        submit();
        REQUIRE(m_start.copy_id() == oldResponse.copy_id());
        REQUIRE(m_start.room_id() == oldResponse.room_id());
        REQUIRE(m_start.battle_id() != oldResponse.battle_id());
        REQUIRE(m_start.party_dungeon_id() != oldResponse.party_dungeon_id());
        old(true, static_cast<uint16_t>(PB::Game::PartyEnterDungeonResp::Id), oldResponse.SerializeAsString());
        m_scene.tick();
        checkWait(StartState::Requesting, "正在请求");
        REQUIRE(StartWire::pending(transport(), m_request));
        respond();
        m_scene.tick();
        checkWait(StartState::AwaitingEntry, "等待入场");
    }

}

namespace
{
// 只依赖导出节点名，允许详情区在界面调整时增加嵌套容器。
template<class T>
T* findDungeonNode(fairygui::GComponent& root, const char* name)
{
    for (int index = 0; index < root.numChildren(); ++index)
    {
        auto* child = root.getChildAt(index);
        if (child->name == name)
            return child->as<T>();
        if (auto* component = dynamic_cast<fairygui::GComponent*>(child))
        {
            if (auto* found = findDungeonNode<T>(*component, name))
                return found;
        }
    }
    return nullptr;
}

// 点击实际目录行选择有怪物的副本，不能用空房间绕过本次回归条件。
std::int32_t selectMonsterCopy(fairygui::GComponent& root)
{
    auto* chapters = findDungeonNode<fairygui::GList>(root, "chapterList");
    auto* copies = findDungeonNode<fairygui::GList>(root, "copyList");
    REQUIRE(chapters);
    REQUIRE(copies);
    const auto& config = mugen::conf::Config::instance();
    gameui::DungeonEntryStore entries;
    std::string error;
    REQUIRE(entries.load("/UI/dungeon_entries.json",
        ax::FileUtils::getInstance()->getStringFromFile("/UI/dungeon_entries.json"), error));
    const auto catalog = gameui::resolveDungeonCatalog(config, entries, gameui::DungeonEntryCategory::Stage,
        AppContext::get().gameSession()->selectedCharacter.level);
    for (int chapterIndex = chapters->numChildren() - 1; chapterIndex >= 0; --chapterIndex)
    {
        chapters->getChildAt(chapterIndex)->dispatchEvent(fairygui::UIEventType::Click);
        for (int copyIndex = copies->numChildren() - 1; copyIndex >= 0; --copyIndex)
        {
            auto* row = copies->getChildAt(copyIndex)->as<fairygui::GComponent>();
            const auto entry = std::find_if(catalog.entries.begin(), catalog.entries.end(), [&](const auto& candidate) {
                return candidate.entryId == row->name && candidate.status == gameui::DungeonEntryStatus::Ready;
            });
            if (entry == catalog.entries.end())
                continue;
            const auto copyId = static_cast<std::int32_t>(reinterpret_cast<intptr_t>(row->getData()));
            const auto& copy = config.get<mugen::conf::CopyConfig>(copyId);
            const auto& stage = config.get<mugen::conf::StageConfig>(copy.stageId);
            const auto& room = config.get<mugen::conf::RoomConfig>(stage.roomId);
            if (std::any_of(room.monsterIds.begin(), room.monsterIds.end(), [](auto id) { return id > 0; }))
            {
                row->dispatchEvent(fairygui::UIEventType::Click);
                REQUIRE(row->getChild("selection")->isVisible());
                return copyId;
            }
        }
    }
    FAIL("dungeon catalog must contain a selectable copy with monsters");
    return 0;
}

// 出栈只恢复可见性；等城镇再次发布并揭盖后，真实菜单监听才允许接收点击。
void awaitDungeonOriginTown(TransitionFixture& fixture, gameui::TownScreen& town)
{
    const auto identity = AppContext::get().gameSession()->party.identity();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    REQUIRE(fixture.screens().getCurrentScreen() == &town);
    while ((!town.isActive() || town.isLoadingCovered() || !town.isReadyToReveal()) &&
           std::chrono::steady_clock::now() < deadline)
    {
        ax::Director::getInstance()->getScheduler()->update(1.0f / 60);
        fixture.frames(1);
        REQUIRE(fixture.screens().getCurrentScreen() == &town);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    INFO("Town dungeon origin: active=", town.isActive(), ", loading=", town.isLoading(),
         ", covered=", town.isLoadingCovered(), ", ready=", town.isReadyToReveal(),
         ", leaving=", fixture.screens().isLeaving(town),
         ", overlay=", fixture.screens().getUIManager()->hasRenderedWidget());
    REQUIRE(AppContext::get().gameSession()->party.matches(identity));
    REQUIRE(town.isActive());
    REQUIRE_FALSE(town.isLoadingCovered());
    REQUIRE(town.isReadyToReveal());
    REQUIRE_FALSE(fixture.screens().isLeaving(town));
    REQUIRE(town.getContent()->isVisible());
    REQUIRE(fixture.townSync().isReady());
    REQUIRE_FALSE(fixture.screens().getUIManager()->hasRenderedWidget());
    REQUIRE(gameui::InputFocus::sampler());
}

void requireDungeonCategory(gameui::DungeonSelectScreen& page, gameui::DungeonEntryCategory category)
{
    auto* root = page.getChild<fairygui::GLoader>("container")->getComponent();
    auto* copies = findDungeonNode<fairygui::GList>(*root, "copyList");
    REQUIRE(copies);
    REQUIRE(copies->numChildren() > 0);
    gameui::DungeonEntryStore entries;
    std::string error;
    REQUIRE(entries.load("/UI/dungeon_entries.json",
        ax::FileUtils::getInstance()->getStringFromFile("/UI/dungeon_entries.json"), error));
    const auto catalog = gameui::resolveDungeonCatalog(mugen::conf::Config::instance(), entries, category,
        AppContext::get().gameSession()->selectedCharacter.level);
    for (int index = 0; index < copies->numChildren(); ++index)
    {
        const auto identity = copies->getChildAt(index)->name;
        CHECK(std::any_of(catalog.entries.begin(), catalog.entries.end(), [&](const auto& entry) {
            return entry.entryId == identity;
        }));
    }
}
}  // namespace

TEST_SUITE("DungeonTownRouting")
{
    TEST_CASE_FIXTURE(DungeonStartFixture, "town menu opens the unified catalog on Stage with category tabs")
    {
        back(false);
        awaitDungeonOriginTown(m_scene, *m_town);
        m_town->getChild<fairygui::GComponent>("mainMenuButton")->dispatchEvent(fairygui::UIEventType::Click);
        fairygui::GComponent* menu = nullptr;
        for (auto* child : m_town->getContent()->getChildren())
            if (auto* item = child->getPackageItem(); item && item->name == "MainMenu")
                menu = child->as<fairygui::GComponent>();
        REQUIRE(menu);
        auto* opening = fairygui::GTween::getTween(menu, fairygui::TweenPropType::X);
        REQUIRE(opening);
        opening->kill(true);
        auto* sampler = gameui::InputFocus::sampler();
        REQUIRE(sampler);
        sampler->setDirectionKey(mugen::sim::DirectionKey::Right, true);
        menu->getChild("dungeonButton")->dispatchEvent(fairygui::UIEventType::Click);
        REQUIRE(m_scene.screens().isLeaving(*m_town));
        CHECK(sampler->direction() == mugen::sim::InputDirection::Neutral);
        m_scene.tick();
        requireDungeonCategory(page(), gameui::DungeonEntryCategory::Stage);
        auto* categories = findDungeonNode<fairygui::GList>(*container(), "categoryList");
        REQUIRE(categories);
        CHECK(categories->numChildren() == 5);
        fairygui::GComponent* nest = nullptr;
        for (int index = 0; index < categories->numChildren(); ++index)
        {
            auto* tab = categories->getChildAt(index)->as<fairygui::GComponent>();
            if (tab->getChild("label")->getText() == "狩猎")
                nest = tab;
        }
        REQUIRE(nest);
        nest->dispatchEvent(fairygui::UIEventType::Click);
        requireDungeonCategory(page(), gameui::DungeonEntryCategory::Nest);
        CHECK_FALSE(m_scene.screens().isLeaving(page()));
        CHECK_FALSE(m_scene.screens().getUIManager()->hasRenderedWidget());
    }

    TEST_CASE("entering an authored Nest portal opens its catalog without the retired rejection")
    {
        TransitionFixture fixture;
        fixture.finishLoading();
        const auto& config = mugen::conf::Config::instance();
        const mugen::conf::TownConfig* origin = nullptr;
        size_t gateIndex = 0;
        for (const auto& town : config.table<mugen::conf::TownConfig>())
        {
            for (size_t index = 0; index < town.portalIds.size(); ++index)
            {
                if (town.portalDestType.at(index) != 1 || town.portalDestRoomIds.at(index).empty())
                    continue;
                const auto& destinations = town.portalDestRealRoomIds.at(index);
                const auto code = !destinations.empty() && destinations.front() > 0
                    ? destinations.front() : town.portalDestRoomIds.at(index).front();
                if (gameui::dungeonCategoryFromFunctionCode(code) == gameui::DungeonEntryCategory::Nest)
                {
                    origin = &town;
                    gateIndex = index;
                    break;
                }
            }
            if (origin)
                break;
        }
        REQUIRE(origin);
        const auto roleId = gameui::resolveLocalPlayerRoleId();
        REQUIRE(roleId);
        const auto radius = config.get<mugen::conf::PortalConfig>(origin->portalIds.at(gateIndex)).radius +
            config.getById<mugen::conf::battle::RoleDef>(*roleId).radius;
        gameui::TownBootParams boot;
        boot.townId = origin->id;
        boot.spawnX = origin->portalPosX.at(gateIndex) + radius + 20;
        boot.spawnZ = origin->portalPosZ.at(gateIndex);
        boot.serverReturn.emplace().enterId = 71;
        const auto returned = validReturn();
        boot.serverReturn->players.assign(returned.players().begin(), returned.players().end());
        const auto entry = fixture.screens().switchScreen<gameui::TownScreen>(boot);
        fixture.tick();
        REQUIRE(entry.committed());
        fixture.finishLoading();
        auto* town = dynamic_cast<gameui::TownScreen*>(fixture.screens().getCurrentScreen());
        REQUIRE(town);
        awaitDungeonOriginTown(fixture, *town);
        auto* sampler = gameui::InputFocus::sampler();
        REQUIRE(sampler);
        sampler->setDirectionKey(mugen::sim::DirectionKey::Left, true);
        for (int frame = 0; frame < 120 && fixture.screens().getCurrentScreen() == town; ++frame)
            fixture.frames(1);
        CHECK(sampler->direction() == mugen::sim::InputDirection::Neutral);
        auto* dungeon = dynamic_cast<gameui::DungeonSelectScreen*>(fixture.screens().getCurrentScreen());
        REQUIRE(dungeon);
        requireDungeonCategory(*dungeon, gameui::DungeonEntryCategory::Nest);
        CHECK_FALSE(fixture.screens().getUIManager()->hasRenderedWidget());
    }
}

TEST_SUITE("DungeonPractice")
{
    TEST_CASE_FIXTURE(DungeonStartFixture, "offline button launches the selected monster copy through session PvE")
    {
        std::optional<gameui::TownReturnSource> origin;
        SUBCASE("menu entry without a return source") {}
        SUBCASE("town entry preserves its precise return source")
        {
            origin = gameui::TownReturnSource{mugen::Fixed::ratio(1285, 4), mugen::Fixed::ratio(287, 4), -1, 42};
        }
        back(false);
        gameui::PartyState tombstone;
        tombstone.partyId = client().session().state().partyId;
        tombstone.revision = client().session().state().revision + 1;
        pushPartyState(tombstone);
        REQUIRE_FALSE(gameui::partyActive(client().session().state()));
        gameui::DungeonSelectParams selection;
        selection.returnSource = origin;
        openDungeon(selection);
        const auto copyId = selectMonsterCopy(*container());
        const auto& config = mugen::conf::Config::instance();
        const auto roomId = config.get<mugen::conf::StageConfig>(config.get<mugen::conf::CopyConfig>(copyId).stageId).roomId;
        auto& source = page();
        CHECK_FALSE(m_scene.screens().isLeaving(source));
        auto* practice = findDungeonNode<fairygui::GButton>(*container(), "btnPractice");
        REQUIRE(practice);
        REQUIRE(practice->isVisible());
        REQUIRE(practice->isTouchable());
        const auto before = serial();
        practice->dispatchEvent(fairygui::UIEventType::Click);
        REQUIRE(m_scene.screens().isLeaving(source));
        CHECK(serial() == before);
        CHECK_FALSE(m_scene.screens().getUIManager()->hasRenderedWidget());

        // 交付后只检查真实 GameScreen 保存的参数，不驱动战斗资源或模拟初始化。
        m_scene.tick();
        auto* battle = dynamic_cast<gameui::GameScreen*>(m_scene.screens().getCurrentScreen());
        REQUIRE(battle);
        REQUIRE(battle->isLoading());
        const auto* launch = battle->localParamsForTest();
        REQUIRE(launch);
        CHECK(launch->copyId == copyId);
        CHECK(launch->roomId == roomId);
        CHECK_FALSE(launch->offlinePractice);
        CHECK_FALSE(launch->offlineLaunch);
        CHECK(launch->roleId == 0);
        CHECK(launch->level == 0);
        CHECK(launch->opponentRoleId == 0);
        CHECK(launch->returnSource.has_value() == origin.has_value());
        if (origin)
        {
            REQUIRE(launch->returnSource);
            CHECK(launch->returnSource->townId == origin->townId);
            CHECK(launch->returnSource->x.raw == origin->x.raw);
            CHECK(launch->returnSource->z.raw == origin->z.raw);
            CHECK(launch->returnSource->facing == origin->facing);
        }
        CHECK_FALSE(client().session().dungeonParticipation());
        CHECK_FALSE(client().session().launchPending());
        CHECK(serial() == before);
    }

    TEST_CASE_FIXTURE(DungeonStartFixture, "grouped offline clicks cannot launch locally or submit party Start")
    {
        SUBCASE("captain") {}
        SUBCASE("member") { changeCaptain(gameui::PartyPlayerId{1002}); }
        selectMonsterCopy(*container());
        auto* practice = findDungeonNode<fairygui::GButton>(*container(), "btnPractice");
        REQUIRE(practice);
        CHECK_FALSE(practice->isTouchable());
        const auto before = serial();
        auto* source = &page();
        // 直接派发还覆盖按钮不可触摸时的迟到事件，不能仅靠灰态阻止提交。
        practice->dispatchEvent(fairygui::UIEventType::Click);
        CHECK_FALSE(m_scene.screens().isLeaving(*source));
        m_scene.tick();
        CHECK(m_scene.screens().getCurrentScreen() == source);
        CHECK(serial() == before);
        CHECK(client().dungeonStartState() == StartState::Idle);
        CHECK_FALSE(client().session().dungeonParticipation());
        CHECK_FALSE(client().session().launchPending());
        CHECK_FALSE(m_scene.screens().getUIManager()->hasRenderedWidget());
    }
}
#endif

TEST_CASE("Party transition runtime: typed start is retained and duplicates do not dispatch during loading")
{
    TransitionFixture fixture;
    auto& party = fixture.client().session();
    const auto start = configuredStart();
    TransitionDispatch::receive(start);
    REQUIRE(party.dungeonLedger().started(start.battle_id()));
    TransitionDispatch::receive(start);
    fixture.client().update();
    CHECK(fixture.screens().getCurrentScreen() == fixture.loading());
    CHECK(fixture.screens().isLoading());
    CHECK(party.launchPending());
    CHECK(party.pendingReturnCount() == 0);
    auto wrong = validReturn();
    wrong.set_copy_id(102);
    TransitionDispatch::receive(wrong);
    CHECK(party.pendingReturnCount() == 0);
    CHECK(party.launchPending());
    TransitionDispatch::receive(validReturn());
    CHECK_FALSE(party.launchPending());
    CHECK_FALSE(party.dungeonParticipation());
    CHECK(party.pendingReturnCount() == 1);
    CHECK_FALSE(fixture.screens().isLeaving(*fixture.loading()));
    fixture.client().update();
    CHECK(fixture.screens().getCurrentScreen() == fixture.loading());
    TransitionDispatch::receive(start);
    CHECK(fixture.screens().getCurrentScreen() == fixture.loading());
    CHECK_FALSE(party.launchPending());
    fixture.screens().update(0);
    fixture.requireTown(300);
    CHECK(party.pendingReturnCount() == 1);
    fixture.client().update();
    CHECK(party.pendingReturnCount() == 0);
}

TEST_CASE("Party transition runtime: retained start dispatches once after loading completes")
{
    TransitionFixture fixture;
    fixture.finishLoading();
    PartyConnection connection(true);
    connection.selectParty();
    auto start = configuredStart();
    int receipts = 0;
    const auto requestSerial = connection.startDungeon(start.copy_id(), start.room_id(), [&](const auto& result) {
        CHECK(result.accepted());
        ++receipts;
    });
    REQUIRE(fixture.client().dungeonStartState() == gameui::PartyDungeonStartState::Requesting);
    PB::Game::PartyEnterDungeonResp response;
    response.set_code(0);
    response.set_battle_id(start.battle_id());
    response.set_party_dungeon_id(start.party_dungeon_id());
    response.set_copy_id(start.copy_id());
    response.set_room_id(start.room_id());
    connection.deliverStartResponse(requestSerial, response);
    CHECK(receipts == 1);
    CHECK(fixture.client().dungeonStartState() == gameui::PartyDungeonStartState::AwaitingEntry);
    CHECK_FALSE(fixture.screens().isLeaving(*fixture.screens().getCurrentScreen()));
    TransitionDispatch::receive(start);
    fixture.finishLoading();
    fixture.client().update();
    REQUIRE(fixture.screens().getCurrentScreen() == fixture.loading());
    CHECK(fixture.client().session().launchPending());
    fixture.screens().update(0);
    auto* launched = fixture.screens().getCurrentScreen();
    REQUIRE(launched != fixture.loading());
    fixture.requireBattle(71);
    CHECK(receipts == 1);
    CHECK_FALSE(fixture.screens().isLeaving(*launched));
    TransitionDispatch::receive(start);
    fixture.client().update();
    CHECK_FALSE(fixture.client().session().launchPending());
    CHECK(fixture.screens().getCurrentScreen() == launched);
    CHECK_FALSE(fixture.screens().isLeaving(*launched));
    REQUIRE(fixture.screens().isLoading());
    TransitionDispatch::receive(validReturn());
    TransitionDispatch::receive(validReturn());
    CHECK(fixture.client().session().pendingReturnCount() == 1);
    fixture.tick();
    fixture.requireTown(300);
    auto* returned = fixture.screens().getCurrentScreen();
    auto duplicate = validReturn();
    duplicate.set_enter_id(301);
    TransitionDispatch::receive(duplicate);
    fixture.client().update();
    CHECK(fixture.client().session().pendingReturnCount() == 0);
    CHECK(fixture.screens().getCurrentScreen() == returned);
    CHECK_FALSE(fixture.screens().isLeaving(*returned));
}

TEST_CASE("Party transition runtime: unknown rollback outside TownScreen cannot consume a future start")
{
    TransitionFixture fixture;
    TransitionDispatch::receive(validReturn());
    CHECK_FALSE(fixture.client().session().dungeonLedger().started(71));
    CHECK(fixture.client().session().pendingReturnCount() == 0);
    CHECK(fixture.screens().getCurrentScreen() == fixture.loading());
    TransitionDispatch::receive(configuredStart());
    CHECK(fixture.client().session().launchPending());
}

TEST_CASE("Party transition runtime: return cancels only the queued battle and precedes the next start")
{
    TransitionFixture fixture;
    fixture.finishLoading();
    auto& party = fixture.client().session();
    auto start = configuredStart();
    TransitionDispatch::receive(start);
    fixture.client().update();
    REQUIRE(fixture.screens().isLeaving(*fixture.loading()));
    auto wrong = validReturn();
    wrong.set_party_dungeon_id(9002);
    TransitionDispatch::receive(wrong);
    CHECK(fixture.screens().isLeaving(*fixture.loading()));
    TransitionDispatch::receive(validReturn());
    CHECK_FALSE(fixture.screens().isLeaving(*fixture.loading()));
    auto page = fixture.screens().switchScreen<gameui::Screen>();
    fixture.client().update();
    start.set_battle_id(72);
    start.set_party_dungeon_id(9002);
    TransitionDispatch::receive(start);
    TransitionDispatch::receive(validReturn());
    REQUIRE(party.dungeonParticipation());
    CHECK(party.dungeonParticipation()->battleId == 72);
    CHECK(party.pendingReturnCount() == 1);
    CHECK(party.launchPending());
    PB::Town::ScenePlayerLeavePush leave;
    leave.set_enter_id(300);
    leave.set_player_id(1002);
    TransitionDispatch::receive(leave);
    fixture.screens().update(0);
    CHECK_FALSE(page.committed());
    fixture.requireTown(300);
    fixture.finishLoading();
    CHECK(party.pendingReturnCount() == 0);
    CHECK(party.launchPending());
    fixture.tick();
    fixture.requireBattle(72);
    TransitionDispatch::receive(validReturn());
    CHECK(party.pendingReturnCount() == 0);
    REQUIRE(party.dungeonParticipation());
    CHECK(party.dungeonParticipation()->battleId == 72);
}

TEST_CASE("Party transition runtime: session change expires queued navigation even with identical ids")
{
    TransitionFixture fixture;
    fixture.finishLoading();
    auto& party = fixture.client().session();
    TransitionDispatch::receive(configuredStart());
    SUBCASE("entry") { CHECK(party.launchPending()); }
    SUBCASE("return") { TransitionDispatch::receive(validReturn()); }
    fixture.client().update();
    REQUIRE(fixture.screens().isLeaving(*fixture.loading()));
    party.begin(gameui::PartyPlayerId{1001}, 99);
    fixture.screens().update(0);
    CHECK(fixture.screens().getCurrentScreen() == fixture.loading());
    CHECK_FALSE(party.launchPending());
    CHECK(party.pendingReturnCount() == 0);
    CHECK_FALSE(party.dungeonLedger().started(71));
}

TEST_CASE("Party transition runtime: pre-start restore requires a newer town enter and closes only that run")
{
    TransitionFixture fixture;
    fixture.finishLoading();
    gameui::TownBootParams boot;
    boot.serverReturn.emplace().enterId = 299;
    const auto entry = fixture.screens().switchScreen<gameui::TownScreen>(boot);
    fixture.tick();
    REQUIRE(entry.committed());
    fixture.requireTown(299);
    auto& party = fixture.client().session();
    auto start = configuredStart();
    start.set_battle_id(172);
    start.set_party_dungeon_id(19002);
    auto stale = validReturn();
    stale.set_enter_id(299);
    stale.set_battle_id(start.battle_id());
    stale.set_party_dungeon_id(start.party_dungeon_id());
    TransitionDispatch::receive(stale);
    CHECK_FALSE(party.dungeonLedger().started(start.battle_id()));
    CHECK(party.pendingReturnCount() == 0);
    auto returned = validReturn();
    returned.set_battle_id(start.battle_id());
    returned.set_party_dungeon_id(start.party_dungeon_id());
    returned.set_enter_id(300);
    TransitionDispatch::receive(returned);
    TransitionDispatch::receive(start);
    CHECK(party.dungeonLedger().started(start.battle_id()));
    CHECK_FALSE(party.dungeonParticipation());
    CHECK_FALSE(party.launchPending());
    fixture.tick();
    fixture.requireTown(300);
}

TEST_CASE("Party transition runtime: displaced authority is retried until attachment")
{
    TransitionFixture fixture;
    fixture.finishLoading();
    TransitionDispatch::receive(configuredStart());
    fixture.client().update();
    auto higher = fixture.screens().switchFor<gameui::Screen>(gameui::NavigationPriority::Return, [] { return true; });
    fixture.screens().update(0);
    REQUIRE(higher.committed());
    CHECK(fixture.client().session().launchPending());
    fixture.tick();
    fixture.requireBattle(71);
    fixture.client().update();
    CHECK_FALSE(fixture.client().session().launchPending());
    TransitionDispatch::receive(validReturn());
    PB::Town::ScenePlayerLeavePush leave;
    leave.set_enter_id(300);
    leave.set_player_id(1002);
    TransitionDispatch::receive(leave);
    fixture.client().update();
    const auto displaced = fixture.client().ticketForTest();
    auto reset = fixture.screens().switchFor<gameui::Screen>(gameui::NavigationPriority::SessionReset, [] { return true; });
    fixture.screens().update(0);
    REQUIRE(reset.committed());
    REQUIRE(displaced.status() == gameui::NavigationStatus::Expired);
    CHECK(fixture.client().session().pendingReturnCount() == 1);
    fixture.client().update();
    REQUIRE(fixture.client().ticketForTest().cancel());
    fixture.screens().update(0);
    CHECK(fixture.client().returnCandidateAttemptsForTest() == 0);
    CHECK(fixture.client().session().pendingReturnCount() == 1);
    fixture.tick();
    fixture.requireTown(300);
    fixture.client().update();
    CHECK(fixture.client().session().pendingReturnCount() == 0);
    fixture.finishLoading();
    REQUIRE(fixture.townSync().isReady());
    CHECK(fixture.townSync().remotePlayers().empty());
    CHECK(fixture.client().returnCandidateAttemptsForTest() == 1);
}

TEST_CASE("Party transition runtime: rejected authority return waits for explicit retry")
{
    TransitionFixture fixture;
    fixture.finishLoading();
    auto& party = fixture.client().session();
    TransitionDispatch::receive(configuredStart());
    const auto returned = validReturn();
    TransitionDispatch::receive(returned);
    REQUIRE(party.pendingReturnCount() == 1);

    // 快照中的 1002 离场，1003 在构造前进入，在加载中离场。若等到 onEnter 再补交会复活 1003。
    PB::Town::ScenePlayerLeavePush leave;
    leave.set_enter_id(returned.enter_id());
    leave.set_player_id(1002);
    TransitionDispatch::receive(leave);
    PB::Town::ScenePlayerEnterPush enter;
    enter.set_enter_id(returned.enter_id());
    *enter.mutable_player() = returned.players(1);
    enter.mutable_player()->set_player_id(1003);
    TransitionDispatch::receive(enter);

    auto nextStart = configuredStart();
    nextStart.set_battle_id(72);
    nextStart.set_party_dungeon_id(9002);
    {
        TownPackageConflict conflict;
        fixture.tick();
        const auto rejected = fixture.client().ticketForTest();
        REQUIRE(rejected.status() == gameui::NavigationStatus::Rejected);
        CHECK(party.pendingReturnCount() == 1);
        REQUIRE(fixture.screens().getCurrentScreen() == fixture.loading());
        CHECK_FALSE(fixture.screens().isLeaving(*fixture.loading()));
        const int priorUpdates = fixture.loadingUpdates();
        const auto opened = fixture.screens().getUIManager()->openSequence();
        // 失败后的新消息也得保留，下一场不能抢在本次返城前面。
        enter.mutable_player()->set_player_id(1004);
        enter.mutable_player()->mutable_appearance()->set_name("before loading");
        TransitionDispatch::receive(enter);
        TransitionDispatch::receive(nextStart);
        fixture.frames(120);
        REQUIRE(fixture.screens().getCurrentScreen() == fixture.loading());
        CHECK(fixture.loadingUpdates() == priorUpdates + 120);
        CHECK_FALSE(fixture.loading()->isLoadingCovered());
        CHECK(fixture.client().returnCandidateAttemptsForTest() == 1);
        CHECK(party.pendingReturnCount() == 1);
        CHECK(party.launchPending());
        CHECK(fixture.client().ticketForTest().id() == rejected.id());
        CHECK(fixture.client().ticketForTest().status() == gameui::NavigationStatus::Rejected);
        CHECK(fixture.screens().getUIManager()->openSequence() == opened + 1);
        auto* dialog = fixture.returnFailureDialog();
        REQUIRE(dialog);
        REQUIRE(dialog->getState() == gameui::UIState::Visible);
        CHECK(dialog->getChild<fairygui::GButton>("confirmButton")->getTitle() == "重试");
        CHECK(dialog->getChild<fairygui::GButton>("cancelButton")->getTitle() == "退出游戏");
        CHECK(fixture.screens().getUIManager()->requestBack());
        REQUIRE(dialog->getState() == gameui::UIState::Visible);
        ax::EventKeyboard escape(ax::EventKeyboard::KeyCode::KEY_ESCAPE, true, false);
        ax::Director::getInstance()->getEventDispatcher()->dispatchEvent(&escape);
        CHECK(escape.isStopped());
        REQUIRE(fixture.returnFailureDialog() == dialog);
        REQUIRE(dialog->getState() == gameui::UIState::Visible);
        CHECK(fixture.client().ticketForTest().id() == rejected.id());
    }

    fixture.frames(2);
    CHECK(fixture.client().returnCandidateAttemptsForTest() == 1);
    auto* dialog = fixture.returnFailureDialog();
    REQUIRE(dialog);
    dialog->getChild<fairygui::GButton>("confirmButton")->dispatchEvent(fairygui::UIEventType::Click);
    fixture.tick();
    REQUIRE(fixture.client().ticketForTest().committed());
    CHECK(fixture.client().returnCandidateAttemptsForTest() == 2);
    CHECK(party.pendingReturnCount() == 1);
    fixture.requireTown(returned.enter_id());
    REQUIRE_FALSE(fixture.townSync().isReady());
    leave.set_player_id(1003);
    TransitionDispatch::receiveDuringLoading(leave);
    fixture.client().update();
    CHECK(party.pendingReturnCount() == 0);
    CHECK(party.launchPending());
    PB::Town::ScenePlayerAppearancePush appearance;
    appearance.set_enter_id(returned.enter_id());
    appearance.set_player_id(1004);
    *appearance.mutable_appearance() = returned.players(1).appearance();
    appearance.mutable_appearance()->set_name("during loading");
    appearance.mutable_appearance()->set_level(37);
    TransitionDispatch::receiveDuringLoading(appearance);
    PB::Town::ScenePlayerStatesPush states;
    states.set_enter_id(returned.enter_id());
    auto* state = states.add_players();
    state->set_player_id(1004);
    state->set_server_time_ms(10000);
    state->mutable_movement()->mutable_pos()->set_x(333000);
    state->mutable_movement()->set_facing(1);
    TransitionDispatch::receiveDuringLoading(states);
    leave.set_player_id(1004);
    leave.set_enter_id(returned.enter_id() - 1);
    TransitionDispatch::receiveDuringLoading(leave);
    CHECK(fixture.townSync().remotePlayers().empty());
    fixture.finishLoading();
    REQUIRE(fixture.townSync().isReady());
    const auto players = fixture.townSync().remotePlayers();
    REQUIRE(players.size() == 1);
    CHECK(players.front().playerId == 1004);
    CHECK(players.front().name == "during loading");
    CHECK(players.front().level == 37);
    CHECK(players.front().classId == 2);
    auto& sync = *const_cast<gameui::TownSync*>(&fixture.townSync());
    sync.tick(1.0f / 30.0f);
    const auto updates = sync.takePuppetUpdates();
    REQUIRE(updates.size() == 1);
    CHECK(updates.front().position.x == mugen::Fixed::fromInt(333));
    CHECK(party.pendingReturnCount() == 0);
    REQUIRE(party.launchPending());
    fixture.tick();
    fixture.requireBattle(72);
    fixture.client().update();
    CHECK_FALSE(party.launchPending());
    CHECK(party.pendingReturnCount() == 0);
    CHECK(fixture.client().returnCandidateAttemptsForTest() == 2);
}

TEST_CASE("Party transition runtime: changing session clears a rejected return and its retry state")
{
    TransitionFixture fixture;
    fixture.finishLoading();
    TransitionDispatch::receive(configuredStart());
    auto returned = validReturn();
    returned.set_enter_id(1424);
    TransitionDispatch::receive(returned);
    {
        TownPackageConflict conflict;
        fixture.client().update();
        fixture.screens().update(0);
        REQUIRE(fixture.client().ticketForTest().status() == gameui::NavigationStatus::Rejected);
        fixture.client().update();
        REQUIRE(fixture.returnFailureDialog());
        AppContext::get().gameSession()->party.begin(gameui::PartyPlayerId{1001}, 99);
        fixture.client().update();
        CHECK(fixture.client().ticketForTest().status() == gameui::NavigationStatus::Empty);
        CHECK(fixture.client().session().pendingReturnCount() == 0);
        CHECK_FALSE(fixture.screens().isLeaving(*fixture.screens().getCurrentScreen()));
        fixture.frames(120);
        CHECK_FALSE(fixture.returnFailureDialog());
        CHECK(fixture.client().returnCandidateAttemptsForTest() == 1);
    }
}
#endif

TEST_CASE("Party transition: authoritative fresh return closes a run before a delayed start can launch")
{
    gameui::PartyDungeonLedger ledger;
    const auto start = validStart();
    const auto returned = validReturn();
    REQUIRE(gameui::validDungeonReturn(returned, gameui::PartyPlayerId{1002}));
    // Pre-entry rollback is admitted only after the caller has independently proved
    // TownScreen context and a strictly newer current TownSync enter id.
    REQUIRE(ledger.tryStart(returned.battle_id(), returned.party_dungeon_id(), returned.copy_id()));
    CHECK(ledger.acceptReturn(returned.battle_id(), returned.party_dungeon_id(), returned.copy_id()));
    CHECK_FALSE(ledger.tryStart(start.battle_id(), start.party_dungeon_id(), start.copy_id()));
}

TEST_CASE("Party transition: return wire bounds reject stale-unsafe roster shapes")
{
    auto push = validReturn();
    CHECK(gameui::validDungeonReturn(push, gameui::PartyPlayerId{1001}));
    CHECK_FALSE(gameui::validDungeonReturn(push, gameui::PartyPlayerId{1003}));
    push.set_enter_id(0);
    CHECK_FALSE(gameui::validDungeonReturn(push, gameui::PartyPlayerId{1001}));
    push = validReturn();
    push.mutable_players(1)->set_player_id(1001);
    CHECK_FALSE(gameui::validDungeonReturn(push, gameui::PartyPlayerId{1001}));
    push = validReturn();
    push.mutable_scene()->set_type(PB::Types::Home);
    CHECK_FALSE(gameui::validDungeonReturn(push, gameui::PartyPlayerId{1001}));
}
