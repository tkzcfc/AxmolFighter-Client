#include "model/GameSessionModel.h"

#include "net/client_game.pb.h"
#include "ui/party/PartyWire.h"
#include "ui/progress/FeatureProgressSync.h"

#include <algorithm>
#include <utility>

namespace game::model
{

namespace
{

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

void GameSessionModel::setFromLoginResp(const PB::Game::LoginResp& resp, const std::string& accountName)
{
    party.clear();
    account.playerID = resp.player_id();
    account.account  = accountName;
    account.nickname = resp.nickname();

    if (resp.has_server_config())
    {
        serverConfig.maxCharacterCount = resp.server_config().max_character_count();
    }

    if (resp.has_account_info())
    {
        account.playerID = resp.account_info().player_id();
        account.account  = resp.account_info().account();
        account.nickname = resp.account_info().nickname();
    }
}

void GameSessionModel::setCharacterListFromResp(const PB::Game::FetchCharacterListResp& resp)
{
    characters.clear();
    characters.reserve(static_cast<size_t>(resp.characters_size()));

    for (int i = 0; i < resp.characters_size(); ++i)
        characters.push_back(characterFromProto(resp.characters(i)));

    if (selectedCharacterID == 0 && !characters.empty())
    {
        selectedCharacterID = characters.front().characterID;
    }
}

void GameSessionModel::appendFromCreateResp(const PB::Game::CreateCharacterResp& resp)
{
    if (!resp.has_character())
    {
        return;
    }

    CharacterModel cm = characterFromProto(resp.character());
    characters.push_back(cm);
    selectedCharacterID = cm.characterID;
}

void GameSessionModel::setSelectedFromSelectResp(const PB::Game::SelectCharacterResp& resp)
{
    if (resp.has_character())
    {
        selectedCharacter   = characterFromProto(resp.character());
        selectedCharacterID = selectedCharacter.characterID;
        const auto identity = party.begin(gameui::PartyPlayerId{account.playerID}, selectedCharacterID);
        if (resp.has_party())
        {
            if (auto state = gameui::partyStateFromInfo(resp.party()))
            {
                const bool belongsToIdentity = !gameui::partyActive(*state) ||
                    std::any_of(state->members.begin(), state->members.end(), [identity](const auto& member) {
                        return member.playerId == identity.playerId;
                    });
                if (belongsToIdentity)
                {
                    gameui::PartyStateError error;
                    party.receiveState(identity, std::move(*state), error);
                }
            }
        }
        if (CharacterModel* listed = findCharacter(selectedCharacter.characterID))
            *listed = selectedCharacter;
        gameui::FeatureProgressSync::instance().hydrateFromCharacter(resp.character());
    }

    selectedInventory.clear();
    if (!resp.has_inventory())
    {
        return;
    }

    const auto& inv = resp.inventory();
    selectedInventory.items.reserve(static_cast<size_t>(inv.items_size()));
    selectedInventory.equipments.reserve(static_cast<size_t>(inv.equipments_size()));
    selectedInventory.fashions.reserve(static_cast<size_t>(inv.fashions_size()));

    for (int i = 0; i < inv.items_size(); ++i)
    {
        const auto& it = inv.items(i);
        ItemModel item;
        item.id       = it.id();
        item.configID = it.config_id();
        item.count    = it.count();
        selectedInventory.items.push_back(item);
    }

    for (int i = 0; i < inv.equipments_size(); ++i)
        selectedInventory.equipments.push_back(equipmentFromProto(inv.equipments(i)));

    for (int i = 0; i < inv.fashions_size(); ++i)
        selectedInventory.fashions.push_back(fashionFromProto(inv.fashions(i)));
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
