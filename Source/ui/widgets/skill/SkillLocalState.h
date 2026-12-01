#pragma once

#include "SkillTypes.h"

#include "net/game_types.pb.h"

#include <unordered_map>
#include <vector>

namespace gameui
{

// Dev/cheat local skill inventory: unlock-all leaves for occupation, free slot loadout.
class SkillLocalState
{
public:
    SkillLocalState() = default;
    static SkillLocalState& instance();

    void ensureUnlockedForOccupation(int32_t occupation);
    void loadFromServer(int32_t occupation, const PB::Types::CharacterInfo& character);
    void persistToServer();

    std::vector<SkillLeafState> listLeaves() const;
    const SkillLeafState* findLeaf(int32_t leafId) const;

    // 按 hotbar_slot 表顺序列出全部装配栏位的当前绑定。
    std::vector<SkillSlotBinding> slotBindings() const;
    // 栏位当前装配的条目；空栏位返回 0。
    int32_t leafInSlot(mugen::conf::HotbarSlotId slot) const;
    // 把条目装入栏位；同一条目只占一个栏位。
    void assignSlot(mugen::conf::HotbarSlotId slot, int32_t leafId);
    // 清空栏位。
    void clearSlot(mugen::conf::HotbarSlotId slot);
    // 恢复为职业默认装配（default_loadout）。
    void resetSlotsToDefault();

private:
    // 列出可装入装配栏的条目：基础职业链已学会、主动、非固定动作。
    void seedLeaves(int32_t occupation);
    // 按 default_loadout 填充装配栏。
    void seedSlotsFromDefaultLoadout(int32_t occupation);

    int32_t m_seededOccupation = -1;
    // 条目 id → 状态。
    std::unordered_map<int32_t, SkillLeafState> m_leaves;
    // HotbarSlotId → 条目 id。
    std::unordered_map<int32_t, int32_t> m_slotToLeaf;
};

}  // namespace gameui
