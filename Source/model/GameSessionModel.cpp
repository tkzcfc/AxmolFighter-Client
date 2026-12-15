#include "model/GameSessionModel.h"

#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/ProfessionTables.h"
#include "net/client_game.pb.h"
#include "ui/party/PartyWire.h"
#include "ui/widgets/skill/SkillLocalLogic.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace game::model
{

namespace
{

bool sameFields(const PB::Types::EquipmentInfo& a, const PB::Types::EquipmentInfo& b)
{
    if (a.config_id() != b.config_id() || a.enhance_level() != b.enhance_level() ||
        a.refine_level() != b.refine_level() || a.slot() != b.slot())
        return false;
    return std::is_permutation(a.enchant_props().begin(), a.enchant_props().end(), b.enchant_props().begin(),
                               b.enchant_props().end(), [](const auto& left, const auto& right) {
                                   return left.attr_id() == right.attr_id() && left.value() == right.value();
                               });
}

bool sameFields(const PB::Types::FashionInfo& a, const PB::Types::FashionInfo& b)
{
    return a.config_id() == b.config_id() && a.position() == b.position() && a.worn() == b.worn();
}

// 选角时背包是角色持有物的副本。按实例逐一核销，防止重复项掩盖缺项。
template <typename Row>
bool validInstances(const google::protobuf::RepeatedPtrField<Row>& rows,
                    const google::protobuf::RepeatedPtrField<Row>* inventory, int64_t minConfigId)
{
    if (inventory && rows.size() != inventory->size())
        return false;
    std::unordered_map<int64_t, const Row*> byId;
    for (const auto& row : rows)
    {
        if (row.id() <= 0 || row.config_id() < minConfigId || !byId.emplace(row.id(), &row).second)
            return false;
    }
    if (!inventory)
        return true;
    for (const auto& copy : *inventory)
    {
        const auto it = byId.find(copy.id());
        if (it == byId.end() || !sameFields(*it->second, copy))
            return false;
        byId.erase(it);
    }
    return byId.empty();
}

bool validCharacter(const PB::Types::CharacterInfo& character, const PB::Types::InventoryInfo* inventory = nullptr)
{
    const auto& config = mugen::conf::Config::instance();
    if (character.character_id() <= 0 || character.class_id() <= 0 || character.profession_id() <= 0 || !config.loaded())
        return false;
    const auto characterClass = mugen::character_class::fromId(character.class_id());
    const auto* profession = config.find<mugen::conf::ProfessionConfig>(character.profession_id());
    if (!characterClass || !profession || profession->baseClassId != *characterClass)
        return false;

    // 服务端创角时用配置 ID 0 表示空装备槽，仍需保留槽位和实例 ID。
    return validInstances(character.equipments(), inventory ? &inventory->equipments() : nullptr, 0) &&
           validInstances(character.fashions(), inventory ? &inventory->fashions() : nullptr, 1);
}

EquipmentModel equipmentFromProto(const PB::Types::EquipmentInfo& eq)
{
    EquipmentModel em;
    em.id           = eq.id();
    em.configID     = eq.config_id();
    em.enhanceLevel = eq.enhance_level();
    em.refineLevel  = eq.refine_level();
    em.slot         = eq.slot();
    for (int j = 0; j < eq.enchant_props_size(); ++j)
    {
        const auto& p = eq.enchant_props(j);
        em.enchantProps.push_back({p.attr_id(), p.value()});
    }
    return em;
}

FashionModel fashionFromProto(const PB::Types::FashionInfo& f)
{
    FashionModel fm;
    fm.id       = f.id();
    fm.configID = f.config_id();
    fm.position = f.position();
    fm.worn     = f.worn();
    return fm;
}

CharacterModel characterFromProto(const PB::Types::CharacterInfo& c)
{
    CharacterModel cm;
    cm.characterID = c.character_id();
    cm.name        = c.name();
    cm.classID     = c.class_id();
    cm.gender      = c.gender();
    cm.level       = c.level();
    cm.exp         = c.exp();
    cm.gold        = c.gold();

    cm.defaultSkins.reserve(static_cast<size_t>(c.default_skins_size()));
    for (int i = 0; i < c.default_skins_size(); ++i)
    {
        const auto& s = c.default_skins(i);
        cm.defaultSkins.push_back({s.position(), s.res_fashion_id()});
    }

    cm.fashions.reserve(static_cast<size_t>(c.fashions_size()));
    for (int i = 0; i < c.fashions_size(); ++i)
        cm.fashions.push_back(fashionFromProto(c.fashions(i)));

    cm.equipments.reserve(static_cast<size_t>(c.equipments_size()));
    for (int i = 0; i < c.equipments_size(); ++i)
        cm.equipments.push_back(equipmentFromProto(c.equipments(i)));

    cm.armamentAppearanceId = c.armament_appearance_id();
    cm.professionId         = c.profession_id();

    cm.skillSlots.reserve(static_cast<size_t>(c.skill_slots_size()));
    for (int i = 0; i < c.skill_slots_size(); ++i)
    {
        const auto& s = c.skill_slots(i);
        cm.skillSlots.push_back({s.slot(), s.leaf_id()});
    }
    std::vector<StoryId> storySeen;
    storySeen.reserve(static_cast<size_t>(c.story_seen_size()));
    for (int i = 0; i < c.story_seen_size(); ++i)
        storySeen.push_back(c.story_seen(i));
    cm.storySeen.replace(std::move(storySeen), StorySeenPersistence::ServerBacked);
    for (const auto& skill : c.skill_levels())
        cm.skillLevels[skill.leaf_id()] = skill.level();

    return cm;
}

}  // namespace

void GameSessionModel::clear()
{
    party.clear();
    serverConfig = ServerConfigModel{};
    account      = AccountModel{};
    characters.clear();
    selectedCharacterID = 0;
    selectedCharacter   = CharacterModel{};
    selectedInventory.clear();
}

bool GameSessionModel::setFromLoginResp(const PB::Game::LoginResp& resp, const std::string& accountName)
{
    if (resp.code() != 0 || resp.player_id() <= 0 || accountName.empty())
        return false;
    if (resp.has_account_info() && (resp.account_info().player_id() != resp.player_id() ||
                                    resp.account_info().account() != accountName))
        return false;

    AccountModel nextAccount{resp.player_id(), accountName,
                             resp.has_account_info() ? resp.account_info().nickname() : resp.nickname()};
    ServerConfigModel nextConfig;
    if (resp.has_server_config())
    {
        nextConfig.maxCharacterCount = resp.server_config().max_character_count();
        if (nextConfig.maxCharacterCount <= 0)
            return false;
    }

    clear();
    account = std::move(nextAccount);
    serverConfig = nextConfig;
    return true;
}

bool GameSessionModel::setCharacterListFromResp(const PB::Game::FetchCharacterListResp& resp)
{
    if (resp.code() != 0 || !account.isLoggedIn())
        return false;
    std::vector<CharacterModel> nextCharacters;
    nextCharacters.reserve(static_cast<size_t>(resp.characters_size()));
    std::unordered_set<int64_t> ids;
    for (const auto& character : resp.characters())
    {
        if (!validCharacter(character) || !ids.insert(character.character_id()).second)
            return false;
        nextCharacters.push_back(characterFromProto(character));
    }
    characters = std::move(nextCharacters);
    return true;
}

bool GameSessionModel::appendFromCreateResp(const PB::Game::CreateCharacterResp& resp)
{
    if (resp.code() != 0 || !account.isLoggedIn() || !resp.has_character() || !validCharacter(resp.character()) ||
        findCharacter(resp.character().character_id()))
        return false;
    characters.push_back(characterFromProto(resp.character()));
    return true;
}

bool GameSessionModel::setSelectedFromSelectResp(const PB::Game::SelectCharacterResp& resp, int64_t expectedCharacterId)
{
    // 空背包也有背包消息；无队伍时服务端才省略队伍消息。
    if (resp.code() != 0 || !account.isLoggedIn() || expectedCharacterId <= 0 || !resp.has_character() ||
        resp.character().character_id() != expectedCharacterId || !resp.has_inventory() ||
        !validCharacter(resp.character(), &resp.inventory()))
        return false;

    // 从当前代次开始，确保同账号同角色重选后旧回调仍然失效。
    auto nextParty = party;
    const auto identity = nextParty.begin(gameui::PartyPlayerId{account.playerID}, expectedCharacterId);
    if (resp.has_party())
    {
        auto state = gameui::partyStateFromInfo(resp.party());
        if (!state || std::none_of(state->members.begin(), state->members.end(), [identity](const auto& member) {
                return member.playerId == identity.playerId && member.online;
            }))
            return false;
        gameui::PartyStateError error;
        if (!nextParty.receiveState(identity, std::move(*state), error))
            return false;
    }

    const auto& inv = resp.inventory();
    InventoryModel nextInventory;
    nextInventory.items.reserve(static_cast<size_t>(inv.items_size()));
    std::unordered_set<int64_t> ids;
    for (const auto& item : inv.items())
    {
        if (item.id() <= 0 || item.config_id() <= 0 || item.count() <= 0 || !ids.insert(item.id()).second)
            return false;
        nextInventory.items.push_back({item.id(), item.config_id(), item.count()});
    }

    auto nextCharacter = characterFromProto(resp.character());
    // 发布前用装载时的同一套规则校验。空表允许首次播种，残缺存档不能替换当前角色。
    gameui::skill_local::Inventory nextSkills;
    std::string skillError;
    if (!gameui::skill_local::loadForCharacter(nextSkills, nextCharacter.characterID, nextCharacter.professionId,
                                               nextCharacter.skillSlots, skillError, nextCharacter.skillLevels,
                                               nextCharacter.level))
        return false;

    nextInventory.equipments = nextCharacter.equipments;
    nextInventory.fashions = nextCharacter.fashions;
    // 重连可以跳过列表请求，只刷新已有的列表项。
    if (auto* listed = findCharacter(expectedCharacterId))
        *listed = nextCharacter;
    selectedCharacter = std::move(nextCharacter);
    selectedInventory = std::move(nextInventory);
    party = std::move(nextParty);
    selectedCharacterID = expectedCharacterId;
    return true;
}

CharacterModel* GameSessionModel::findCharacter(int64_t characterID)
{
    for (auto& c : characters)
    {
        if (c.characterID == characterID)
        {
            return &c;
        }
    }
    return nullptr;
}

void GameSessionModel::applyConfirmedProfession(int32_t professionId, const std::vector<SkillSlotModel>& slots)
{
    selectedCharacter.professionId = professionId;
    selectedCharacter.skillSlots   = slots;
    if (CharacterModel* listed = findCharacter(selectedCharacter.characterID))
    {
        listed->professionId = professionId;
        listed->skillSlots   = slots;
    }
}

bool GameSessionModel::applyConfirmedSkillLevel(int64_t characterId, int32_t professionId,
                                                int32_t leafId, int32_t level)
{
    if (selectedCharacter.characterID != characterId || selectedCharacter.professionId != professionId)
        return false;
    selectedCharacter.skillLevels[leafId] = level;
    if (CharacterModel* listed = findCharacter(characterId))
        listed->skillLevels[leafId] = level;
    return true;
}

void GameSessionModel::applySelectedStorySeen(std::vector<StoryId> storyIds, StorySeenPersistence persistence)
{
    selectedCharacter.storySeen.replace(std::move(storyIds), persistence);
    if (CharacterModel* listed = findCharacter(selectedCharacter.characterID))
        listed->storySeen = selectedCharacter.storySeen;
}

bool GameSessionModel::applyConfirmedStorySeen(StoryId storyId)
{
    if (storyId <= 0 || selectedCharacter.characterID == 0 ||
        selectedCharacter.storySeen.persistence != StorySeenPersistence::ServerBacked)
        return false;
    if (!selectedCharacter.storySeen.contains(storyId))
    {
        selectedCharacter.storySeen.ids.push_back(storyId);
        std::sort(selectedCharacter.storySeen.ids.begin(), selectedCharacter.storySeen.ids.end());
    }
    if (CharacterModel* listed = findCharacter(selectedCharacter.characterID))
        listed->storySeen = selectedCharacter.storySeen;
    return true;
}

}  // namespace game::model
