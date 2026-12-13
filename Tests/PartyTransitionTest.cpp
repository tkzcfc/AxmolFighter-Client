#include "doctest/doctest.h"

#include "ui/party/PartyDungeonLedger.h"
#include "ui/party/PartyState.h"
#include "ui/party/PartyWire.h"

#include <net/client_game.pb.h>

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL
#    include "WidgetTestContext.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/conf/tables/MapTables.h"
#    include "ui/core/Screen.h"
#    include "ui/party/PartyClient.h"
#    include "ui/screens/TownScreen.h"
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
    push.add_players()->set_player_id(1002);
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
// Only exposes the existing protected typed dispatch; no private-state access.
class TransitionPartyClient final : public gameui::PartyClient
{
public:
    template<class Push>
    void receive(const Push& push)
    {
        std::string bytes;
        REQUIRE(push.SerializeToString(&bytes));
        dispatchPush(static_cast<std::uint16_t>(Push::Id), bytes);
    }
};

// A real Screen enters Loading as soon as it owns a loader. The tests never
// tick ScreenManager, so no asynchronous work or wall-clock waiting is needed.
class TransitionLoadingScreen final : public gameui::Screen
{
protected:
    void onPrepareLoad() override { (void)getResourceLoader(); }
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
        m_context.create();
        m_scene = ax::Scene::create();
        AppContext::get().init(m_scene.get());
        // GRoot clears its singleton on scene exit, so enter even though these
        // tests drive ScreenManager directly instead of running the Director.
        m_scene->onEnter();
        REQUIRE(fairygui::GRoot::getInstance() == fairygui::GRoot::_forceRefInst);
        auto& config = mugen::conf::Config::instance();
        if (!config.loaded())
            REQUIRE(config.load("/mugen/config/config.bin"));
        REQUIRE(config.find<mugen::conf::TownConfig>(41));
        auto* model = AppContext::get().gameSession();
        model->account.playerID = 1001;
        // Class preloading uses default class data; no mutable local loadout is required.
        model->party.begin(gameui::PartyPlayerId{1001}, 99);
        gameui::PartyStateError error;
        REQUIRE(model->party.receiveState(model->party.identity(), activeParty(), error));
        m_client = std::make_unique<TransitionPartyClient>();
        auto* manager = AppContext::get().screenManager();
        m_loading = manager->switchScreen<TransitionLoadingScreen>();
        REQUIRE(m_loading);
        manager->flushPendingScreens();
        REQUIRE(manager->isLoading());
    }

    ~TransitionFixture()
    {
        // Exit while ScreenManager still owns the root and its display tree.
        m_scene->onExit();
        CHECK(fairygui::GRoot::getInstance() == nullptr);
    }

    TransitionPartyClient& client() { return *m_client; }
    gameui::Screen* loading() const { return m_loading; }

private:
    // Scene must outlive AppContext's ScreenManager; destroy it last.
    ax::RefPtr<ax::Scene> m_scene;
    gameui::test::WidgetTestContext m_context;
    std::unique_ptr<TransitionPartyClient> m_client;
    gameui::Screen* m_loading = nullptr;
};
}

TEST_CASE("Party transition runtime: typed start is retained and duplicates do not dispatch during loading")
{
    TransitionFixture fixture;
    auto start = validStart();
    const auto& config = mugen::conf::Config::instance();
    start.set_room_id(config.get<mugen::conf::StageConfig>(config.get<mugen::conf::CopyConfig>(101).stageId).roomId);
    fixture.client().receive(start);
    REQUIRE(fixture.client().session().dungeonLedger().started(start.battle_id()));
    fixture.client().receive(start);
    fixture.client().update();
    CHECK(AppContext::get().screenManager()->getCurrentScreen() == fixture.loading());
    CHECK(AppContext::get().screenManager()->isLoading());
    CHECK_FALSE(fixture.client().takeDungeonReturnBoot(start.battle_id()));

    auto wrong = validReturn();
    wrong.set_copy_id(102);
    fixture.client().receive(wrong);
    CHECK_FALSE(fixture.client().takeDungeonReturnBoot(start.battle_id()));
    fixture.client().receive(validReturn());
    // A matching return belongs to the retained transition, never GameScreen's
    // polling path; loading must neither enter battle nor switch to Town yet.
    CHECK_FALSE(fixture.client().takeDungeonReturnBoot(start.battle_id()));
    fixture.client().update();
    CHECK(AppContext::get().screenManager()->getCurrentScreen() == fixture.loading());
    fixture.client().receive(start);
    CHECK(AppContext::get().screenManager()->getCurrentScreen() == fixture.loading());
}

TEST_CASE("Party transition runtime: retained start dispatches once after loading completes")
{
    TransitionFixture fixture;
    auto start = validStart();
    const auto& config = mugen::conf::Config::instance();
    start.set_room_id(config.get<mugen::conf::StageConfig>(config.get<mugen::conf::CopyConfig>(101).stageId).roomId);
    fixture.client().receive(start);
    auto* manager = AppContext::get().screenManager();
    for (int tick = 0; tick != 8 && manager->isLoading(); ++tick)
        manager->update(1.0f);
    REQUIRE_FALSE(manager->isLoading());

    fixture.client().update();
    auto* launched = manager->getCurrentScreen();
    REQUIRE(launched != fixture.loading());
    fixture.client().receive(start);
    fixture.client().update();
    CHECK(manager->getCurrentScreen() == launched);
}

TEST_CASE("Party transition runtime: unknown rollback outside TownScreen cannot consume a future start")
{
    TransitionFixture fixture;
    fixture.client().receive(validReturn());
    CHECK_FALSE(fixture.client().session().dungeonLedger().started(71));
    CHECK_FALSE(fixture.client().takeDungeonReturnBoot(71));
    CHECK(AppContext::get().screenManager()->getCurrentScreen() == fixture.loading());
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
