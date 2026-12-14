#include "doctest/doctest.h"
#include "mugen/core/StdC.h"

#if defined(RUNTIME_IN_AXMOL) && _AX_TESTS
#    include "GhostRenderScene.h"
#    include "NetRecoveryTransportTest.h"
#    include "WidgetTestContext.h"
#    include "model/GameSessionModel.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "ui/progress/FeatureProgressSync.h"
#    include "ui/widgets/pet/PetLocalState.h"
#    include "ui/widgets/weapon/WeaponLocalState.h"
#    include <optional>
#    include <unordered_set>

namespace
{
using Wire = net::NetRecoveryTransportTest;
constexpr int64_t kA = 91000003001LL;
constexpr int64_t kB = 91000003002LL;

class SavedArtifactSlots
{
public:
    explicit SavedArtifactSlots(int64_t id)
    {
        std::string error;
        m_key = gameui::artifactSlotsStorageKey(id, error).value();
        constexpr std::string_view absent = "missing";
        const auto raw = ax::UserDefault::getInstance()->getStringForKey(m_key.c_str(), absent);
        if (raw.data() != absent.data())
            m_original = std::string(raw);
    }

    ~SavedArtifactSlots()
    {
        auto* storage = ax::UserDefault::getInstance();
        if (m_original)
            storage->setStringForKey(m_key.c_str(), *m_original);
        else
            storage->deleteValueForKey(m_key.c_str());
        storage->flush();
    }

private:
    std::string m_key;
    std::optional<std::string> m_original;
};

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

void switchCharacter(int occupation, bool partial)
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("SessionSeed", ax::Rect(0, 0, 1136, 640));
        REQUIRE(view);
        director->setRenderView(view);
        view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    }
    ghost_render_test::SceneScope running;
    gameui::test::WidgetTestContext context;
    context.create();
    auto& config = mugen::conf::Config::instance();
    REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
    SavedArtifactSlots savedA(kA), savedB(kB);
    auto& app = AppContext::get();
    auto& client = *app.netClient();
    auto& model = *app.gameSession();
    auto& sync = gameui::FeatureProgressSync::instance();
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
    REQUIRE(model.setSelectedFromSelectResp(a, kA));
    sync.hydrateFromCharacter(a.character());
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
    sync.resetSession();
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
        sync.hydrateFromCharacter(b.character());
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
        sync.hydrateFromCharacter(b.character());
        CHECK(Wire::armamentSeeds(client).size() == expected);
        CHECK(Wire::petSeeds(client).size() == expected);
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
#endif
