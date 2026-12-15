#include "doctest/doctest.h"
#include "mugen/core/StdC.h"

#if defined(RUNTIME_IN_AXMOL) && _AX_TESTS
#    include "ArtifactCacheGuard.h"
#    include "GhostRenderScene.h"
#    include "NetRecoveryTransportTest.h"
#    include "WidgetTestContext.h"
#    include "model/GameSessionModel.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "net/client_game.pb.h"
#    include "ui/progress/ArtifactSave.h"
#    include "ui/progress/FashionSave.h"
#    include "ui/widgets/pet/PetLocalState.h"
#    include "ui/widgets/skill/SkillLocalState.h"
#    include "ui/widgets/weapon/WeaponLocalState.h"
#    include <type_traits>
#    include <unordered_set>

namespace
{
using Wire = net::NetRecoveryTransportTest;
constexpr int64_t kA = 91000003001LL;
constexpr int64_t kB = 91000003002LL;

PB::Game::SelectCharacterResp selection(int64_t id, int occupation)
{
    PB::Game::SelectCharacterResp reply;
    reply.mutable_inventory();
    auto* character = reply.mutable_character();
    character->set_character_id(id);
    character->set_name(id == kA ? "SeedA" : "SeedB");
    character->set_class_id(occupation);
    character->set_profession_id(occupation == 1 ? 11 : 21);
    character->set_level(60);
    return reply;
}

void addProgress(PB::Types::CharacterInfo& character, int weaponId, int petId, int level)
{
    auto* weapon = character.add_armaments();
    weapon->set_config_id(weaponId);
    weapon->set_level(level);
    weapon->set_grade(2);
    weapon->set_star(3);
    weapon->set_skin_id(91);
    weapon->set_skill_id(92);
    auto* pet = character.add_pets();
    pet->set_config_id(petId);
    pet->set_level(level);
    pet->set_star(2);
}

void checkPayload(const net::NetClient& client, const gameui::WeaponLocalState& weapons,
                  const gameui::PetLocalState& pets)
{
    PB::Game::ArmamentSyncReq armaments;
    REQUIRE(armaments.ParseFromString(Wire::armamentSeeds(client).back()));
    CHECK(armaments.appearance_id() == 0);
    REQUIRE(armaments.armaments_size() == static_cast<int>(weapons.snapshotAll().size()));
    // 武装快照来自无序容器，按配置 ID 核对全集，防止重复行掩盖缺行。
    std::unordered_set<int32_t> ids;
    for (const auto& row : armaments.armaments())
    {
        REQUIRE(ids.insert(row.config_id()).second);
        const auto* expected = weapons.find(row.config_id());
        REQUIRE(expected);
        CHECK(row.level() == 1);
        CHECK(row.star() == 0);
        CHECK(row.grade() == 0);
        CHECK(row.skin_id() == expected->skinId);
        CHECK(row.skill_id() == expected->skillId);
    }

    PB::Game::PetSyncReq companions;
    REQUIRE(companions.ParseFromString(Wire::petSeeds(client).back()));
    CHECK(companions.active_pet_id() == 0);
    REQUIRE(companions.pets_size() == static_cast<int>(pets.list().size()));
    ids.clear();
    for (const auto& row : companions.pets())
    {
        REQUIRE(ids.insert(row.config_id()).second);
        REQUIRE(pets.find(row.config_id()));
        CHECK(row.level() == 1);
        CHECK(row.star() == 0);
    }
}

void ensureRenderView()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("SessionSeed", ax::Rect(0, 0, 1136, 640));
        REQUIRE(view);
        director->setRenderView(view);
        view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    }
}

template <class Response>
void acknowledgeSeed(net::NetClient& client, int32_t serial)
{
    REQUIRE(Wire::pending(client, serial));
    Wire::sent(client, serial);
    Response response;
    response.set_message("accepted");
    Wire::receive(client, 71, serial, response.SerializeAsString(), net::CMD_BUSINESS,
                  static_cast<uint16_t>(Response::Id));
    REQUIRE_FALSE(Wire::pending(client, serial));
}

