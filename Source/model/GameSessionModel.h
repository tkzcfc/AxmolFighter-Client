#pragma once

#include <vector>
#include <string>

#include "ServerConfigModel.h"
#include "AccountModel.h"
#include "CharacterModel.h"
#include "InventoryModel.h"
#include "StorySeen.h"
#include "ui/party/PartySession.h"

namespace PB::Game
{
class LoginResp;
class FetchCharacterListResp;
class CreateCharacterResp;
class SelectCharacterResp;
}  // namespace PB::Game

namespace game::model
{

class GameSessionModel
{
public:
    ServerConfigModel serverConfig;  // 服务器配置（如最大角色数）
    AccountModel account;            // 当前登录的账号信息

    std::vector<CharacterModel> characters;  // 账号下所有角色列表
    int64_t selectedCharacterID = 0;         // 服务端已确认的角色，列表预选不写入

    CharacterModel selectedCharacter;  // 选中的角色详细信息
    InventoryModel selectedInventory;  // 选中角色的背包（装备+物品）
    gameui::PartySession party;

    void clear();

    // 登录和选角校验失败时保留整个旧快照，包括队伍会话代次。
    bool setFromLoginResp(const PB::Game::LoginResp& resp, const std::string& accountName);
    // 仅接纳完整有效的列表或新角色，成功也不改变已确认的选角。
    bool setCharacterListFromResp(const PB::Game::FetchCharacterListResp& resp);
    bool appendFromCreateResp(const PB::Game::CreateCharacterResp& resp);
    bool setSelectedFromSelectResp(const PB::Game::SelectCharacterResp& resp, int64_t expectedCharacterId);

    // 切职成功后写回当前角色与列表中的对应项。
    void applyConfirmedProfession(int32_t professionId, const std::vector<SkillSlotModel>& slots);
    // 仅当前角色/职业可接纳升级确认，同时更新选角列表缓存。
    bool applyConfirmedSkillLevel(int64_t characterId, int32_t professionId, int32_t leafId, int32_t level);
    // 选中角色详情收到服务端已看集合后替换本地缓存；离线调用方应传 Unavailable。
    void applySelectedStorySeen(std::vector<StoryId> storyIds, StorySeenPersistence persistence);
    // 仅服务端确认后的剧情完成可写入本地已看集合，并同步选角列表缓存。
    bool applyConfirmedStorySeen(StoryId storyId);

    CharacterModel* findCharacter(int64_t characterID);
};

}  // namespace game::model
