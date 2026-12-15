#include "GhostRenderScene.h"
#include "WidgetTestContext.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/MapTables.h"
#include "net/client_game.pb.h"
#include "net/client_town.pb.h"
#include "net/NetAgent.h"
#include "net/NetErr.h"
#include "ui/party/PartyInvitePrompt.h"
#include "ui/screens/DungeonSelectScreen.h"
#include "ui/screens/GameScreen.h"
#include "ui/screens/TownScreen.h"
#include "ui/widgets/common/MessageDialog.h"
#include "fairygui/tween/TweenManager.h"

#include <algorithm>
#include <chrono>
#include <thread>

namespace
{
using namespace gameui;
using namespace fairygui;

class NavigationTown : public TownScreen
{
    class TownDispatch final : public net::NetAgent
    {
    public:
        static constexpr auto dispatch = &TownDispatch::dispatchPush;
    };

public:
    using TownScreen::TownScreen;

    std::vector<uint64_t> enterIds;
    std::function<void(const PB::Game::EnterSceneResp*, std::string_view)> reply;

    void requestEnterScene(const PB::Game::EnterSceneReq& request, decltype(reply) callback) override
    {
        enterIds.push_back(request.enter_id());
        reply = std::move(callback);
    }

    template <class Push>
    void receive(const Push& push)
    {
        std::string bytes;
        REQUIRE(push.SerializeToString(&bytes));
        (networkForTest().*TownDispatch::dispatch)(static_cast<uint16_t>(Push::Id), bytes);
    }
};

class InputFailureTown final : public NavigationTown
{
public:
    using NavigationTown::NavigationTown;

    bool inputAttempted = false;
    int delivered = 0;