void hydrateProgress(const PB::Types::CharacterInfo& character)
{
    gameui::WeaponLocalState::instance().hydrateFromCharacter(character);
    gameui::PetLocalState::instance().hydrateFromCharacter(character);
    gameui::SkillLocalState::instance().hydrateFromCharacter(character);
    AppContext::get().fashionSave()->hydrateFromCharacter(character);
}

void switchCharacter(int occupation, bool partial)
{
    ensureRenderView();
    ghost_render_test::SceneScope running;
    gameui::test::WidgetTestContext context;
    context.create();
    auto& config = mugen::conf::Config::instance();
    REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
    gameui::test::ArtifactCacheGuard savedA(kA), savedB(kB);
    auto& app = AppContext::get();
    auto& client = *app.netClient();
    auto& model = *app.gameSession();
    auto& artifacts = *app.artifactSave();
    auto& weapons = gameui::WeaponLocalState::instance();
    auto& pets = gameui::PetLocalState::instance();
    Wire::begin(client, 71);
    Wire::event(client, 71, net::YasioClient::Event::ConnectSuccess);
    REQUIRE(client.isConnected());
    Wire::captureSeeds(client);

    PB::Game::LoginResp login;
    login.set_player_id(1001);
    REQUIRE(model.setFromLoginResp(login, "seed-test"));
    weapons.ensureUnlockedForOccupation(1);
    pets.ensureUnlocked();
    const auto firstWeapons = weapons.listForOccupation(1);
    const auto firstPets = pets.list();
    REQUIRE(firstWeapons.size() >= 2);
    REQUIRE(firstPets.size() >= 2);
    auto a = selection(kA, 1);
    const auto weaponId = firstWeapons.front().configId;
    const auto petId = firstPets.front().configId;
    addProgress(*a.mutable_character(), weaponId, petId, 17);
    a.mutable_character()->set_armament_appearance_id(weaponId);
    a.mutable_character()->set_active_pet_id(petId);
    auto* slot = a.mutable_character()->add_artifact_slots();
    slot->set_slot(1);
    slot->set_armament_id(weaponId);
    slot->set_occupation(1);
    slot->set_star(3);
    REQUIRE(model.setSelectedFromSelectResp(a, kA));
    artifacts.hydrateFromCharacter(a.character());
    REQUIRE_FALSE(artifacts.cacheDirty());
    hydrateProgress(a.character());
    REQUIRE(weapons.find(weaponId));
    REQUIRE(weapons.find(weaponId)->level == 17);
    REQUIRE(weapons.appearanceId() == weaponId);
    REQUIRE(pets.find(petId));
    REQUIRE(pets.find(petId)->level == 17);
    REQUIRE(pets.activeId() == petId);
    REQUIRE(Wire::armamentSeeds(client).empty());
    REQUIRE(Wire::petSeeds(client).empty());

    // 在同一 AppContext 内重登。独立默认表不接触 A 的缓存。
    client.invalidateSession();
    artifacts.resetSession();
    weapons.resetSession();
    pets.resetSession();
    gameui::SkillLocalState::instance().resetSession();
    app.fashionSave()->resetSession();
    REQUIRE(model.setFromLoginResp(login, "seed-test"));
    gameui::WeaponLocalState defaults;
    defaults.ensureUnlockedForOccupation(occupation);
    gameui::PetLocalState defaultPets;
    defaultPets.ensureUnlocked();
    const auto rows = defaults.listForOccupation(occupation);
    REQUIRE(rows.size() >= 2);
    auto b = selection(kB, occupation);
    if (partial)
        addProgress(*b.mutable_character(), rows.back().configId, firstPets.back().configId, 7);

    for (size_t attempt = 1; attempt <= 2; ++attempt)
    {
        const auto previous = model.party.identity();
        REQUIRE(model.setSelectedFromSelectResp(b, kB));
        REQUIRE(model.party.identity().generation != previous.generation);
        artifacts.resetSession();
        artifacts.hydrateFromCharacter(b.character());
        REQUIRE_FALSE(artifacts.cacheDirty());
        REQUIRE(artifacts.confirmed().has_value());
        CHECK(artifacts.confirmed()->empty());
        const auto cachedA = gameui::loadArtifactSlotsForCharacter(kA);
        REQUIRE(cachedA.has_value());
        REQUIRE(cachedA->size() == 1);
        CHECK(cachedA->front().armamentId == weaponId);
        const auto beforeSeeds = Wire::lastSerial(client);
        hydrateProgress(b.character());
        CHECK(weapons.appearanceId() == 0);
        CHECK(pets.activeId() == 0);
        REQUIRE(weapons.snapshotAll().size() == rows.size());
        for (const auto& row : rows)
        {
            const auto* actual = weapons.find(row.configId);
            REQUIRE(actual);
            const bool supplied = partial && row.configId == rows.back().configId;
            CHECK(actual->unlocked);
            CHECK(actual->level == (supplied ? 7 : 1));
            CHECK(actual->star == (supplied ? 3 : 0));
            CHECK(actual->grade == (supplied ? 2 : 0));
            CHECK(actual->skinId == (supplied ? 91 : row.skinId));
            CHECK(actual->skillId == (supplied ? 92 : row.skillId));
        }
        REQUIRE(pets.list().size() == firstPets.size());
        for (const auto& row : firstPets)
        {
            const auto* actual = pets.find(row.configId);
            REQUIRE(actual);
            const bool supplied = partial && row.configId == firstPets.back().configId;
            CHECK(actual->unlocked);
            CHECK(actual->level == (supplied ? 7 : 1));
            CHECK(actual->star == (supplied ? 2 : 0));
        }

        const size_t expected = partial ? 0 : attempt;
        REQUIRE(Wire::armamentSeeds(client).size() == expected);
        REQUIRE(Wire::petSeeds(client).size() == expected);
        if (!partial)
            checkPayload(client, defaults, defaultPets);
        hydrateProgress(b.character());
        CHECK(Wire::armamentSeeds(client).size() == expected);
        CHECK(Wire::petSeeds(client).size() == expected);
        if (!partial)
        {
            // 先结束本代种子，再验证新代次；未确认的旧种子应走冲突核对。
            acknowledgeSeed<PB::Game::ArmamentSyncResp>(client, beforeSeeds + 1);
            acknowledgeSeed<PB::Game::PetSyncResp>(client, beforeSeeds + 2);
            REQUIRE_FALSE(weapons.saving());
            REQUIRE_FALSE(pets.saving());
            hydrateProgress(b.character());
            CHECK(Wire::armamentSeeds(client).size() == expected);
            CHECK(Wire::petSeeds(client).size() == expected);
        }
    }
}

