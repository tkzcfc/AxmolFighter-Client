#include "doctest/doctest.h"
#include "mugen/core/StdC.h"

#if defined(RUNTIME_IN_AXMOL) && _AX_TESTS
#    include "model/GameSessionModel.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "net/client_game.pb.h"

namespace
{
using game::model::GameSessionModel;
constexpr int32_t kUnknownClass = 999999;
constexpr int32_t kUnknownProfession = 999998;

void requireCharacterConfig()
{
    auto& config = mugen::conf::Config::instance();
    REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
}

PB::Game::LoginResp loginResponse()
{
    PB::Game::LoginResp resp;
    resp.set_player_id(41);
    resp.set_nickname("Player");
    resp.mutable_server_config()->set_max_character_count(6);
    auto* account = resp.mutable_account_info();
    account->set_player_id(41);
    account->set_account("alice");
    account->set_nickname("Player");
    return resp;
}

PB::Types::CharacterInfo characterInfo(int64_t id, int level)
{
    PB::Types::CharacterInfo character;
    character.set_character_id(id);
    character.set_name(id == 101 ? "First" : "Second");
    character.set_class_id(1);
    character.set_profession_id(1);
    character.set_level(level);
    return character;
}

PB::Game::SelectCharacterResp selectionResponse(int64_t id)
{
    PB::Game::SelectCharacterResp resp;
    *resp.mutable_character() = characterInfo(id, 12);
    auto* inventory = resp.mutable_inventory();
    auto* item = inventory->add_items();
    item->set_id(51);
    item->set_config_id(501);
    item->set_count(4);
    auto* equipment = inventory->add_equipments();
    equipment->set_id(52);
    equipment->set_config_id(502);
    equipment->set_slot(2);
    equipment->set_enhance_level(3);
    equipment->set_refine_level(4);
    auto* prop = equipment->add_enchant_props();
    prop->set_attr_id(5);
    prop->set_value(6);
    *resp.mutable_character()->add_equipments() = *equipment;
    auto* fashion = inventory->add_fashions();
    fashion->set_id(53);
    fashion->set_config_id(503);
    fashion->set_position(1);
    fashion->set_worn(true);
    *resp.mutable_character()->add_fashions() = *fashion;

    auto* party = resp.mutable_party();
    party->set_party_id(71);
    party->set_revision(8);
    party->set_name("Team");
    party->set_leader_player_id(42);
    auto* leader = party->add_members();
    leader->set_player_id(42);
    leader->set_name("Leader");
    leader->set_online(true);
    leader->set_slot(0);
    auto* self = party->add_members();
    self->set_player_id(41);
    self->set_name(resp.character().name());
    self->set_class_id(resp.character().class_id());
    self->set_profession_id(resp.character().profession_id());
    self->set_level(resp.character().level());
    self->set_online(true);
    self->set_slot(1);
    return resp;
}

PB::Game::SelectCharacterResp newCharacterSelection()
{
    PB::Game::SelectCharacterResp resp;
    *resp.mutable_character() = characterInfo(102, 1);
    // 新角色的空装备位也有实例 ID。协议用槽位表示穿戴位置，背包行才是 -1。
    for (int slot = 0; slot < 6; ++slot)
    {
        auto* row = resp.mutable_character()->add_equipments();
        row->set_id(51 + slot);
        row->set_slot(slot);
        row->set_config_id(0);
        *resp.mutable_inventory()->add_equipments() = *row;
    }
    return resp;
}

void checkEmptySlots(const std::vector<game::model::EquipmentModel>& rows)
{
    REQUIRE(rows.size() == 6);
    for (int slot = 0; slot < 6; ++slot)
    {
        CHECK(rows[slot].id == 51 + slot);
        CHECK(rows[slot].slot == slot);
        CHECK(rows[slot].configID == 0);
    }
}

void checkUnselected(const GameSessionModel& model)
{
    CHECK(model.selectedCharacterID == 0);
    CHECK(model.selectedCharacter.characterID == 0);
    CHECK(model.selectedCharacter.name.empty());
    CHECK(model.selectedInventory.items.empty());
    CHECK(model.selectedInventory.equipments.empty());
    CHECK(model.selectedInventory.fashions.empty());
    CHECK(model.party.identity().characterId == 0);
    CHECK(model.party.state().members.empty());
}

template <typename Owner>
void checkPublishedGear(const Owner& owner)
{
    REQUIRE(owner.equipments.size() == 1);
    const auto& equipment = owner.equipments.front();
    CHECK(equipment.id == 52);
    CHECK(equipment.configID == 502);
    CHECK(equipment.slot == 2);
    CHECK(equipment.enhanceLevel == 3);
    CHECK(equipment.refineLevel == 4);
    REQUIRE(equipment.enchantProps.size() == 1);
    CHECK(equipment.enchantProps.front().attrID == 5);
    CHECK(equipment.enchantProps.front().value == 6);
    REQUIRE(owner.fashions.size() == 1);
    const auto& fashion = owner.fashions.front();
    CHECK(fashion.id == 53);
    CHECK(fashion.configID == 503);
    CHECK(fashion.position == 1);
    CHECK(fashion.worn);
}

void checkPublished(const GameSessionModel& model)
{
    CHECK(model.account.playerID == 41);
    CHECK(model.account.account == "alice");
    CHECK(model.account.nickname == "Player");
    CHECK(model.serverConfig.maxCharacterCount == 6);
    CHECK(model.selectedCharacterID == 101);
    CHECK(model.selectedCharacter.characterID == 101);
    CHECK(model.selectedCharacter.name == "First");
    CHECK(model.selectedCharacter.classID == 1);
    CHECK(model.selectedCharacter.professionId == 1);
    CHECK(model.selectedCharacter.level == 12);
    REQUIRE(model.characters.size() == 2);
    CHECK(model.characters[0].characterID == 101);
    CHECK(model.characters[0].level == 12);
    CHECK(model.characters[0].classID == 1);
    CHECK(model.characters[1].characterID == 102);
    CHECK(model.characters[1].level == 2);
    CHECK(model.characters[1].classID == 1);
    CHECK(model.characters[1].professionId == 1);
    CHECK(model.characters[1].equipments.empty());
    CHECK(model.characters[1].fashions.empty());
    const auto& inventory = model.selectedInventory;
    REQUIRE(inventory.items.size() == 1);
    CHECK(inventory.items.front().id == 51);
    CHECK(inventory.items.front().count == 4);
    checkPublishedGear(inventory);
    checkPublishedGear(model.selectedCharacter);
    checkPublishedGear(model.characters[0]);
    CHECK(model.party.identity().playerId.value == 41);
    CHECK(model.party.identity().characterId == 101);
    CHECK(model.party.state().partyId.value == 71);
    CHECK(model.party.state().revision == 8);
    REQUIRE(model.party.state().members.size() == 2);
    CHECK(model.party.state().members[1].playerId.value == 41);
}

void publishFirst(GameSessionModel& model)
{
    requireCharacterConfig();
    REQUIRE(model.setFromLoginResp(loginResponse(), "alice"));
    PB::Game::FetchCharacterListResp list;
    *list.add_characters() = characterInfo(101, 1);
    *list.add_characters() = characterInfo(102, 2);
    REQUIRE(model.setCharacterListFromResp(list));
    REQUIRE(model.setSelectedFromSelectResp(selectionResponse(101), 101));
    checkPublished(model);
}
}  // namespace

