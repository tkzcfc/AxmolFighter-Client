#include "doctest/doctest.h"
#include "mugen/core/StdC.h"

#if defined(RUNTIME_IN_AXMOL) && _AX_TESTS
#    include "ArtifactCacheGuard.h"
#    include "GhostRenderScene.h"
#    include "NetRecoveryTransportTest.h"
#    include "SessionRecoveryTestAccess.h"
#    include "WidgetTestContext.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "net/client_game.pb.h"
#    include "net/gateway_client.pb.h"
#    include "ui/battle/LocalRoleUtils.h"
#    include "ui/progress/ArtifactSave.h"
#    include "ui/screens/GameScreen.h"
#    include "ui/screens/LoginScreen.h"
#    include "ui/screens/TownScreen.h"
#    include "ui/widgets/common/MessageDialog.h"
#    include "ui/widgets/pet/PetLocalState.h"
#    include "ui/widgets/skill/SkillLocalState.h"
#    include "ui/widgets/weapon/WeaponLocalState.h"
#    include <optional>

namespace
{
using Access = SessionRecoveryTestAccess;
using Wire = net::NetRecoveryTransportTest;
using Event = net::YasioClient::Event;
using Priority = gameui::NavigationPriority;
constexpr int64_t kCharacter = 91000002001LL;
constexpr int64_t kOtherCharacter = 91000002002LL;
constexpr auto kAccount = "recovery-test";
using SaveState = gameui::ArtifactSave::State;
const mugen::sim::ArtifactSlotSetup kSlot{141002, 1, 1};

PB::Game::ArtifactSlotSyncResp artifactReply()
{
    PB::Game::ArtifactSlotSyncResp reply;
    reply.set_character_id(kCharacter);
    auto* slot = reply.add_confirmed_slots();
    slot->set_slot(1);
    slot->set_armament_id(kSlot.armamentId);
    slot->set_occupation(kSlot.occupation);
    slot->set_star(kSlot.star);
    return reply;
}

void checkArtifact(const std::vector<mugen::sim::ArtifactSlotSetup>& slots,
                   const mugen::sim::ArtifactSlotSetup& expected = kSlot)
{
    REQUIRE(slots.size() == 1);
    CHECK(slots.front().armamentId == expected.armamentId);
    CHECK(slots.front().occupation == expected.occupation);
    CHECK(slots.front().star == expected.star);
}

PB::Game::LoginResp loginReply()
{
    PB::Game::LoginResp reply;
    reply.set_player_id(1001);
    reply.set_nickname("Test");
    reply.mutable_account_info()->set_player_id(1001);
    reply.mutable_account_info()->set_account(kAccount);
    reply.mutable_account_info()->set_nickname("Test");
    reply.mutable_server_config()->set_max_character_count(4);
    return reply;
}

PB::Game::SelectCharacterResp selection(int count = 3)
{
    PB::Game::SelectCharacterResp reply;
    auto* character = reply.mutable_character();
    character->set_character_id(kCharacter);
    character->set_name("Test");
    character->set_class_id(1);
    character->set_profession_id(11);
    character->set_level(60);
    auto* item = reply.mutable_inventory()->add_items();
    item->set_id(17);
    item->set_config_id(31);
    item->set_count(count);
    return reply;
}

PB::Game::SelectCharacterResp duelSelection()
{
    auto reply = selection(8);
    auto* duel = reply.mutable_rejoin();
    duel->set_battle_id(701);
    duel->set_room_id(2010101);
    duel->add_class_ids(2);
    duel->add_class_ids(1);
    return reply;
}

// 直接登记同名包，让生产包管理器拒绝接管；作用域结束后重试可正常加载。
class TownPackageConflict final
{
public:
    TownPackageConflict()
    {
        REQUIRE_FALSE(fairygui::UIPackage::getByName("Screen_Town"));
        REQUIRE(fairygui::UIPackage::addPackage(m_path));
    }
    ~TownPackageConflict() { fairygui::UIPackage::removePackage(m_path); }

private:
    const std::string m_path = "UI/Screen_Town/Screen_Town";
};

class RecoveryFixture
{
public:
    RecoveryFixture()
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("SessionRecovery", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        m_running.emplace();
        m_context.create();
        m_scene = ax::Scene::create();
        app().init(m_scene.get());
        m_scene->onEnter();
        auto& config = mugen::conf::Config::instance();
        REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
        auto* assets = mugen::AvatarAssetCache::getInstance();
        REQUIRE((assets->isLoaded() || assets->load("/mugen/config/avatar.bin")));
        app().connectToServer("localhost", 17000);
    }

    ~RecoveryFixture() { m_scene->onExit(); }

    AppContext& app() { return AppContext::get(); }
    net::NetClient& client() { return *app().netClient(); }
    game::model::GameSessionModel& model() { return *app().gameSession(); }
    int32_t serial() { return Wire::lastSerial(client()); }

    void connectGateway(bool writeSucceeded = true)
    {
        Wire::begin(client(), ++m_connection, [this](bool success, auto) {
            REQUIRE(success);
            Access::connected(app());
        });
        Wire::event(client(), m_connection, Event::ConnectSuccess);
        REQUIRE_FALSE(app().gatewayAuthenticated());
        REQUIRE(serial() == 1);
        if (writeSucceeded)
            acceptWrite();
    }

    void status(int32_t id, bool online, int instance = 1)
    {
        PB::GatewayClient::ServerStatusPush push;
        auto* service = push.add_services();
        service->set_service_id(0);
        service->set_instance_id(instance);
        service->set_online(online);
        Wire::receive(client(), m_connection, id, push.SerializeAsString(), net::CMD_GATEWAY_MESSAGE,
                      static_cast<uint16_t>(PB::GatewayClient::ServerStatusPush::Id));
    }

    void authenticate()
    {
        connectGateway();
        status(1, true);
        REQUIRE(app().gatewayAuthenticated());
    }

    void disconnect() { Wire::event(client(), m_connection, Event::Disconnect); }

    void acceptWrite()
    {
        REQUIRE(Wire::pending(client(), serial()));
        Wire::sent(client(), serial());
    }

    template <class Message>
    void deliver(int32_t id, const Message& message)
    {
        Wire::receive(client(), m_connection, id, message.SerializeAsString(), net::CMD_BUSINESS,
                      static_cast<uint16_t>(Message::Id));
    }

    template <class Message>
    void reply(const Message& message)
    {
        acceptWrite();
        deliver(serial(), message);
    }

    bool login() { return app().login(kAccount, "fixture-pass", completion()); }
    bool select(int64_t id = kCharacter) { return app().selectCharacter(id, completion()); }

    void queueArtifactSave(std::function<void()> cancelled)
    {
        auto& save = *app().artifactSave();
        const auto before = serial();
        save.submit({kSlot});
        REQUIRE(serial() == before + 1);
        acceptWrite();
        save.submit({}, [cancelled = std::move(cancelled)](bool ok, std::string_view error) {
            CHECK_FALSE(ok);
            CHECK_FALSE(error.empty());
            cancelled();
        });
        REQUIRE(serial() == before + 1);
        REQUIRE(save.saving());
        REQUIRE(save.pending().has_value());
    }