template <class Response, class Save, class Submit, class Retry, class Check>
void exerciseSave(const PB::Game::SelectCharacterResp& selected, Save& save, Submit submit, Retry retry, Check check)
{
    auto& app = AppContext::get();
    auto& client = *app.netClient();
    auto& model = *app.gameSession();
    int connection = 81;
    Wire::begin(client, connection);
    Wire::event(client, connection, net::YasioClient::Event::ConnectSuccess);
    REQUIRE(client.isConnected());
    Wire::captureSeeds(client);
    PB::Game::LoginResp login;
    login.set_player_id(1001);
    REQUIRE(model.setFromLoginResp(login, "appearance-test"));
    auto selectAgain = [&] {
        const auto previous = model.party.identity();
        REQUIRE(model.setSelectedFromSelectResp(selected, kA));
        REQUIRE(model.party.identity().generation != previous.generation);
        save.hydrateFromCharacter(selected.character());
    };
    auto send = [&](auto action) {
        const auto previous = Wire::lastSerial(client);
        action();
        const auto serial = Wire::lastSerial(client);
        REQUIRE(serial == previous + 1);
        REQUIRE(Wire::pending(client, serial));
        Wire::sent(client, serial, 1.0f);
        REQUIRE(save.saving());
        check(false, true);
        return serial;
    };
    auto reply = [&](int32_t serial, int code) {
        Response response;
        response.set_code(code);
        response.set_message(code == 0 ? "accepted" : "rejected");
        Wire::receive(client, connection, serial, response.SerializeAsString(), net::CMD_BUSINESS,
                      static_cast<uint16_t>(Response::Id));
        CHECK_FALSE(Wire::pending(client, serial));
    };

    selectAgain();
    check(false, false);
    int notifications = 0;
    auto observation = save.observe([&] { ++notifications; });
    const auto first = send(submit);
    SUBCASE("success publishes once and detached observers stay detached")
    {
        const int before = notifications;
        reply(first, 0);
        CHECK(notifications > before);
        CHECK_FALSE(save.saving());
        CHECK_FALSE(save.resultUnknown());
        check(true, true);
        const int after = notifications;
        reply(first, 3);
        CHECK(notifications == after);
        check(true, true);
        observation.reset();
        save.resetSession();
        CHECK(notifications == after);
    }
    SUBCASE("explicit rejection keeps the last confirmation")
    {
        reply(first, 3);
        CHECK_FALSE(save.saving());
        CHECK_FALSE(save.resultUnknown());
        CHECK_FALSE(save.hasConflict());
        constexpr bool retainDraft = !std::is_same_v<Response, PB::Game::FashionWearResp>;
        check(false, retainDraft);
        const auto next = send(retry);
        reply(next, 0);
        CHECK_FALSE(save.saving());
        check(true, true);
    }
    SUBCASE("old success cannot finish a new request for the same character id")
    {
        const auto oldCallback = Wire::snapshot(client, first);
        save.resetSession();
        selectAgain();
        check(false, false);
        const auto next = send(submit);
        const int before = notifications;
        reply(first, 0);
        // 即便旧回调已在取消前出队，也不能越过角色代次。
        Response success;
        success.set_message("accepted");
        oldCallback(true, static_cast<uint16_t>(Response::Id), success.SerializeAsString());
        CHECK(notifications == before);
        CHECK(Wire::pending(client, next));
        CHECK(save.saving());
        check(false, true);
        reply(next, 0);
        CHECK_FALSE(save.saving());
        check(true, true);
    }
    SUBCASE("timeout blocks resends and reconnect exposes the conflicting draft")
    {
        Wire::tick(client, 2.0f);
        REQUIRE_FALSE(Wire::pending(client, first));
        CHECK_FALSE(save.saving());
        REQUIRE(save.resultUnknown());
        check(false, true);
        const int before = notifications;
        reply(first, 0);
        CHECK(notifications == before);
        retry();
        CHECK(Wire::lastSerial(client) == first);
        CHECK(save.resultUnknown());
        check(false, true);

        save.suspendSession();
        client.invalidateSession();
        ++connection;
        Wire::begin(client, connection);
        Wire::event(client, connection, net::YasioClient::Event::ConnectSuccess);
        REQUIRE(client.isConnected());
        REQUIRE(model.setFromLoginResp(login, "appearance-test"));
        const auto beforeSelection = Wire::lastSerial(client);
        selectAgain();
        CHECK_FALSE(save.resultUnknown());
        REQUIRE(save.hasConflict());
        CHECK_FALSE(save.saving());
        check(false, true);
        CHECK(Wire::lastSerial(client) == beforeSelection);
        save.discardDraft();
        CHECK_FALSE(save.hasConflict());
        check(false, false);
        CHECK(Wire::lastSerial(client) == beforeSelection);
    }
}
}  // namespace

