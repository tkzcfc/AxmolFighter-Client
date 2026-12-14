#include "doctest/doctest.h"

#include "ui/party/PartyDungeonLedger.h"
#include "ui/party/PartyState.h"
#include "ui/party/PartyWire.h"

#include <net/client_game.pb.h>

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL
#    include "GhostRenderScene.h"
#    include "NetRecoveryTransportTest.h"
#    include "SessionRecoveryTestAccess.h"
#    include "WidgetTestContext.h"
#    include "net/gateway_client.pb.h"
#    include "ui/input/ArtifactLoadoutData.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "net/client_town.pb.h"
#    include "ui/screens/GameScreen.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/conf/tables/MapTables.h"
#    include "ui/core/Screen.h"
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
        (town->*dispatch)(static_cast<std::uint16_t>(Push::Id), push.SerializeAsString());
    }

    static void acknowledge(gameui::PartySessionIdentity identity, const PB::Game::PartyEnterDungeonResp& response,
                            const OpCallback& callback)
    {
        auto dispatch = &TransitionDispatch::onDungeonStartResponse;
        (AppContext::get().partyClient()->*dispatch)(identity, callback, &response, {});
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
        std::string error;
        m_key = gameui::artifactSlotsStorageKey(kCharacter, error).value();
        constexpr std::string_view absent = "missing";
        const auto raw = ax::UserDefault::getInstance()->getStringForKey(m_key.c_str(), absent);
        if (raw.data() != absent.data())
            m_original = std::string(raw);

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

    ~PartyConnection()
    {
        auto* storage = ax::UserDefault::getInstance();
        if (m_original)
            storage->setStringForKey(m_key.c_str(), *m_original);
        else
            storage->deleteValueForKey(m_key.c_str());
        storage->flush();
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
    std::string m_key;
    std::optional<std::string> m_original;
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
        accepted.set_battle_id(start.battle_id());
        accepted.set_party_dungeon_id(start.party_dungeon_id());
        accepted.set_copy_id(start.copy_id());
        bool acknowledged = false;
        TransitionDispatch::acknowledge(fixture.client().session().identity(), accepted,
                                        [&](const auto& result) { acknowledged = result.accepted(); });
        REQUIRE(acknowledged);
        REQUIRE_FALSE(fixture.client().session().dungeonParticipation());
        connection.recover(fixture);
        checkDisconnectedRun(fixture);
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
    const auto start = configuredStart();
    TransitionDispatch::receive(start);
    fixture.finishLoading();
    fixture.client().update();
    REQUIRE(fixture.screens().getCurrentScreen() == fixture.loading());
    CHECK(fixture.client().session().launchPending());
    fixture.screens().update(0);
    auto* launched = fixture.screens().getCurrentScreen();
    REQUIRE(launched != fixture.loading());
    fixture.requireBattle(71);
    PB::Game::PartyEnterDungeonResp response;
    response.set_code(0);
    response.set_battle_id(start.battle_id());
    response.set_party_dungeon_id(start.party_dungeon_id());
    response.set_copy_id(start.copy_id());
    int receipts = 0;
    TransitionDispatch::acknowledge(fixture.client().session().identity(), response, [&](const auto& result) {
        CHECK(result.accepted());
        ++receipts;
    });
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
    auto stale = validReturn();
    stale.set_enter_id(299);
    TransitionDispatch::receive(stale);
    CHECK_FALSE(party.dungeonLedger().started(71));
    CHECK(party.pendingReturnCount() == 0);
    TransitionDispatch::receive(validReturn());
    TransitionDispatch::receive(configuredStart());
    CHECK(party.dungeonLedger().started(71));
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
