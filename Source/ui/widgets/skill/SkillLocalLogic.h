#pragma once

#include "SkillTypes.h"

#include "model/CharacterModel.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace gameui::skill_local
{

// 当前角色当前职业的可装配条目与栏位绑定；换角/切职时整体替换。
struct Inventory
{
    int64_t characterId  = 0;
    int32_t professionId = 0;
    // 条目 id → 状态。
    std::unordered_map<int32_t, SkillLeafState> leaves;
    // HotbarSlotId → 条目 id。
    std::unordered_map<int32_t, int32_t> slotToLeaf;
};

void reset(Inventory& inv);
// 按当前职业链播种已学主动条目和默认装配栏。失败不改 inv，error 为英文。
bool seedProfession(Inventory& inv, int32_t professionId, std::string& error);
// 空 slots 表示无存档自定义，保留当前装配。非空必须完整覆盖全部 hotbar_slot。失败不改栏位。
bool applyServerSlots(Inventory& inv, const std::vector<game::model::SkillSlotModel>& slots, std::string& error);
// 切职成功后原子替换学习条目与栏位；slots 必须完整覆盖全部 hotbar_slot。失败不改 inv。
bool applyConfirmedProfession(Inventory& inv, int32_t professionId,
                              const std::vector<game::model::SkillSlotModel>& slots, std::string& error);
// 选角装载：先清空旧角色库存，再按本角色 profession+slots 重建。失败时 inv 保持空。
bool loadForCharacter(Inventory& inv, int64_t characterId, int32_t professionId,
                      const std::vector<game::model::SkillSlotModel>& slots, std::string& error);

std::vector<SkillLeafState> listLeaves(const Inventory& inv);
const SkillLeafState* findLeaf(const Inventory& inv, int32_t leafId);
std::vector<SkillSlotBinding> slotBindings(const Inventory& inv);
std::vector<game::model::SkillSlotModel> snapshotSlots(const Inventory& inv);
int32_t leafInSlot(const Inventory& inv, mugen::conf::HotbarSlotId slot);
bool assignSlot(Inventory& inv, mugen::conf::HotbarSlotId slot, int32_t leafId);
void clearSlot(Inventory& inv, mugen::conf::HotbarSlotId slot);
bool resetSlotsToDefault(Inventory& inv, std::string& error);

}  // namespace gameui::skill_local