    gameui::MessageDialog* topDialog()
    {
        return dynamic_cast<gameui::MessageDialog*>(app().uiManager()->getTopRenderedWidget());
    }

    void checkLoginReset()
    {
        const auto ticket = Access::ticket(app());
        REQUIRE(ticket.pending());
        const auto epoch = Access::connectionEpoch(app());
        app().update(0);
        REQUIRE(ticket.committed());
        auto* loginScreen = dynamic_cast<gameui::LoginScreen*>(app().screenManager()->getCurrentScreen());
        REQUIRE(loginScreen);
        for (int i = 0; i < 6; ++i)
        {
            app().update(3.0f);
            CHECK(Access::connectionEpoch(app()) == epoch);
            CHECK_FALSE(topDialog());
            CHECK_FALSE(app().uiManager()->backBlocked());
            CHECK(app().screenManager()->getCurrentScreen() == loginScreen);
            CHECK_FALSE(Access::ticket(app()).pending());
        }
        CHECK_FALSE(Access::hasCredentials(app()));
        checkCleared();
    }

    void loggedIn()
    {
        authenticate();
        REQUIRE(login());
        reply(loginReply());
        REQUIRE(m_results.size() == 1);
        REQUIRE(m_results.front().empty());
        REQUIRE(model().account.playerID == 1001);
        REQUIRE(model().account.account == kAccount);
        REQUIRE(Access::confirmed(app()) == 0);
    }

    int32_t selectWithPendingSeeds()
    {
        loggedIn();
        REQUIRE(select());
        const auto selectionRequest = serial();
        reply(selection());
        REQUIRE(m_results.size() == 2);
        REQUIRE(m_results.back().empty());
        checkSelection(3);
        REQUIRE(serial() == selectionRequest + 3);
        REQUIRE(app().weaponLocalState()->saving());
        REQUIRE(app().skillLocalState()->saving());
        REQUIRE(app().petLocalState()->saving());
        for (auto id = selectionRequest + 1; id <= selectionRequest + 3; ++id)
        {
            REQUIRE(Wire::pending(client(), id));
            Wire::sent(client(), id);
        }
        return selectionRequest + 1;
    }

    template <class Response, class Save>
    void confirmSeed(int32_t id, Save& save)
    {
        REQUIRE(Wire::pending(client(), id));
        Response response;
        response.set_code(0);
        response.set_message("accepted");
        deliver(id, response);
        REQUIRE_FALSE(Wire::pending(client(), id));
        REQUIRE_FALSE(save.saving());
        REQUIRE_FALSE(save.resultUnknown());
        REQUIRE_FALSE(save.hasConflict());
    }

    void selected()
    {
        const auto first = selectWithPendingSeeds();
        confirmSeed<PB::Game::ArmamentSyncResp>(first, *app().weaponLocalState());
        confirmSeed<PB::Game::SkillSlotsSyncResp>(first + 1, *app().skillLocalState());
        confirmSeed<PB::Game::PetSyncResp>(first + 2, *app().petLocalState());
        REQUIRE(serial() == first + 2);
    }

    gameui::NavigationTicket reconnectWith(const PB::Game::SelectCharacterResp& response)
    {
        const auto previous = model().party.identity();
        disconnect();
        checkCleared();
        CHECK_FALSE(model().party.matches(previous));
        REQUIRE(Access::confirmed(app()) == kCharacter);
        const auto epoch = Access::connectionEpoch(app());
        app().update(3.0f);
        REQUIRE(Access::connectionEpoch(app()) == epoch + 1);
        authenticate();
        REQUIRE(serial() == 2);
        reply(loginReply());
        REQUIRE(serial() == 3);
        REQUIRE_FALSE(Access::ticket(app()).pending());
        reply(response);
        checkSelection(8);
        CHECK(model().party.identity().generation > previous.generation);
        CHECK_FALSE(model().party.matches(previous));
        const auto ticket = Access::ticket(app());
        REQUIRE(ticket.pending());
        return ticket;
    }

    void checkSelection(int count)
    {
        REQUIRE(model().selectedCharacterID == kCharacter);
        CHECK(model().selectedCharacter.characterID == kCharacter);
        CHECK(Access::confirmed(app()) == kCharacter);
        CHECK(model().party.identity().characterId == kCharacter);
        CHECK(model().party.identity().playerId == gameui::PartyPlayerId{1001});
        REQUIRE(model().selectedInventory.items.size() == 1);
        CHECK(model().selectedInventory.items.front().count == count);
        CHECK(app().skillLocalState()->professionId() == 11);
    }

    void checkCleared()
    {
        CHECK_FALSE(model().account.isLoggedIn());
        CHECK(model().selectedCharacterID == 0);
        CHECK(model().selectedCharacter.characterID == 0);
        CHECK(model().selectedInventory.items.empty());
        CHECK(model().party.identity().characterId == 0);
    }

protected:
    std::vector<std::string> m_results;
    gameui::test::ArtifactCacheGuard m_cache{kCharacter};

private:
    AppContext::SessionCompletion completion()
    {
        return [this](std::string error) { m_results.push_back(std::move(error)); };
    }

