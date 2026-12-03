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
    ~SkillLocalState();
    SkillLocalState(const SkillLocalState&) = delete;
    SkillLocalState& operator=(const SkillLocalState&) = delete;
    static SkillLocalState& instance();

    using ProfessionChangeCompletion = std::function<void(bool success, std::string_view error)>;
    using UpgradeCompletion = std::function<void(bool, const std::string&)>;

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
    std::vector<SkillLeafState> allLeaves() const;
    const SkillLeafState* findLeaf(int32_t leafId) const;
    SkillUpgradeState upgradeState(int32_t leafId) const;
    // 每次调用恰好通知一次；仅成功升级返回 true。code=7 刷新权威等级后返回 false。
    void upgradeLeaf(int32_t leafId, UpgradeCompletion onComplete);
    bool upgradePending() const { return m_pendingUpgradeLeaf != 0; }

    const SkillSlotSaveState& slotSaveState() const { return m_slotSaveState; }
    // 同步器只在本次角色/职业上下文中调用；失败恢复最近确认快照。
    void beginSlotSave();
    void finishSlotSave(bool success, const std::vector<game::model::SkillSlotModel>& slots,
                        bool morePending, const std::string& reason);
    int64_t characterId() const { return m_inv.characterId; }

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
    void cancelUpgrade(const std::string& reason);

    skill_local::Inventory m_inv;
    std::vector<game::model::SkillSlotModel> m_confirmedSlots;
    SkillSlotSaveState m_slotSaveState;
    uint64_t m_upgradeEpoch = 0;
    int32_t m_pendingUpgradeLeaf = 0;
    UpgradeCompletion m_upgradeCompletion;
};

}  // namespace gameui
