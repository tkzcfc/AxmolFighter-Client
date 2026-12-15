#pragma once

#include "SkillLocalLogic.h"
#include "SkillTypes.h"

#include "net/game_types.pb.h"
#include "ui/progress/SkillSave.h"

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
    SkillLocalState(const SkillLocalState&) = delete;
    SkillLocalState& operator=(const SkillLocalState&) = delete;
    static SkillLocalState& instance();

    using ProfessionChangeCompletion = std::function<void(bool success, std::string_view error)>;
    using UpgradeCompletion = std::function<void(bool, const std::string&)>;

    void ensureUnlockedForProfession(int32_t professionId);
    void loadFromServer(const PB::Types::CharacterInfo& character);
    void persistToServer();

    void suspendSession() { m_save.suspendSession(); }
    void resetSession() { m_save.resetSession(); }
    void hydrateFromCharacter(const PB::Types::CharacterInfo& character);
    bool saving() const { return m_save.saving(); }
    bool resultUnknown() const { return m_save.resultUnknown(); }
    bool hasConflict() const { return m_save.hasConflict(); }
    void discardDraft() { m_save.discardDraft(); }
    std::optional<SkillSave::Retry> conflictAction() const { return m_save.conflictAction(); }
    std::optional<SkillSave::Retry> retryAction() const { return m_save.retryAction(); }
    void retryDraft() { m_save.retryDraft(); }
    std::shared_ptr<void> observe(std::function<void()> observer) { return m_save.observe(std::move(observer)); }
    std::string saveMessage() const { return m_save.message(); }

    void changeProfession(int32_t professionId, ProfessionChangeCompletion completion);

    int32_t professionId() const { return m_inv.professionId; }
    const std::unordered_map<int32_t, int32_t>& slotToLeaf() const { return m_inv.slotToLeaf; }
    const std::vector<game::model::SkillSlotModel>& confirmedSlots() const { return m_save.confirmedSlots(); }

    std::vector<SkillLeafState> listLeaves() const;
    std::vector<SkillLeafState> allLeaves() const;
    const SkillLeafState* findLeaf(int32_t leafId) const;
    SkillUpgradeState upgradeState(int32_t leafId) const;
    // 每次调用恰好通知一次；仅成功升级返回 true。code=7 刷新权威等级后返回 false。
    void upgradeLeaf(int32_t leafId, UpgradeCompletion onComplete);
    bool upgradePending() const { return m_save.pendingLeaf() != 0; }

    const SkillSlotSaveState& slotSaveState() const { return m_save.slotState(); }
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
    friend class SkillSave;
    void loadFromServer(const PB::Types::CharacterInfo& character, bool hydrate);

    skill_local::Inventory m_inv;
    SkillSave m_save{*this};
};

}  // namespace gameui