    void observeDetach()
    {
        // 使用独立消息，保留 TownSync 注册的四个场景监听。
        networkForTest().listenPush([this](const PB::Game::PartyDungeonReturnPush&) { ++delivered; });
    }

private:
    bool initInput() override
    {
        inputAttempted = true;
        return false;
    }
};

void finishWidgetAnimation(UIWidget& widget, UIState target)
{
    for (int frame = 0; frame < 90 && widget.getState() != target; ++frame)
        TweenManager::update(1.0f / 60.0f);
    REQUIRE(widget.getState() == target);
}

TEST_SUITE("TownNavigation")
{
    TEST_CASE("Town menu arbitration and covered scene callbacks respect the current session")
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("TownNavigation", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        ghost_render_test::SceneScope running;
        gameui::test::WidgetTestContext context;
        context.create();
        auto& app = AppContext::get();
        app.init(director->getRunningScene());
        auto& config = mugen::conf::Config::instance();
        REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
        auto* assets = mugen::AvatarAssetCache::getInstance();
        REQUIRE((assets->isLoaded() || assets->load("/mugen/config/avatar.bin")));
        const auto classes = mugen::character_class::selectableClasses();
        REQUIRE_FALSE(classes.empty());
        auto& model = *app.gameSession();
        model.account.playerID = 1001;
        model.selectedCharacterID = 99;
        model.selectedCharacter.characterID = 99;
        model.selectedCharacter.classID = static_cast<int32_t>(classes.front());
        model.selectedCharacter.level = 1;
        model.party.begin(PartyPlayerId{1001}, 99);

        auto& screens = *app.screenManager();
        SUBCASE("Input failure detaches all town pushes before releasing the sync object")
        {
            TownBootParams boot;
            boot.serverReturn.emplace().enterId = 71;
            const auto entry = screens.switchScreen<InputFailureTown>(boot);
            screens.update(0);
            REQUIRE(entry.committed());
            auto* town = dynamic_cast<InputFailureTown*>(screens.getCurrentScreen());
            REQUIRE(town);
            REQUIRE(town->isLoading());
            const auto deliver = [town](auto push) {
                push.set_enter_id(71);
                town->receive(push);
            };
            town->observeDetach();
            town->receive(PB::Game::PartyDungeonReturnPush{});
            REQUIRE(town->delivered == 1);
            deliver(PB::Town::ScenePlayerLeavePush{});
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (town->isLoading() && std::chrono::steady_clock::now() < deadline)
            {
                director->getScheduler()->update(1.0f / 60);
                screens.update(1.0f / 60);
                REQUIRE(screens.getCurrentScreen() == town);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            REQUIRE(town->inputAttempted);
            REQUIRE_FALSE(town->acceptsNewerServerEnter(72).has_value());
            deliver(PB::Town::ScenePlayerEnterPush{});
            deliver(PB::Town::ScenePlayerLeavePush{});
            deliver(PB::Town::ScenePlayerAppearancePush{});
            deliver(PB::Town::ScenePlayerStatesPush{});
            town->receive(PB::Game::PartyDungeonReturnPush{});
            CHECK(town->delivered == 1);
            const auto leave = screens.switchFrom<Screen>(*town);
            screens.update(0);
            CHECK(leave.committed());
        }

        auto enterTown = [&](TownBootParams boot) {
            const auto entry = screens.switchScreen<NavigationTown>(boot);
            screens.update(0);
            REQUIRE(entry.committed());
            auto* town = dynamic_cast<NavigationTown*>(screens.getCurrentScreen());
            REQUIRE(town);
            REQUIRE(town->isLoading());
            if (boot.serverReturn)
            {
                CHECK_FALSE(town->acceptsNewerServerEnter(71).value_or(true));
                CHECK(town->acceptsNewerServerEnter(72).value_or(false));
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (town->isLoadingCovered() && std::chrono::steady_clock::now() < deadline)
            {
                director->getScheduler()->update(1.0f / 60);
                screens.update(1.0f / 60);
                if (screens.getCurrentScreen() != town)
                    FAIL("Town was replaced before reveal");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            REQUIRE(town->isActive());
            REQUIRE_FALSE(town->isLoadingCovered());
            return town;
        };

        SUBCASE("Dungeon selection covers a pending local entry")
        {
            auto* town = enterTown({});
            REQUIRE(town->enterIds.size() == 1);
            const auto firstReply = town->reply;
            const auto cover = screens.pushFrom<DungeonSelectScreen>(*town, DungeonSelectParams{});
            screens.update(0);
            REQUIRE(cover.committed());
            auto* dungeon = dynamic_cast<DungeonSelectScreen*>(screens.getCurrentScreen());
            REQUIRE(dungeon);
            auto& ui = *app.uiManager();
            const auto before = ui.openSequence();
            firstReply(nullptr, net::NET_ERR_TIMEOUT);
            CHECK(ui.openSequence() == before);
            const auto returnToTown = [&]() {
                const auto back = screens.popFrom(*dungeon);
                screens.update(0);
                REQUIRE(back.committed());
                REQUIRE(screens.getCurrentScreen() == town);
                screens.update(0);
            };
            SUBCASE("Session replacement invalidates the covered timeout")
            {
                model.party.begin(PartyPlayerId{1001}, 99);
                returnToTown();
                CHECK(ui.openSequence() == before);
                CHECK(town->enterIds.size() == 1);
            }
            SUBCASE("Same session returns to a single retry prompt")
            {
                returnToTown();
                auto* dialog = dynamic_cast<MessageDialog*>(ui.getTopRenderedWidget());
                REQUIRE(dialog);
                finishWidgetAnimation(*dialog, UIState::Visible);
                CHECK(ui.openSequence() == before + 1);
                REQUIRE(town->enterIds.size() == 1);
                SUBCASE("Session replacement invalidates an open retry")
                {
                    model.party.begin(PartyPlayerId{1001}, 99);
                    dialog->getChild<GButton>("confirmButton")->dispatchEvent(UIEventType::Click);
                    CHECK(town->enterIds.size() == 1);
                }
                SUBCASE("Confirmation retries with a fresh ID and ignores the previous callback")
                {
                    dialog->getChild<GButton>("confirmButton")->dispatchEvent(UIEventType::Click);
                    REQUIRE(town->enterIds.size() == 2);
                    CHECK(town->enterIds.back() > town->enterIds.front());
                    firstReply(nullptr, net::NET_ERR_TIMEOUT);
                    screens.update(0);
                    CHECK(ui.openSequence() == before + 1);
                }
            }
        }
        auto serverTown = [&]() {
            TownBootParams boot;
            boot.serverReturn.emplace().enterId = 71;
            auto* town = enterTown(boot);
            CHECK_FALSE(town->acceptsNewerServerEnter(71).value_or(true));
            REQUIRE(town->acceptsNewerServerEnter(72).value_or(false));
            return town;
        };

        SUBCASE("Opening, closing and duel focus each consume back without popping")
        {
            auto* town = serverTown();
            town->getChild<GComponent>("mainMenuButton")->dispatchEvent(UIEventType::Click);
            auto* mask = town->getChild<GComponent>("maskLayer");
            REQUIRE(mask->isVisible());
            GComponent* menu = nullptr;
            for (auto* child : town->getContent()->getChildren())
                if (auto* item = child->getPackageItem(); item && item->name == "MainMenu")
                    menu = child->as<GComponent>();
            REQUIRE(menu);
            auto* opening = GTween::getTween(menu, TweenPropType::X);
            REQUIRE(opening);
            app.uiManager()->requestBack();
            REQUIRE(GTween::getTween(menu, TweenPropType::X) == opening);
            opening->kill(true);
            REQUIRE(mask->isTouchable());
            SUBCASE("Party invitation consumes Esc and blocks mask and dungeon clicks")
            {
                const PartyInvitation invitation{95, PartyId{42}, PartyPlayerId{1002}, "Inviter", 2, 100};
                REQUIRE(model.party.receiveInvitation(model.party.identity(), invitation));
                screens.update(0);
                auto* prompt = dynamic_cast<PartyInvitePrompt*>(app.uiManager()->getTopRenderedWidget());
                REQUIRE(prompt);
                mask->dispatchEvent(UIEventType::Click);
                CHECK_FALSE(GTween::isTweening(menu));
                ax::EventKeyboard escape(ax::EventKeyboard::KeyCode::KEY_ESCAPE, true, false);
                director->getEventDispatcher()->dispatchEvent(&escape);
                CHECK(escape.isStopped());
                CHECK(app.uiManager()->getTopRenderedWidget() == prompt);
                CHECK_FALSE(GTween::isTweening(menu));
                auto* dungeon = menu->getChild("dungeonButton");
                REQUIRE(dungeon);
                dungeon->dispatchEvent(UIEventType::Click);
                CHECK_FALSE(GTween::isTweening(menu));
                CHECK(mask->isTouchable());
                CHECK(app.uiManager()->getTopRenderedWidget() == prompt);
            }
            SUBCASE("Duel invitation blocks both back and mask")
            {
                PB::Game::DuelInvitePush invite;
                invite.set_from_player_id(1002);
                town->receive(invite);
                app.uiManager()->requestBack();
                mask->dispatchEvent(UIEventType::Click);
                CHECK(mask->isTouchable());
                CHECK_FALSE(GTween::isTweening(menu));
            }
            SUBCASE("Repeated back does not restart closing")
            {
                app.uiManager()->requestBack();
                auto* closing = GTween::getTween(menu, TweenPropType::X);
                REQUIRE(closing);
                app.uiManager()->requestBack();
                REQUIRE(GTween::getTween(menu, TweenPropType::X) == closing);
                closing->kill(true);
                CHECK_FALSE(mask->isVisible());
                CHECK_FALSE(mask->isTouchable());
            }
            CHECK_FALSE(screens.isLeaving(*town));
        }

        SUBCASE("Duel entry is independent of the visible page")
        {
            auto* town = serverTown();
            const auto cover = screens.pushFrom<Screen>(*town);
            screens.update(0);
            REQUIRE(cover.committed());
            auto* top = screens.getCurrentScreen();
            REQUIRE(top != town);
            const auto& rooms = config.table<mugen::conf::RoomConfig>();
            auto room = std::find_if(rooms.begin(), rooms.end(), [](const auto& row) {
                return row.id > 0 && !row.mapKey.empty();
            });
            REQUIRE(room != rooms.end());
            PB::Game::DuelStartPush push;
            push.set_room_id(room->id);
            push.set_battle_id(101);
            push.set_opponent_player_id(1002);
            push.add_class_ids(model.selectedCharacter.classID);
            push.add_class_ids(model.selectedCharacter.classID);
            town->receive(push);
            town->receive(push);
            REQUIRE(screens.getCurrentScreen() == top);
            SUBCASE("New session with the same IDs invalidates the pending entry")
            {
                model.party.begin(PartyPlayerId{1001}, 99);
                screens.update(0);
                REQUIRE(screens.getCurrentScreen() == top);
                town->receive(push);
                screens.update(0);
                CHECK(screens.getCurrentScreen() == top);
            }
            SUBCASE("Valid entry wins over a page return")
            {
                const auto back = screens.popFrom(*top);
                screens.update(0);
                CHECK_FALSE(back.committed());
                CHECK(dynamic_cast<GameScreen*>(screens.getCurrentScreen()) != nullptr);
            }
        }
    }
}
}  // namespace
