#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "EquipmentModel.h"
#include "StorySeen.h"

namespace game::model
{

struct DefaultSkinModel
{
    int32_t position     = 0;
    int32_t resFashionId = 0;
};

struct FashionModel
{
    int64_t id       = 0;
    int32_t configID = 0;
    int32_t position = 0;
    bool worn        = false;
};

struct SkillSlotModel
{
    int32_t slot   = 0;  // HotbarSlotId（hotbar_slot 表 id）
    int32_t leafId = 0;  // skill_leaf 表 id，0 表示空栏位
};

struct CharacterModel
{
    int64_t characterID = 0;  // 角色ID
    std::string name;         // 角色名
    int32_t classID = 0;      // 创角职业ID
    int32_t gender  = 0;      // 性别
    int32_t level   = 1;      // 等级
    int64_t exp     = 0;      // 经验值
    int64_t gold    = 0;      // 金币

    std::vector<DefaultSkinModel> defaultSkins;  // 创角默认外观
    std::vector<FashionModel> fashions;          // 拥有的全部装扮
    std::vector<EquipmentModel> equipments;      // 拥有+穿上的全部装备
    int32_t armamentAppearanceId = 0;            // 当前武装外观 config_id（0=职业默认武器）
    int32_t professionId         = 0;            // 当前职业（profession 表 id）
    std::vector<SkillSlotModel> skillSlots;      // 服务端确认的当前职业装配栏
    std::unordered_map<int32_t, int32_t> skillLevels;  // 全部职业的已保存等级；缺记录表示 Lv1
    StorySeenState storySeen;                    // 当前角色的剧情已看集合与持久化能力
};

}  // namespace game::model
