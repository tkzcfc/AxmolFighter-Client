#pragma once

#include "SkillTypes.h"

#include "model/CharacterModel.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace mugen::conf
{
struct SkillLeafConfig;
}

namespace gameui::skill_local
{

// 当前职业链全部条目与装配；等级映射保留该角色其他职业的数据。
struct Inventory
{
    int64_t characterId  = 0;
    int32_t professionId = 0;
    int32_t roleLevel    = 1;
    std::unordered_map<int32_t, int32_t> skillLevels;
    // 条目 id → 状态。
    std::unordered_map<int32_t, SkillLeafState> leaves;
    // HotbarSlotId → 条目 id。
    std::unordered_map<int32_t, int32_t> slotToLeaf;
};

void reset(Inventory& inv);
// 按当前职业链播种全部已学条目和默认装配栏，保留角色等级与技能等级。
bool seedProfession(Inventory& inv, int32_t professionId, std::string& error);
// 空 slots 表示无存档自定义，保留当前装配。非空必须完整覆盖全部 hotbar_slot。失败不改栏位。
bool applyServerSlots(Inventory& inv, const std::vector<game::model::SkillSlotModel>& slots, std::string& error);
// 切职成功后原子替换学习条目与栏位；slots 必须完整覆盖全部 hotbar_slot。失败不改 inv。
bool applyConfirmedProfession(Inventory& inv, int32_t professionId,
                              const std::vector<game::model::SkillSlotModel>& slots, std::string& error);
// 选角装载：先清空旧角色库存，再按本角色 profession+slots 重建。失败时 inv 保持空。
bool loadForCharacter(Inventory& inv, int64_t characterId, int32_t professionId,
                       const std::vector<game::model::SkillSlotModel>& slots, std::string& error,
                       const std::unordered_map<int32_t, int32_t>& skillLevels = {}, int32_t roleLevel = 1);

// listLeaves 保持只列可装配主动条目的原契约。
std::vector<SkillLeafState> listLeaves(const Inventory& inv);
std::vector<SkillLeafState> allLeaves(const Inventory& inv);
const SkillLeafState* findLeaf(const Inventory& inv, int32_t leafId);
// UI 查询与请求前校验共用的唯一升级规则；不修改状态，不计入溢出等级。
SkillUpgradeState queryUpgradeState(const mugen::conf::SkillLeafConfig& leaf, int32_t level,
                                   int32_t roleLevel, bool pending = false);
SkillUpgradeState upgradeState(const Inventory& inv, int32_t leafId, int32_t roleLevel, bool pending = false);
// 仅提交匹配角色/职业且恰好 +1 的服务器确认。
bool applyConfirmedUpgrade(Inventory& inv, int64_t characterId, int32_t professionId,
                           int32_t leafId, int32_t expectedLevel, int32_t level, std::string& error);
// expected_level 过期时接纳服务器权威等级，不把刷新计作本次升级成功。
bool applyAuthoritativeLevel(Inventory& inv, int64_t characterId, int32_t professionId,
                             int32_t leafId, int32_t level, std::string& error);
std::vector<SkillSlotBinding> slotBindings(const Inventory& inv);
std::vector<game::model::SkillSlotModel> snapshotSlots(const Inventory& inv);
int32_t leafInSlot(const Inventory& inv, mugen::conf::HotbarSlotId slot);
bool assignSlot(Inventory& inv, mugen::conf::HotbarSlotId slot, int32_t leafId);
void clearSlot(Inventory& inv, mugen::conf::HotbarSlotId slot);
bool resetSlotsToDefault(Inventory& inv, std::string& error);

}  // namespace gameui::skill_local