TEST_SUITE("SessionSeed")
{
    TEST_CASE("same class with empty tables") { switchCharacter(1, false); }
    TEST_CASE("different class with empty tables") { switchCharacter(2, false); }
    TEST_CASE("same class with partial tables") { switchCharacter(1, true); }
    TEST_CASE("different class with partial tables") { switchCharacter(2, true); }
}

TEST_SUITE("AppearanceSave")
{
    TEST_CASE("appearance changes are published only after a current successful response")
    {
        ensureRenderView();
        ghost_render_test::SceneScope running;
        gameui::test::WidgetTestContext context;
        context.create();
        auto& config = mugen::conf::Config::instance();
        REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
        auto& app = AppContext::get();
        auto& client = *app.netClient();
        auto& model = *app.gameSession();
        auto selected = selection(kA, 1);

        SUBCASE("fashion")
        {
            auto& save = *app.fashionSave();
            constexpr auto position = mugen::FashionPosition::kHat;
            int32_t id = 0;
            for (const auto& row : config.table<mugen::conf::FashionConfig>())
            {
                if (row.position == static_cast<int32_t>(position) && row.occupation == 1 && row.shield == 0 &&
                    row.timeType == 0)
                {
                    id = row.id;
                    break;
                }
            }
            REQUIRE(id > 0);
            auto* hat = selected.mutable_character()->add_fashions();
            hat->set_id(9001);
            hat->set_config_id(id);
            hat->set_position(static_cast<int32_t>(position));
            *selected.mutable_inventory()->add_fashions() = *hat;
            const gameui::FashionSave::Outfit outfit{{position, id}}, empty;
            auto submit = [&] { save.submit(outfit); };
            exerciseSave<PB::Game::FashionWearResp>(selected, save, submit, submit, [&](bool published, bool draft) {
                CHECK(save.confirmed() == (published ? outfit : empty));
                CHECK(save.draft() == (draft ? outfit : empty));
                REQUIRE(model.selectedCharacter.fashions.size() == 1);
                REQUIRE(model.selectedInventory.fashions.size() == 1);
                CHECK(model.selectedCharacter.fashions.front().worn == published);
                CHECK(model.selectedInventory.fashions.front().worn == published);
            });
        }
        SUBCASE("pet")
        {
            auto& pets = gameui::PetLocalState::instance();
            pets.ensureUnlocked();
            const auto rows = pets.list();
            REQUIRE_FALSE(rows.empty());
            const auto id = rows.front().configId;
            auto* pet = selected.mutable_character()->add_pets();
            pet->set_config_id(id);
            pet->set_level(1);
            auto check = [&](bool published, bool draft) {
                CHECK(pets.activeId() == (published ? id : 0));
                CHECK(pets.draftActiveId() == (draft ? id : 0));
                if (pets.saving())
                {
                    REQUIRE_FALSE(Wire::petSeeds(client).empty());
                    PB::Game::PetSyncReq request;
                    REQUIRE(request.ParseFromString(Wire::petSeeds(client).back()));
                    CHECK(request.active_pet_id() == id);
                }
            };
            exerciseSave<PB::Game::PetSyncResp>(selected, pets, [&] { pets.setActive(id); },
                                                [&] { pets.retryDraft(); }, check);
        }
        SUBCASE("armament")
        {
            auto& weapons = gameui::WeaponLocalState::instance();
            weapons.ensureUnlockedForOccupation(1);
            const auto rows = weapons.listForOccupation(1);
            REQUIRE_FALSE(rows.empty());
            const auto id = rows.front().configId;
            auto* weapon = selected.mutable_character()->add_armaments();
            weapon->set_config_id(id);
            weapon->set_level(1);
            auto check = [&](bool published, bool draft) {
                CHECK(weapons.appearanceId() == (published ? id : 0));
                CHECK(weapons.draftAppearanceId() == (draft ? id : 0));
                CHECK(model.selectedCharacter.armamentAppearanceId == (published ? id : 0));
                if (weapons.saving())
                {
                    REQUIRE_FALSE(Wire::armamentSeeds(client).empty());
                    PB::Game::ArmamentSyncReq request;
                    REQUIRE(request.ParseFromString(Wire::armamentSeeds(client).back()));
                    CHECK(request.appearance_id() == id);
                }
            };
            exerciseSave<PB::Game::ArmamentSyncResp>(selected, weapons, [&] { weapons.setAppearance(id); },
                                                     [&] { weapons.retryDraft(); }, check);
        }
    }
}
#endif