TEST_SUITE("SessionPublication")
{
TEST_CASE("list and creation update choices without confirming or replacing a selection")
{
    requireCharacterConfig();
    GameSessionModel model;
    REQUIRE(model.setFromLoginResp(loginResponse(), "alice"));
    PB::Game::FetchCharacterListResp list;
    *list.add_characters() = characterInfo(101, 1);
    REQUIRE(model.setCharacterListFromResp(list));
    REQUIRE(model.findCharacter(101) != nullptr);
    checkUnselected(model);

    PB::Game::CreateCharacterResp created;
    *created.mutable_character() = characterInfo(102, 2);
    REQUIRE(model.appendFromCreateResp(created));
    REQUIRE(model.findCharacter(102) != nullptr);
    checkUnselected(model);

    REQUIRE(model.setSelectedFromSelectResp(selectionResponse(101), 101));
    checkPublished(model);
    const auto identity = model.party.identity();
    *list.mutable_characters(0) = characterInfo(102, 2);
    REQUIRE(model.setCharacterListFromResp(list));
    *created.mutable_character() = characterInfo(103, 3);
    REQUIRE(model.appendFromCreateResp(created));
    CHECK(model.selectedCharacterID == 101);
    CHECK(model.selectedCharacter.characterID == 101);
    CHECK(model.party.matches(identity));
}

TEST_CASE("invalid list and creation responses preserve the confirmed session and lobby cache")
{
    GameSessionModel model;
    publishFirst(model);
    const auto identity = model.party.identity();
    const auto sequence = model.party.changeSequence();
    const auto state = model.party.state();
    SUBCASE("list rejects the entire replacement after a valid first row")
    {
        PB::Game::FetchCharacterListResp list;
        *list.add_characters() = characterInfo(103, 3);
        *list.add_characters() = characterInfo(104, 4);
        SUBCASE("server error") { list.set_code(401); }
        SUBCASE("duplicate ID") { list.mutable_characters(1)->set_character_id(103); }
        SUBCASE("zero ID") { list.mutable_characters(1)->set_character_id(0); }
        SUBCASE("negative ID") { list.mutable_characters(1)->set_character_id(-1); }
        SUBCASE("unknown positive class") { list.mutable_characters(1)->set_class_id(kUnknownClass); }
        SUBCASE("unknown profession") { list.mutable_characters(1)->set_profession_id(kUnknownProfession); }
        SUBCASE("invalid equipment")
        {
            auto* row = list.mutable_characters(1)->add_equipments();
            row->set_id(52);
            row->set_config_id(-1);
        }
        CHECK_FALSE(model.setCharacterListFromResp(list));
    }
    SUBCASE("creation rejects an unusable result")
    {
        PB::Game::CreateCharacterResp created;
        *created.mutable_character() = characterInfo(103, 3);
        SUBCASE("server error") { created.set_code(409); }
        SUBCASE("success without character") { created.clear_character(); }
        SUBCASE("already listed ID") { created.mutable_character()->set_character_id(101); }
        SUBCASE("zero ID") { created.mutable_character()->set_character_id(0); }
        SUBCASE("negative ID") { created.mutable_character()->set_character_id(-1); }
        SUBCASE("unknown positive class") { created.mutable_character()->set_class_id(kUnknownClass); }
        SUBCASE("unknown profession") { created.mutable_character()->set_profession_id(kUnknownProfession); }
        SUBCASE("invalid fashion") { created.mutable_character()->add_fashions()->set_id(53); }
        CHECK_FALSE(model.appendFromCreateResp(created));
    }
    checkPublished(model);
    CHECK(model.party.matches(identity));
    CHECK(model.party.changeSequence() == sequence);
    CHECK(model.party.state() == state);
}

TEST_CASE("selection requires a logged-in account")
{
    requireCharacterConfig();
    GameSessionModel model;
    CHECK_FALSE(model.setSelectedFromSelectResp(selectionResponse(101), 101));
    checkUnselected(model);
}

TEST_CASE("rejected login preserves the entire confirmed session")
{
    GameSessionModel model;
    publishFirst(model);
    const auto identity = model.party.identity();
    const auto sequence = model.party.changeSequence();
    auto resp = loginResponse();
    resp.mutable_server_config()->set_max_character_count(9);
    SUBCASE("server error") { resp.set_code(401); }
    SUBCASE("invalid player")
    {
        resp.set_player_id(0);
        resp.mutable_account_info()->set_player_id(0);
    }
    SUBCASE("conflicting player IDs") { resp.mutable_account_info()->set_player_id(42); }
    SUBCASE("different account") { resp.mutable_account_info()->set_account("bob"); }
    CHECK_FALSE(model.setFromLoginResp(resp, "alice"));
    checkPublished(model);
    CHECK(model.party.matches(identity));
    CHECK(model.party.changeSequence() == sequence);
}

TEST_CASE("invalid selection cannot publish any part of the replacement snapshot")
{
    GameSessionModel model;
    publishFirst(model);
    const auto identity = model.party.identity();
    const auto sequence = model.party.changeSequence();
    const auto state = model.party.state();
    auto resp = selectionResponse(102);
    resp.mutable_inventory()->mutable_items(0)->set_count(7);
    resp.mutable_party()->set_revision(9);
    int64_t expected = 102;
    SUBCASE("server error") { resp.set_code(409); }
    SUBCASE("missing character") { resp.clear_character(); }
    SUBCASE("wrong character") { expected = 101; }
    SUBCASE("matching zero IDs")
    {
        expected = 0;
        resp.mutable_character()->set_character_id(0);
    }
    SUBCASE("missing inventory") { resp.clear_inventory(); }
    SUBCASE("unresolvable positive class without party")
    {
        resp.clear_party();
        resp.mutable_character()->set_class_id(kUnknownClass);
    }
    SUBCASE("unresolvable positive profession")
    {
        resp.clear_party();
        resp.mutable_character()->set_profession_id(kUnknownProfession);
    }
    SUBCASE("known profession belongs to a different class")
    {
        resp.clear_party();
        resp.mutable_character()->set_profession_id(2);
    }
    SUBCASE("negative equipment config")
    {
        resp = newCharacterSelection();
        resp.mutable_inventory()->mutable_equipments(5)->set_config_id(-1);
        resp.mutable_character()->mutable_equipments(5)->set_config_id(-1);
    }
    SUBCASE("duplicate equipment instance across slots")
    {
        resp = newCharacterSelection();
        const auto duplicate = resp.inventory().equipments(0).id();
        resp.mutable_inventory()->mutable_equipments(5)->set_id(duplicate);
        resp.mutable_character()->mutable_equipments(5)->set_id(duplicate);
    }
    SUBCASE("only the last empty slot is corrupt")
    {
        resp = newCharacterSelection();
        auto* detail = resp.mutable_character()->mutable_equipments(5);
        auto* bag = resp.mutable_inventory()->mutable_equipments(5);
        const auto duplicate = resp.inventory().equipments(0).id();
        SUBCASE("character negative config") { detail->set_config_id(-1); }
        SUBCASE("inventory negative config") { bag->set_config_id(-1); }
        SUBCASE("character duplicate ID") { detail->set_id(duplicate); }
        SUBCASE("inventory duplicate ID") { bag->set_id(duplicate); }
    }
    SUBCASE("equipment missing from character") { resp.mutable_character()->clear_equipments(); }
    SUBCASE("equipment missing from inventory") { resp.mutable_inventory()->clear_equipments(); }
    SUBCASE("fashion missing from character") { resp.mutable_character()->clear_fashions(); }
    SUBCASE("fashion missing from inventory") { resp.mutable_inventory()->clear_fashions(); }
    SUBCASE("equipment copies disagree")
    {
        auto* row = resp.mutable_character()->mutable_equipments(0);
        SUBCASE("instance") { row->set_id(54); }
        SUBCASE("config") { row->set_config_id(504); }
        SUBCASE("equipped slot") { row->set_slot(-1); }
        SUBCASE("enhancement") { row->set_enhance_level(4); }
        SUBCASE("refinement") { row->set_refine_level(5); }
        SUBCASE("missing enchantment") { row->clear_enchant_props(); }
        SUBCASE("enchantment attribute") { row->mutable_enchant_props(0)->set_attr_id(7); }
        SUBCASE("enchantment value") { row->mutable_enchant_props(0)->set_value(7); }
    }
    SUBCASE("fashion copies disagree")
    {
        auto* detail = resp.mutable_character()->mutable_fashions(0);
        auto* bag = resp.mutable_inventory()->mutable_fashions(0);
        SUBCASE("invalid character config") { detail->set_config_id(0); }
        SUBCASE("invalid inventory config") { bag->set_config_id(0); }
        SUBCASE("instance") { detail->set_id(54); }
        SUBCASE("config") { bag->set_config_id(504); }
        SUBCASE("position") { detail->set_position(2); }
        SUBCASE("worn") { bag->set_worn(false); }
    }
    SUBCASE("both copies duplicate the same fashion instance")
    {
        const auto duplicate = resp.character().fashions(0);
        *resp.mutable_character()->add_fashions() = duplicate;
        *resp.mutable_inventory()->add_fashions() = duplicate;
    }
    SUBCASE("offline self with a valid online leader") { resp.mutable_party()->mutable_members(1)->set_online(false); }
    SUBCASE("missing self with a valid online leader")
    {
        resp.mutable_party()->mutable_members(1)->set_player_id(43);
    }
    SUBCASE("party present without any members") { resp.mutable_party()->clear_members(); }
    SUBCASE("missing party revision") { resp.mutable_party()->clear_revision(); }
    SUBCASE("duplicate slots") { resp.mutable_party()->mutable_members(1)->set_slot(0); }
    SUBCASE("missing leader") { resp.mutable_party()->set_leader_player_id(43); }
    SUBCASE("duplicate player in distinct slots")
    {
        resp.mutable_party()->mutable_members(0)->set_player_id(41);
        resp.mutable_party()->set_leader_player_id(41);
    }
    CHECK_FALSE(model.setSelectedFromSelectResp(resp, expected));
    checkPublished(model);
    CHECK(model.party.matches(identity));
    CHECK(model.party.changeSequence() == sequence);
    CHECK(model.party.state() == state);
}

TEST_CASE("new character selection preserves six empty equipment slots")
{
    GameSessionModel model;
    publishFirst(model);
    auto resp = newCharacterSelection();
    SUBCASE("initial inventory contains only equipped slots") {}
    SUBCASE("independent inventory tables can reuse an instance ID")
    {
        const auto sharedId = resp.inventory().equipments(0).id();
        auto* item = resp.mutable_inventory()->add_items();
        item->set_id(sharedId);
        item->set_config_id(501);
        item->set_count(1);
        auto* fashion = resp.mutable_inventory()->add_fashions();
        fashion->set_id(sharedId);
        fashion->set_config_id(503);
        *resp.mutable_character()->add_fashions() = *fashion;
    }
    REQUIRE(model.setSelectedFromSelectResp(resp, 102));
    CHECK(model.selectedCharacterID == 102);
    CHECK(model.selectedCharacter.characterID == 102);
    CHECK(model.party.identity().characterId == 102);
    REQUIRE(model.findCharacter(102) != nullptr);
    checkEmptySlots(model.findCharacter(102)->equipments);
    checkEmptySlots(model.selectedCharacter.equipments);
    checkEmptySlots(model.selectedInventory.equipments);
    CHECK(model.selectedInventory.items.size() == static_cast<size_t>(resp.inventory().items_size()));
    CHECK(model.selectedInventory.fashions.size() == static_cast<size_t>(resp.inventory().fashions_size()));
}

TEST_CASE("present empty inventory and absent party replace all previous contents")
{
    GameSessionModel model;
    publishFirst(model);
    const auto previous = model.party.identity();
    auto resp = selectionResponse(102);
    resp.mutable_inventory()->Clear();
    resp.mutable_character()->clear_equipments();
    resp.mutable_character()->clear_fashions();
    resp.clear_party();
    REQUIRE(resp.has_inventory());
    REQUIRE(model.setSelectedFromSelectResp(resp, 102));
    CHECK(model.selectedCharacterID == 102);
    CHECK(model.selectedCharacter.characterID == 102);
    CHECK(model.selectedCharacter.name == "Second");
    REQUIRE(model.findCharacter(102) != nullptr);
    CHECK(model.findCharacter(102)->level == 12);
    CHECK(model.findCharacter(102)->equipments.empty());
    CHECK(model.findCharacter(102)->fashions.empty());
    CHECK(model.selectedCharacter.equipments.empty());
    CHECK(model.selectedCharacter.fashions.empty());
    CHECK(model.selectedInventory.items.empty());
    CHECK(model.selectedInventory.equipments.empty());
    CHECK(model.selectedInventory.fashions.empty());
    CHECK(model.party.state().members.empty());
    CHECK(model.party.state().partyId.value == 0);
    CHECK(model.party.identity().characterId == 102);
    CHECK(model.party.identity().generation > previous.generation);
}

TEST_CASE("same account and character recover without a list and reject the previous party epoch")
{
    GameSessionModel model;
    publishFirst(model);
    const auto previous = model.party.identity();
    auto delayed = model.party.state();
    ++delayed.revision;
    REQUIRE(model.setFromLoginResp(loginResponse(), "alice"));
    CHECK(model.characters.empty());
    checkUnselected(model);
    CHECK_FALSE(model.party.matches(previous));
    REQUIRE(model.setSelectedFromSelectResp(selectionResponse(101), 101));
    CHECK(model.selectedCharacterID == 101);
    CHECK(model.party.identity().playerId == previous.playerId);
    CHECK(model.party.identity().characterId == previous.characterId);
    CHECK(model.party.identity().generation > previous.generation);
    gameui::PartyStateError error{};
    CHECK_FALSE(model.party.receiveState(previous, delayed, error));
    CHECK(model.party.state().revision == 8);
    CHECK(model.party.receiveState(model.party.identity(), delayed, error));
    CHECK(model.party.state().revision == 9);
}
}  // TEST_SUITE
#endif
