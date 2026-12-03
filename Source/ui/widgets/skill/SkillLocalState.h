#pragma once

#include "SkillLocalLogic.h"
#include "SkillTypes.h"

#include "net/game_types.pb.h"

#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace gameui
{

// 当前职业的本地技能库存：按 profession 链学习条目，装配栏来自服务端确认或该职业默认。
class SkillLocalState
{
public:
    SkillLocalState() = default;
    static SkillLocalState& instance();

    using ProfessionChangeCompletion = std::function<void(bool success, std::string_view error)>;

    void ensureUnlockedForProfession(int32_t professionId);
    void loadFromServer(const PB::Types::CharacterInfo& character);
    void persistToServer();

    // 转发给 FeatureProgressSync::changeProfession（切职单一入口）。
    void changeProfession(int32_t professionId, ProfessionChangeCompletion completion);

    // 切职 RPC 成功后原子替换库存并写回 session。失败不改本地状态。
    bool commitConfirmedProfession(int32_t professionId, const std::vector<game::model::SkillSlotModel>& slots,
                                   std::string& error);

    int32_t professionId() const { return m_inv.professionId; }
    const std::unordered_map<int32_t, int32_t>& slotToLeaf() const { return m_inv.slotToLeaf; }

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
    // 恢复为当前职业默认装配（default_loadout）。
    void resetSlotsToDefault();

private:
    void applyConfirmedToSession(int32_t professionId, const std::vector<game::model::SkillSlotModel>& slots);

    skill_local::Inventory m_inv;
};

}  // namespace gameui