    int m_connection = 0;
    gameui::test::ArtifactCacheGuard m_otherCache{kOtherCharacter};
    std::optional<ghost_render_test::SceneScope> m_running;
    ax::RefPtr<ax::Scene> m_scene;
    gameui::test::WidgetTestContext m_context;
};

TEST_SUITE("SessionRecovery")
{
    TEST_CASE_FIXTURE(RecoveryFixture, "only the full gateway reply opens login and ten taps send one request per step")
    {
        connectGateway();
        status(0, true, 2);
        CHECK_FALSE(app().gatewayAuthenticated());
        CHECK_FALSE(login());
        CHECK_FALSE(select());
        CHECK(serial() == 1);
        status(1, true);
        REQUIRE(app().gatewayAuthenticated());
        CHECK_FALSE(client().isInstanceOnline(0, 2));
        CHECK_FALSE(select());
        for (int i = 0; i < 10; ++i)
            CHECK(login() == (i == 0));
        REQUIRE(serial() == 2);
        CHECK(m_results.empty());
        reply(loginReply());
        REQUIRE(m_results.size() == 1);
        REQUIRE(m_results.front().empty());
        for (int i = 0; i < 10; ++i)
            CHECK(select() == (i == 0));
        REQUIRE(serial() == 3);
        CHECK(model().selectedCharacterID == 0);
        CHECK(Access::confirmed(app()) == 0);
        reply(selection());
        const auto epoch = model().party.identity();
        const auto writes = serial();
        deliver(3, selection(99));
        REQUIRE(m_results.size() == 2);
        CHECK(m_results.back().empty());
        checkSelection(3);
        CHECK(model().party.matches(epoch));
        CHECK(serial() == writes);
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "failed login completes once and permits a new attempt")
    {
        authenticate();
        REQUIRE(login());
        SUBCASE("failed write") { Wire::tick(client()); }
        SUBCASE("timeout")
        {
            acceptWrite();
            Wire::tick(client(), 11);
        }
        SUBCASE("server rejection")
        {
            auto rejected = loginReply();
            rejected.set_code(1);
            rejected.set_message("private diagnostic");
            reply(rejected);
        }
        deliver(2, loginReply());
        REQUIRE(m_results.size() == 1);
        CHECK_FALSE(m_results.front().empty());
        CHECK(m_results.front().find("private diagnostic") == std::string::npos);
        CHECK_FALSE(Access::hasCredentials(app()));
        checkCleared();
        REQUIRE(login());
        reply(loginReply());
        REQUIRE(m_results.size() == 2);
        CHECK(m_results.back().empty());
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "disconnect during login prevents old success from claiming the replacement login")
    {
        authenticate();
        REQUIRE(login());
        acceptWrite();
        const auto old = Wire::snapshot(client(), serial());
        disconnect();
        REQUIRE(m_results.size() == 1);
        CHECK_FALSE(m_results.front().empty());
        CHECK_FALSE(Access::hasCredentials(app()));
        authenticate();
        REQUIRE(serial() == 1);
        REQUIRE(login());
        old(true, static_cast<uint16_t>(PB::Game::LoginResp::Id), loginReply().SerializeAsString());
        CHECK(m_results.size() == 1);
        checkCleared();
        reply(loginReply());
        REQUIRE(m_results.size() == 2);
        CHECK(m_results.back().empty());
        CHECK(model().account.playerID == 1001);
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "cancelled selection cannot complete an identical replacement")
    {
        loggedIn();
        REQUIRE(select());
        acceptWrite();
        const auto old = serial();
        const auto extracted = Wire::snapshot(client(), old);
        app().cancelSessionRequest();
        REQUIRE(select());
        deliver(old, selection(99));
        extracted(true, static_cast<uint16_t>(PB::Game::SelectCharacterResp::Id), selection(99).SerializeAsString());
        CHECK(m_results.size() == 1);
        CHECK(model().selectedCharacterID == 0);
        CHECK(model().selectedInventory.items.empty());
        CHECK(Access::confirmed(app()) == 0);
        reply(selection());
        REQUIRE(m_results.size() == 2);
        checkSelection(3);
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "malformed selection leaves no recovery identity or entry ticket")
    {
        loggedIn();
        REQUIRE(select());
        auto invalid = selection();
        invalid.mutable_character()->set_character_id(kCharacter + 1);
        reply(invalid);
        REQUIRE(m_results.size() == 2);
        CHECK_FALSE(m_results.back().empty());
        CHECK(model().selectedCharacterID == 0);
        CHECK(Access::confirmed(app()) == 0);
        app().enterSelectedCharacter();
        CHECK_FALSE(Access::ticket(app()).pending());
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "session and same-class setups use only confirmed skill slots")
    {
        loggedIn();
        REQUIRE(select());
        auto selectedCharacter = selection();
        // 两个技能都不同于第一栏的职业默认值，防止回退默认装配掩盖确认值丢失。
        constexpr mugen::conf::HotbarSlotId slot{1};
        constexpr int32_t original = 10060;
        constexpr int32_t edited = 10070;
        const auto& slots = mugen::conf::Config::instance().table<mugen::conf::HotbarSlotConfig>();
        for (const auto& row : slots)
        {
            auto* binding = selectedCharacter.mutable_character()->add_skill_slots();
            binding->set_slot(static_cast<int32_t>(row.id));
            binding->set_leaf_id(row.id == slot ? original : 0);
        }
        // 只让本次技能编辑进入超时，重选时也不需要补种其他进度。
        gameui::WeaponLocalState weapons;
        weapons.ensureUnlockedForOccupation(selectedCharacter.character().class_id());
        const auto armaments = weapons.listForOccupation(selectedCharacter.character().class_id());
        REQUIRE_FALSE(armaments.empty());
        auto* armament = selectedCharacter.mutable_character()->add_armaments();
        armament->set_config_id(armaments.front().configId);
        armament->set_level(1);
        gameui::PetLocalState pets;
        pets.ensureUnlocked();
        const auto companions = pets.list();
        REQUIRE_FALSE(companions.empty());
        auto* pet = selectedCharacter.mutable_character()->add_pets();
        pet->set_config_id(companions.front().configId);
        pet->set_level(1);
        reply(selectedCharacter);
        checkSelection(3);

        auto& skills = *app().skillLocalState();
        auto checkSetups = [&](int32_t expected) {
            const auto session = gameui::resolveSessionPlayerSetup();
            const auto sameClass = gameui::resolveClassPlayerSetup(model().selectedCharacter.classID);
            REQUIRE(session.has_value());
            REQUIRE(sameClass.has_value());
            REQUIRE_FALSE(session->hotbarLeafIds.empty());
            REQUIRE_FALSE(sameClass->hotbarLeafIds.empty());
            CHECK(static_cast<int32_t>(session->hotbarLeafIds.front()) == expected);
            CHECK(static_cast<int32_t>(sameClass->hotbarLeafIds.front()) == expected);
        };
        REQUIRE(skills.leafInSlot(slot) == original);
        checkSetups(original);

        const auto before = serial();
        skills.assignSlot(slot, edited);
        REQUIRE(serial() == before + 1);
        const auto request = serial();
        acceptWrite();
        REQUIRE(skills.saving());
        REQUIRE(skills.leafInSlot(slot) == edited);
        checkSetups(original);

        PB::Game::SkillSlotsSyncResp success;
        success.set_code(0);
        success.set_message("accepted");
        SUBCASE("1505 success publishes the edited skill")
        {
            deliver(request, success);
            CHECK_FALSE(skills.saving());
            CHECK_FALSE(skills.resultUnknown());
            CHECK(skills.leafInSlot(slot) == edited);
            checkSetups(edited);
        }
        SUBCASE("timeout and late success leave the draft visible only in the panel")
        {
            Wire::tick(client(), 11.0f);
            REQUIRE_FALSE(Wire::pending(client(), request));
            CHECK_FALSE(skills.saving());
            REQUIRE(skills.resultUnknown());
            CHECK(skills.leafInSlot(slot) == edited);
            checkSetups(original);
            deliver(request, success);
            CHECK(skills.resultUnknown());
            CHECK(skills.leafInSlot(slot) == edited);
            checkSetups(original);

            const auto identity = model().party.identity();
            auto reselect = [&](const PB::Game::SelectCharacterResp& response) {
                const auto beforeSelection = serial();
                const auto completions = m_results.size();
                REQUIRE(select(kCharacter));
                REQUIRE(serial() == beforeSelection + 1);
                reply(response);
                REQUIRE(m_results.size() == completions + 1);
                CHECK(serial() == beforeSelection + 1);
                CHECK_FALSE(skills.saving());
            };
            auto authority = selectedCharacter;
            authority.mutable_inventory()->mutable_items(0)->set_count(8);
            auto* bindings = authority.mutable_character()->mutable_skill_slots();
            REQUIRE(bindings->size() >= 2);
            REQUIRE(bindings->Get(0).slot() == static_cast<int32_t>(slot));
            bindings->Mutable(0)->set_leaf_id(edited);

            auto rejectThenReconcile = [&](const PB::Game::SelectCharacterResp& invalid) {
                reselect(invalid);
                CHECK_FALSE(m_results.back().empty());
                CHECK(model().party.matches(identity));
                checkSelection(3);
                CHECK(skills.resultUnknown());
                CHECK_FALSE(skills.hasConflict());
                CHECK(skills.leafInSlot(slot) == edited);
                checkSetups(original);
                const auto& confirmed = skills.confirmedSlots();
                CHECK(confirmed.size() == slots.size());
                for (const auto& binding : confirmed)
                    CHECK(binding.leafId == (binding.slot == static_cast<int32_t>(slot) ? original : 0));
                CHECK(serial() == request + 1);

                reselect(authority);
                REQUIRE(m_results.back().empty());
                CHECK_FALSE(model().party.matches(identity));
                checkSelection(8);
                CHECK_FALSE(skills.resultUnknown());
                CHECK_FALSE(skills.hasConflict());
                CHECK(skills.leafInSlot(slot) == edited);
                checkSetups(edited);
                CHECK(serial() == request + 2);
            };
            SUBCASE("same-character reselect rejects incomplete nonempty skill slots")
            {
                auto invalid = authority;
                invalid.mutable_character()->mutable_skill_slots()->RemoveLast();
                rejectThenReconcile(invalid);
            }
            SUBCASE("same-character reselect rejects a duplicate skill slot")
            {
                auto invalid = authority;
                invalid.mutable_character()->mutable_skill_slots(1)->set_slot(static_cast<int32_t>(slot));
                rejectThenReconcile(invalid);
            }
            SUBCASE("same-character reselect rejects a skill outside the profession")
            {
                auto invalid = authority;
                invalid.mutable_character()->mutable_skill_slots(0)->set_leaf_id(20050);
                rejectThenReconcile(invalid);
            }
            SUBCASE("empty authority keeps the unknown edit as a conflict without reseeding")
            {
                authority.mutable_character()->clear_skill_slots();
                reselect(authority);
                REQUIRE(m_results.back().empty());
                CHECK_FALSE(model().party.matches(identity));
                checkSelection(8);
                CHECK_FALSE(skills.resultUnknown());
                CHECK(skills.hasConflict());
                CHECK(skills.leafInSlot(slot) == edited);
                checkSetups(10050);
                CHECK(serial() == request + 1);
            }
        }
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "artifact write failure and sent timeout have distinct outcomes")
    {
        selected();
        auto& save = *app().artifactSave();
        const auto before = serial();
        int completions = 0;
        save.submit({kSlot}, [&](bool ok, std::string_view error) {
            ++completions;
            CHECK_FALSE(ok);
            CHECK_FALSE(error.empty());
        });
        const auto request = serial();
        REQUIRE(request == before + 1);
        REQUIRE(Wire::pending(client(), request));
        REQUIRE(save.state() == SaveState::Saving);
        SaveState expected = SaveState::NotSent;
        SUBCASE("write never reached transport") { Wire::tick(client()); }
        SUBCASE("sent request timed out")
        {
            expected = SaveState::Unknown;
            acceptWrite();
            Wire::tick(client(), 11);
        }
        REQUIRE_FALSE(Wire::pending(client(), request));
        REQUIRE(completions == 1);
        CHECK_FALSE(save.saving());
        CHECK(save.state() == expected);
        checkArtifact(save.draft());
        deliver(request, artifactReply());
        CHECK(completions == 1);
        CHECK(save.state() == expected);
        CHECK(serial() == request);
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "manual character change waits for each initial progress seed")
    {
        const auto first = selectWithPendingSeeds();
        auto& weapons = *app().weaponLocalState();
        auto& skills = *app().skillLocalState();
        auto& pets = *app().petLocalState();
        auto checkBlocked = [&] {
            REQUIRE(select(kOtherCharacter));
            REQUIRE(m_results.size() == 3);
            CHECK_FALSE(m_results.back().empty());
            REQUIRE(serial() == first + 2);
            checkSelection(3);
        };
        SUBCASE("armament")
        {
            confirmSeed<PB::Game::SkillSlotsSyncResp>(first + 1, skills);
            confirmSeed<PB::Game::PetSyncResp>(first + 2, pets);
            REQUIRE(weapons.saving());
            checkBlocked();
            confirmSeed<PB::Game::ArmamentSyncResp>(first, weapons);
        }
        SUBCASE("skill slots")
        {
            confirmSeed<PB::Game::ArmamentSyncResp>(first, weapons);
            confirmSeed<PB::Game::PetSyncResp>(first + 2, pets);
            REQUIRE(skills.saving());
            checkBlocked();
            confirmSeed<PB::Game::SkillSlotsSyncResp>(first + 1, skills);
        }
        SUBCASE("pet")
        {
            confirmSeed<PB::Game::ArmamentSyncResp>(first, weapons);
            confirmSeed<PB::Game::SkillSlotsSyncResp>(first + 1, skills);
            REQUIRE(pets.saving());
            checkBlocked();
            confirmSeed<PB::Game::PetSyncResp>(first + 2, pets);
        }
        REQUIRE(select(kOtherCharacter));
        REQUIRE(serial() == first + 3);
        auto next = selection(8);
        next.mutable_character()->set_character_id(kOtherCharacter);
        reply(next);
        REQUIRE(m_results.size() == 4);
        CHECK(m_results.back().empty());
        CHECK(Access::confirmed(app()) == kOtherCharacter);
        CHECK(serial() == first + 6);
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "manual character change waits for artifact save")
    {
        selected();
        auto& save = *app().artifactSave();
        save.submit({kSlot});
        REQUIRE(save.saving());
        acceptWrite();
        const auto request = serial();
        REQUIRE(select(kOtherCharacter));
        REQUIRE(m_results.size() == 3);
        CHECK_FALSE(m_results.back().empty());
        CHECK(serial() == request);
        checkSelection(3);
        deliver(request, artifactReply());
        REQUIRE(save.state() == SaveState::Ready);
        REQUIRE(select(kOtherCharacter));
        auto next = selection(8);
        next.mutable_character()->set_character_id(kOtherCharacter);
        reply(next);
        REQUIRE(m_results.size() == 4);
        CHECK(m_results.back().empty());
        CHECK(Access::confirmed(app()) == kOtherCharacter);
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "automatic reselect keeps the latest conflicting artifact draft until logout")
    {
        selected();
        auto& save = *app().artifactSave();
        save.submit({kSlot});
        acceptWrite();
        const auto request = serial();
        const auto old = Wire::snapshot(client(), request);
        auto latest = kSlot;
        latest.star = 2;
        save.submit({latest});
        REQUIRE(serial() == request);
        checkArtifact(save.draft(), latest);
        SUBCASE("disconnect with a sent request and a queued edit") { REQUIRE(save.saving()); }
        SUBCASE("sent request timed out before disconnect")
        {
            Wire::tick(client(), 11);
            REQUIRE(save.state() == SaveState::Unknown);
            REQUIRE_FALSE(save.saving());
            checkArtifact(save.draft(), latest);
            CHECK(serial() == request);
        }

        auto authority = kSlot;
        authority.star = 3;
        auto response = selection(8);
        auto* slot = response.mutable_character()->add_artifact_slots();
        slot->set_slot(1);
        slot->set_armament_id(authority.armamentId);
        slot->set_occupation(authority.occupation);
        slot->set_star(authority.star);
        const auto entry = reconnectWith(response);
        // 网关、登录、选角各一次，另有武装、技能、宠物补种，不应补发神器草稿。
        REQUIRE(serial() == 6);
        REQUIRE(save.state() == SaveState::Conflict);
        old(true, static_cast<uint16_t>(PB::Game::ArtifactSlotSyncResp::Id), artifactReply().SerializeAsString());
        CHECK(save.state() == SaveState::Conflict);
        CHECK_FALSE(save.saving());
        CHECK_FALSE(save.pending().has_value());
        checkArtifact(save.draft(), latest);
        REQUIRE(save.confirmed().has_value());
        checkArtifact(*save.confirmed(), authority);
        const auto setup = gameui::resolveSessionPlayerSetup();
        REQUIRE(setup.has_value());
        checkArtifact(setup->artifactSlots, authority);
        CHECK(serial() == 6);
        REQUIRE(entry.pending());

        app().returnToLogin();
        checkLoginReset();
        CHECK(save.draft().empty());
        CHECK_FALSE(save.confirmed().has_value());
        CHECK_FALSE(save.pending().has_value());
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "confirmed artifacts enter battle despite cache failure and retry stays local")
    {
        selected();
        auto& save = *app().artifactSave();
        REQUIRE_FALSE(save.cacheDirty());
        m_cache.blockWrite();
        const auto before = serial();
        save.submit({kSlot});
        REQUIRE(serial() == before + 1);
        reply(artifactReply());
        REQUIRE(save.state() == SaveState::Ready);
        REQUIRE(save.cacheDirty());
        REQUIRE(save.confirmed().has_value());
        checkArtifact(*save.confirmed());
        REQUIRE_FALSE(gameui::loadArtifactSlotsForCharacter(kCharacter).has_value());
        const auto setup = gameui::resolveSessionPlayerSetup();
        REQUIRE(setup.has_value());
        checkArtifact(setup->artifactSlots);
        CHECK_FALSE(save.retryCache());
        CHECK(save.cacheDirty());
        m_cache.unblockWrite();
        REQUIRE(save.retryCache());
        CHECK_FALSE(save.cacheDirty());
        CHECK(serial() == before + 1);
        const auto stored = gameui::loadArtifactSlotsForCharacter(kCharacter);
        REQUIRE(stored.has_value());
        checkArtifact(*stored);
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "nested selection success during artifact cancellation publishes and seeds only once")
    {
        selected();
        const auto previous = model().party.identity();
        Wire::captureSeeds(client());
        auto next = selection(8);
        next.mutable_character()->set_character_id(kOtherCharacter);
        // 选角先发出，响应到达前旧角色又提交了保存。换代时仍要同步结清旧回调。
        REQUIRE(select(kOtherCharacter));
        acceptWrite();
        const auto request = serial();
        const auto extracted = Wire::snapshot(client(), request);
        int cancellations = 0;
        queueArtifactSave([&] {
            ++cancellations;
            REQUIRE(model().selectedCharacterID == kOtherCharacter);
            REQUIRE(static_cast<bool>(extracted));
            extracted(true, static_cast<uint16_t>(PB::Game::SelectCharacterResp::Id), next.SerializeAsString());
            CHECK(m_results.size() == 2);
        });
        const auto beforeSeeds = serial();
        deliver(request, next);
        REQUIRE(cancellations == 1);
        REQUIRE(m_results.size() == 3);
        CHECK(m_results.back().empty());
        CHECK(model().party.identity().generation == previous.generation + 1);
        CHECK(Access::confirmed(app()) == kOtherCharacter);
        CHECK(app().skillLocalState()->characterId() == kOtherCharacter);
        REQUIRE(model().selectedInventory.items.size() == 1);
        CHECK(model().selectedInventory.items.front().count == 8);
        // 空武装、技能、宠物各补种一次，旧角色在途写入不计入本次增量。
        REQUIRE(serial() == beforeSeeds + 3);
        CHECK(Wire::armamentSeeds(client()).size() == 1);
        CHECK(Wire::petSeeds(client()).size() == 1);
        for (int offset = 1; offset <= 3; ++offset)
            CHECK(Wire::pending(client(), beforeSeeds + offset));
        CHECK_FALSE(Access::ticket(app()).pending());
        app().enterSelectedCharacter();
        const auto entry = Access::ticket(app());
        REQUIRE(entry.pending());
        app().enterSelectedCharacter();
        CHECK(Access::ticket(app()).id() == entry.id());
        app().update(0);
        REQUIRE(entry.committed());
        CHECK(dynamic_cast<gameui::TownScreen*>(app().screenManager()->getCurrentScreen()));
        app().enterSelectedCharacter();
        CHECK_FALSE(Access::ticket(app()).pending());
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "artifact cancellation during selection can supersede the outer commit")
    {
        selected();
        bool destroy = false;
        SUBCASE("return to login") {}
        SUBCASE("destroy context") { destroy = true; }
        REQUIRE(select(kOtherCharacter));
        acceptWrite();
        const auto request = serial();
        const auto old = Wire::snapshot(client(), request);
        int cancellations = 0;
        queueArtifactSave([&] {
            ++cancellations;
            if (destroy)
                AppContext::destroy();
            else
                app().returnToLogin();
        });
        const auto beforeSeeds = serial();
        auto next = selection(8);
        next.mutable_character()->set_character_id(kOtherCharacter);
        deliver(request, next);
        REQUIRE(cancellations == 1);
        REQUIRE(AppContext::exists() == !destroy);
        old(true, static_cast<uint16_t>(PB::Game::SelectCharacterResp::Id), next.SerializeAsString());
        CHECK(m_results.size() == 2);
        if (!destroy)
        {
            CHECK(serial() == beforeSeeds);
            app().enterSelectedCharacter();
            checkLoginReset();
        }
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "synchronous artifact cancellation cannot restart or duplicate a login reset")
    {
        selected();
        int cancellations = 0;
        bool destroy = false;
        std::function<void()> nested;
        SUBCASE("retry while returning") { nested = [this] { app().retryConnection(); }; }
        SUBCASE("return while returning") { nested = [this] { app().returnToLogin(); }; }
        SUBCASE("destroy while returning")
        {
            destroy = true;
            nested = [] { AppContext::destroy(); };
        }
        REQUIRE(static_cast<bool>(nested));
        queueArtifactSave([&] {
            ++cancellations;
            nested();
        });
        const auto epoch = Access::connectionEpoch(app());
        app().returnToLogin();
        REQUIRE(cancellations == 1);
        REQUIRE(AppContext::exists() == !destroy);
        if (!destroy)
        {
            CHECK(Access::connectionEpoch(app()) == epoch + 1);
            checkLoginReset();
        }
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "nested return takes precedence over a server change during reset")
    {
        selected();
        gameui::NavigationTicket nested;
        queueArtifactSave([&] {
            app().returnToLogin();
            nested = Access::ticket(app());
        });
        app().connectToServer("localhost", 17001);
        REQUIRE(nested.pending());
        CHECK(Access::ticket(app()).id() == nested.id());
        checkLoginReset();
        CHECK(nested.committed());
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "unknown class or conflicting character and inventory never seeds or enters")
    {
        loggedIn();
        const auto identity = model().party.identity();
        auto candidate = selection();
        auto* character = candidate.mutable_character();
        auto* inventory = candidate.mutable_inventory();
        auto* equipment = character->add_equipments();
        equipment->set_id(52);
        equipment->set_slot(0);
        equipment->set_config_id(502);
        *inventory->add_equipments() = *equipment;
        auto* fashion = character->add_fashions();
        fashion->set_id(53);
        fashion->set_config_id(503);
        *inventory->add_fashions() = *fashion;
        SUBCASE("unresolvable positive class") { character->set_class_id(99999999); }
        SUBCASE("unresolvable positive profession") { character->set_profession_id(99999999); }
        SUBCASE("character equipment only") { equipment->set_config_id(-1); }
        SUBCASE("inventory slot only") { inventory->mutable_equipments(0)->set_slot(1); }
        SUBCASE("same fashion with conflicting config") { fashion->set_config_id(504); }
        Wire::captureSeeds(client());
        REQUIRE(select());
        const auto request = serial();
        reply(candidate);
        REQUIRE(m_results.size() == 2);
        CHECK_FALSE(m_results.back().empty());
        CHECK(model().party.identity() == identity);
        CHECK(model().account.playerID == 1001);
        CHECK(model().selectedCharacterID == 0);
        CHECK(model().selectedInventory.items.empty());
        CHECK(model().selectedInventory.equipments.empty());
        CHECK(model().selectedInventory.fashions.empty());
        CHECK(Access::confirmed(app()) == 0);
        CHECK(serial() == request);
        CHECK(Wire::armamentSeeds(client()).empty());
        CHECK(Wire::petSeeds(client()).empty());
        CHECK_FALSE(client().isBusy());
        app().enterSelectedCharacter();
        CHECK_FALSE(Access::ticket(app()).pending());
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "loss during selection recovers the account without replaying the pending choice")
    {
        loggedIn();
        REQUIRE(select());
        acceptWrite();
        const auto old = Wire::snapshot(client(), serial());
        disconnect();
        REQUIRE(m_results.size() == 2);
        CHECK_FALSE(m_results.back().empty());
        CHECK_FALSE(app().gatewayAuthenticated());
        checkCleared();
        CHECK(Access::confirmed(app()) == 0);
        authenticate();
        REQUIRE(serial() == 2);
        reply(loginReply());
        old(true, static_cast<uint16_t>(PB::Game::SelectCharacterResp::Id), selection().SerializeAsString());
        CHECK(model().account.playerID == 1001);
        CHECK(model().selectedCharacterID == 0);
        CHECK(serial() == 2);
        CHECK(Access::ticket(app()).pending());
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "disconnect before entry restores the same identity and SessionReset wins over Return")
    {
        selected();
        const auto previous = model().party.identity();
        disconnect();
        checkCleared();
        CHECK(Access::confirmed(app()) == kCharacter);
        app().enterSelectedCharacter();
        CHECK_FALSE(Access::ticket(app()).pending());
        authenticate();
        REQUIRE(serial() == 2);
        reply(loginReply());
        REQUIRE(serial() == 3);
        CHECK(model().selectedCharacterID == 0);
        const auto competing = app().screenManager()->switchFor<gameui::Screen>(Priority::Return, [] { return true; });
        REQUIRE(competing.pending());
        reply(selection(8));
        checkSelection(8);
        CHECK(model().party.identity().generation > previous.generation);
        CHECK_FALSE(model().party.matches(previous));
        const auto recovery = Access::ticket(app());
        REQUIRE(recovery.pending());
        app().update(0);
        CHECK(recovery.committed());
        CHECK(competing.status() == gameui::NavigationStatus::Expired);
        CHECK(dynamic_cast<gameui::TownScreen*>(app().screenManager()->getCurrentScreen()));
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "duel selection binds the confirmed generation and preserves remote-first slot order")
    {
        loggedIn();
        REQUIRE(select());
        const auto response = duelSelection();
        reply(response);
        checkSelection(8);
        const auto* duel = Access::rejoin(app());
        REQUIRE(duel);
        CHECK(duel->kind == gameui::NetBattleKind::Duel);
        CHECK(duel->battleId == response.rejoin().battle_id());
        CHECK(duel->roomId == response.rejoin().room_id());
        REQUIRE(duel->rejoinIdentity.has_value());
        CHECK(*duel->rejoinIdentity == model().party.identity());
        REQUIRE(duel->players.size() == 2);
        const auto remote = gameui::resolveClassPlayerSetup(2);
        const auto local = gameui::resolveClassPlayerSetup(1);
        REQUIRE(remote.has_value());
        REQUIRE(local.has_value());
        REQUIRE(remote->roleId != local->roleId);
        CHECK(duel->players[0].roleId == remote->roleId);
        CHECK(duel->players[1].roleId == local->roleId);
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "recovered duel is discarded when the same character changes generation before commit")
    {
        selected();
        const auto entry = reconnectWith(duelSelection());
        const auto confirmed = model().party.identity();
        const auto replacement = model().party.begin(confirmed.playerId, confirmed.characterId);
        REQUIRE(replacement.generation > confirmed.generation);
        app().update(0);
        CHECK(entry.status() == gameui::NavigationStatus::Expired);
        CHECK_FALSE(dynamic_cast<gameui::GameScreen*>(app().screenManager()->getCurrentScreen()));
        checkCleared();
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "reconnect enters a duel and a second disconnect retires its loading page")
    {
        selected();
        const auto entry = reconnectWith(duelSelection());
        app().update(0);
        REQUIRE(entry.committed());
        auto* duel = dynamic_cast<gameui::GameScreen*>(app().screenManager()->getCurrentScreen());
        REQUIRE(duel);
        REQUIRE(duel->isLoading());
        REQUIRE(duel->isLoadingCovered());
        ax::RefPtr<fairygui::GComponent> cover(duel->getDisplayContent());
        REQUIRE(cover->getParent());

        // 新选角没有重入信息，旧页仍在栈顶时也必须按新回包进城。
        const auto town = reconnectWith(selection(8));
        REQUIRE(app().screenManager()->getCurrentScreen() == duel);
        CHECK_FALSE(duel->isReadyToReveal());
        app().update(0);
        REQUIRE(town.committed());
        CHECK_FALSE(cover->getParent());
        CHECK(dynamic_cast<gameui::TownScreen*>(app().screenManager()->getCurrentScreen()));
        CHECK(app().gatewayAuthenticated());
        CHECK_FALSE(topDialog());
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "invalid duel metadata on reconnect preserves the selection and enters ordinary town")
    {
        selected();
        auto response = duelSelection();
        auto* duel = response.mutable_rejoin();
        SUBCASE("missing battle") { duel->set_battle_id(0); }
        SUBCASE("missing room") { duel->set_room_id(0); }
        SUBCASE("unknown positive room") { duel->set_room_id(99999999); }
        SUBCASE("one slot")
        {
            duel->clear_class_ids();
            duel->add_class_ids(1);
        }
        SUBCASE("extra slot") { duel->add_class_ids(2); }
        SUBCASE("unresolved first class") { duel->set_class_ids(0, 99999999); }
        SUBCASE("unresolved second class") { duel->set_class_ids(1, 99999999); }
        const auto entry = reconnectWith(response);
        app().update(0);
        REQUIRE(entry.committed());
        CHECK(dynamic_cast<gameui::TownScreen*>(app().screenManager()->getCurrentScreen()));
        CHECK(app().gatewayAuthenticated());
        CHECK_FALSE(topDialog());
        checkSelection(8);
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "kick and maintenance invalidate confirmed credentials and pending entry")
    {
        selected();
        app().enterSelectedCharacter();
        const auto entry = Access::ticket(app());
        REQUIRE(entry.pending());
        SUBCASE("kick") { deliver(0, PB::Game::AccountKickedPush{}); }
        SUBCASE("last game service offline")
        {
            status(0, true, 2);
            status(0, false);
            REQUIRE(app().gatewayAuthenticated());
            status(0, false, 2);
        }
        checkCleared();
        CHECK_FALSE(Access::hasCredentials(app()));
        CHECK_FALSE(app().gatewayAuthenticated());
        CHECK_FALSE(entry.pending());
        CHECK_FALSE(select());
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "gateway and recovery transport failures share the original 15 second deadline")
    {
        selected();
        disconnect();
        const auto disconnected = Access::connectionEpoch(app());
        app().update(3.0f);
        REQUIRE(Access::connectionEpoch(app()) == disconnected + 1);
        enum class Step { Gateway, Login, Selection };
        Step step = Step::Gateway;
        bool timeout = false;
        SUBCASE("gateway write failure") {}
        SUBCASE("gateway timeout") { timeout = true; }
        SUBCASE("recovery login write failure") { step = Step::Login; }
        SUBCASE("recovery selection timeout")
        {
            step = Step::Selection;
            timeout = true;
        }
        const auto reachRequest = [&](bool accepted) {
            connectGateway(step != Step::Gateway || accepted);
            if (step != Step::Gateway)
            {
                status(1, true);
                REQUIRE(serial() == 2);
                if (step == Step::Selection)
                {
                    reply(loginReply());
                    REQUIRE(serial() == 3);
                }
                if (accepted)
                    acceptWrite();
            }
            REQUIRE(Wire::pending(client(), serial()));
        };
        reachRequest(timeout);
        const auto old = Wire::snapshot(client(), serial());
        // 写失败在下一次检查中交付。已发请求须同时推进会话预算和传输超时钟。
        const float elapsed = timeout ? 10.0f : 0.0f;
        app().update(elapsed);
        Wire::tick(client(), elapsed);
        REQUIRE_FALSE(client().isConnected());
        REQUIRE_FALSE(topDialog());
        CHECK(app().uiManager()->backBlocked());
        CHECK(Access::confirmed(app()) == kCharacter);
        checkCleared();
        const auto failed = Access::connectionEpoch(app());
        if (!timeout)
        {
            for (int attempt = 1; attempt <= 3; ++attempt)
            {
                app().update(3.0f);
                CHECK(Access::connectionEpoch(app()) == failed + attempt);
                CHECK_FALSE(topDialog());
            }
        }
        // 写失败分支已到第 12 秒，超时分支已到第 13 秒。
        app().update(timeout ? 1.875f : 2.875f);
        CHECK_FALSE(topDialog());
        app().update(0.125f);
        REQUIRE(topDialog());
        const auto waiting = Access::connectionEpoch(app());
        app().update(3.0f);
        CHECK(Access::connectionEpoch(app()) == waiting);
        app().retryConnection();
        REQUIRE(Access::connectionEpoch(app()) == waiting + 1);
        reachRequest(true);
        const auto current = serial();
        const auto identity = model().party.identity();
        // 新连接复用相同流水号，旧回调即使已经出队也不能替代当前响应。
        switch (step)
        {
        case Step::Gateway:
            old(true, static_cast<uint16_t>(PB::GatewayClient::ServerStatusPush::Id), {});
            CHECK_FALSE(app().gatewayAuthenticated());
            break;
        case Step::Login:
            old(true, static_cast<uint16_t>(PB::Game::LoginResp::Id), loginReply().SerializeAsString());
            break;
        case Step::Selection:
            old(true, static_cast<uint16_t>(PB::Game::SelectCharacterResp::Id), selection(99).SerializeAsString());
            break;
        }
        CHECK(model().party.identity() == identity);
        CHECK(model().selectedCharacterID == 0);
        CHECK_FALSE(Access::ticket(app()).pending());
        CHECK_FALSE(topDialog());
        REQUIRE(serial() == current);
        REQUIRE(Wire::pending(client(), current));
        if (step == Step::Gateway)
            status(1, true);
        if (step != Step::Selection)
            reply(loginReply());
        reply(selection(8));
        checkSelection(8);
        CHECK(Access::ticket(app()).pending());
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "explicit recovery rejection immediately pauses for a choice")
    {
        selected();
        disconnect();
        app().update(3.0f);
        authenticate();
        SUBCASE("login rejected")
        {
            auto denied = loginReply();
            denied.set_code(1);
            reply(denied);
        }
        SUBCASE("selection rejected")
        {
            reply(loginReply());
            auto denied = selection();
            denied.set_code(1);
            reply(denied);
        }
        auto* prompt = topDialog();
        REQUIRE(prompt);
        CHECK_FALSE(app().gatewayAuthenticated());
        CHECK_FALSE(Access::ticket(app()).pending());
        checkCleared();
        const auto paused = Access::connectionEpoch(app());
        for (int i = 0; i < 6; ++i)
        {
            app().update(3.0f);
            CHECK(Access::connectionEpoch(app()) == paused);
            CHECK(topDialog() == prompt);
        }
        app().returnToLogin();
        checkLoginReset();
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "disconnect retries every 3 seconds until the 15 second prompt waits for a choice")
    {
        selected();
        disconnect();
        auto& ui = *app().uiManager();
        const auto prompt = [&] { return dynamic_cast<gameui::MessageDialog*>(ui.getTopRenderedWidget()); };
        const auto start = Access::connectionEpoch(app());
        const auto maskUrl = fairygui::UIPackage::getItemURL("Common_Base", "ConnectMaskLayer");
        REQUIRE_FALSE(maskUrl.empty());
        const auto findMask = [&] {
            auto* root = fairygui::GRoot::getInstance();
            fairygui::GObject* found = nullptr;
            for (int index = 0; index < root->numChildren(); ++index)
            {
                auto* child = root->getChildAt(index);
                if (child->getResourceURL() != maskUrl)
                    continue;
                CHECK_FALSE(found);
                found = child;
            }
            return found;
        };
        auto* mask = dynamic_cast<fairygui::GButton*>(findMask());
        REQUIRE(mask);
        const auto checkCountdown = [&](int seconds) {
            REQUIRE(findMask() == mask);
            REQUIRE(mask->isVisible());
            auto* title = dynamic_cast<fairygui::GTextField*>(mask->getChild("title"));
            REQUIRE(title);
            REQUIRE(title->isVisible());
            // 只核对玩家可见的秒数，提示语和标点可调整。
            std::string digits;
            for (char ch : title->getText())
                if (ch >= '0' && ch <= '9')
                    digits.push_back(ch);
            CHECK(digits == std::to_string(seconds));
        };
        const auto advanceBeforeRetry = [&] {
            checkCountdown(3);
            app().update(1.0f);
            checkCountdown(2);
            app().update(1.0f);
            checkCountdown(1);
            app().update(0.875f);
            checkCountdown(1);
        };
        // 时间步长均可精确表示，分别检查 3、6、9、12 秒的重试边界。
        for (uint64_t attempt = 0; attempt < 4; ++attempt)
        {
            advanceBeforeRetry();
            CHECK(Access::connectionEpoch(app()) == start + attempt);
            CHECK_FALSE(prompt());
            app().update(0.125f);
            CHECK(Access::connectionEpoch(app()) == start + attempt + 1);
            CHECK_FALSE(prompt());
            CHECK(ui.backBlocked());
        }
        advanceBeforeRetry();
        CHECK(Access::connectionEpoch(app()) == start + 4);
        CHECK_FALSE(prompt());
        app().update(0.125f);
        auto* dialog = prompt();
        REQUIRE(dialog);
        CHECK_FALSE(findMask());
        // 超时只重置一次连接，不再发起第五次尝试。弹窗动画不推进重连计时。
        const auto waiting = Access::connectionEpoch(app());
        CHECK(waiting == start + 5);
        for (int frame = 0; frame < 40; ++frame)
            fairygui::TweenManager::update(1.0f / 60);
        for (int interval = 0; interval < 6; ++interval)
        {
            app().update(3.0f);
            CHECK(Access::connectionEpoch(app()) == waiting);
            REQUIRE(prompt() == dialog);
            CHECK_FALSE(findMask());
        }
        REQUIRE(dialog->getState() == gameui::UIState::Visible);
        REQUIRE_FALSE(ui.backBlocked());
        CHECK(Access::confirmed(app()) == kCharacter);
        SUBCASE("retry starts immediately with a fresh timer")
        {
            dialog->getChild<fairygui::GButton>("confirmButton")->dispatchEvent(fairygui::UIEventType::Click);
            REQUIRE(Access::connectionEpoch(app()) == waiting + 1);
            CHECK(ui.backBlocked());
            app().update(2.875f);
            CHECK(Access::connectionEpoch(app()) == waiting + 1);
            app().update(0.125f);
            CHECK(Access::connectionEpoch(app()) == waiting + 2);
            CHECK(Access::confirmed(app()) == kCharacter);
        }
        SUBCASE("return clears credentials and commits Login without reconnecting")
        {
            dialog->getChild<fairygui::GButton>("cancelButton")->dispatchEvent(fairygui::UIEventType::Click);
            const auto reset = Access::ticket(app());
            REQUIRE(reset.pending());
            CHECK_FALSE(Access::hasCredentials(app()));
            CHECK(Access::confirmed(app()) == 0);
            const auto returning = Access::connectionEpoch(app());
            app().update(0);
            REQUIRE(reset.committed());
            CHECK(dynamic_cast<gameui::LoginScreen*>(app().screenManager()->getCurrentScreen()));
            app().update(3.0f);
            CHECK(Access::connectionEpoch(app()) == returning);
        }
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "rejected Town package keeps the current screen and retry restores entry")
    {
        selected();
        auto& screens = *app().screenManager();
        const auto initial = screens.switchScreen<gameui::Screen>();
        app().update(0);
        REQUIRE(initial.committed());
        auto* previous = screens.getCurrentScreen();
        REQUIRE(previous);
        const auto identity = model().party.identity();
        {
            TownPackageConflict conflict;
            app().enterSelectedCharacter();
            const auto entry = Access::ticket(app());
            REQUIRE(entry.pending());
            app().update(0);
            REQUIRE(entry.status() == gameui::NavigationStatus::Rejected);
            CHECK(screens.getCurrentScreen() == previous);
            CHECK_FALSE(client().isConnected());
            CHECK_FALSE(app().gatewayAuthenticated());
            checkCleared();
            CHECK(Access::confirmed(app()) == kCharacter);
            CHECK(Access::hasCredentials(app()));
        }

        // 先确认重试真正发起了新连接，再替代测试环境禁用的连接成功事件。
        const auto epoch = Access::connectionEpoch(app());
        app().retryConnection();
        REQUIRE(Access::connectionEpoch(app()) > epoch);
        authenticate();
        REQUIRE(serial() == 2);
        reply(loginReply());
        REQUIRE(serial() == 3);
        reply(selection(8));
        checkSelection(8);
        CHECK_FALSE(model().party.matches(identity));
        const auto retry = Access::ticket(app());
        REQUIRE(retry.pending());
        app().update(0);
        CHECK(retry.committed());
        CHECK(dynamic_cast<gameui::TownScreen*>(screens.getCurrentScreen()));
    }

    TEST_CASE_FIXTURE(RecoveryFixture, "expired entry can be abandoned through an authoritative login reset")
    {
        selected();
        auto& screens = *app().screenManager();
        const auto winner = screens.switchFor<gameui::Screen>(Priority::SessionReset, [] { return true; });
        app().enterSelectedCharacter();
        const auto entry = Access::ticket(app());
        REQUIRE(entry.pending());
        app().update(0);
        REQUIRE(winner.committed());
        CHECK(entry.status() == gameui::NavigationStatus::Expired);
        CHECK_FALSE(dynamic_cast<gameui::TownScreen*>(screens.getCurrentScreen()));
        CHECK_FALSE(app().gatewayAuthenticated());
        checkCleared();
        const auto competing = screens.switchFor<gameui::Screen>(Priority::Return, [] { return true; });
        app().returnToLogin();
        const auto reset = Access::ticket(app());
        REQUIRE(reset.pending());
        app().update(0);
        CHECK(reset.committed());
        CHECK_FALSE(competing.committed());
        CHECK(dynamic_cast<gameui::LoginScreen*>(screens.getCurrentScreen()));
        checkCleared();
        CHECK_FALSE(Access::hasCredentials(app()));
    }
}
}  // namespace
#endif
