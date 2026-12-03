#include "SkillLocalState.h"

#include "AppContext.h"
#include "model/GameSessionModel.h"
#include "ui/progress/FeatureProgressSync.h"

namespace gameui
{
namespace
{

std::vector<game::model::SkillSlotModel> slotsFromCharacter(const PB::Types::CharacterInfo& character)
{
    std::vector<game::model::SkillSlotModel> slots;
    slots.reserve(static_cast<size_t>(character.skill_slots_size()));
    for (int i = 0; i < character.skill_slots_size(); ++i)
    {
        const auto& s = character.skill_slots(i);
        slots.push_back({s.slot(), s.leaf_id()});
    }
    return slots;
}

std::unordered_map<int32_t, int32_t> levelsFromCharacter(const PB::Types::CharacterInfo& character)
{
    std::unordered_map<int32_t, int32_t> levels;
    for (const auto& entry : character.skill_levels())
        levels[entry.leaf_id()] = entry.level();
    return levels;
}

}  // namespace

SkillLocalState::~SkillLocalState()
{
    cancelUpgrade("会话已结束");
}

void SkillLocalState::cancelUpgrade(const std::string& reason)
{
    ++m_upgradeEpoch;
    m_pendingUpgradeLeaf = 0;
    auto completion = std::move(m_upgradeCompletion);
    m_upgradeCompletion = {};
    if (completion)
        completion(false, reason);
}

SkillLocalState& SkillLocalState::instance()
{
    auto* p = AppContext::get().skillLocalState();
    AXASSERT(p, "SkillLocalState not owned by AppContext");
    return *p;
}

void SkillLocalState::ensureUnlockedForProfession(int32_t professionId)
{
    int64_t characterId = 0;
    if (auto* session = AppContext::get().gameSession())
        characterId = session->selectedCharacter.characterID;
    if (m_inv.characterId == characterId && m_inv.professionId == professionId && !m_inv.leaves.empty())
        return;
    skill_local::Inventory next;
    next.characterId = characterId;
    if (auto* session = AppContext::get().gameSession())
    {
        next.skillLevels = session->selectedCharacter.skillLevels;
        next.roleLevel = session->selectedCharacter.level;
    }
    std::string error;
    if (!skill_local::seedProfession(next, professionId, error))
    {
        AXLOGE("SkillLocalState: {}", error);
        return;
    }
    m_inv = std::move(next);
    m_confirmedSlots = skill_local::snapshotSlots(m_inv);
    m_slotSaveState = {};
    cancelUpgrade("当前角色或职业已切换");
    AXLOGI("SkillLocalState: learned {} leaves for profession {}", m_inv.leaves.size(), professionId);
}

std::vector<SkillLeafState> SkillLocalState::listLeaves() const
{
    return skill_local::listLeaves(m_inv);
}

std::vector<SkillLeafState> SkillLocalState::allLeaves() const
{
    return skill_local::allLeaves(m_inv);
}

SkillUpgradeState SkillLocalState::upgradeState(int32_t leafId) const
{
    const auto* session = AppContext::get().gameSession();
    const int32_t roleLevel = session ? session->selectedCharacter.level : m_inv.roleLevel;
    auto state = skill_local::upgradeState(m_inv, leafId, roleLevel, m_pendingUpgradeLeaf == leafId && leafId != 0);
    if (m_pendingUpgradeLeaf != 0 && m_pendingUpgradeLeaf != leafId)
    {
        state.canUpgrade = false;
        state.reason = "其他技能升级中";
    }
    if (!session || m_inv.characterId == 0 || session->selectedCharacter.characterID != m_inv.characterId ||
        session->selectedCharacter.professionId != m_inv.professionId)
    {
        state.canUpgrade = false;
        state.reason = "请先选择角色";
    }
    else if (FeatureProgressSync::instance().professionChangePending())
    {
        state.canUpgrade = false;
        state.reason = "职业切换中";
    }
    return state;
}

void SkillLocalState::upgradeLeaf(int32_t leafId, UpgradeCompletion onComplete)
{
    const auto state = upgradeState(leafId);
    if (!state.canUpgrade)
    {
        if (onComplete)
            onComplete(false, state.reason);
        return;
    }
    const uint64_t epoch = ++m_upgradeEpoch;
    const int64_t characterId = m_inv.characterId;
    const int32_t professionId = m_inv.professionId;
    m_pendingUpgradeLeaf = leafId;
    m_upgradeCompletion = std::move(onComplete);
    FeatureProgressSync::instance().upgradeSkill(
        leafId, professionId, state.level,
        [this, epoch, characterId, professionId, leafId, expectedLevel = state.level](
            bool success, int32_t level, const std::string& reason) {
        if (epoch != m_upgradeEpoch)
            return;  // 换角/切职时已结束旧回调，迟到响应不再次通知。
        std::string result = reason;
        auto* session = AppContext::get().gameSession();
        if (!session || session->selectedCharacter.characterID != characterId ||
            session->selectedCharacter.professionId != professionId)
        {
            success = false;
            level = 0;
            result = "当前角色或职业已切换";
        }
        if (success || level > 0)
        {
            std::string error;
            const bool committed = success
                ? skill_local::applyConfirmedUpgrade(m_inv, characterId, professionId, leafId, expectedLevel, level, error)
                : skill_local::applyAuthoritativeLevel(m_inv, characterId, professionId, leafId, level, error);
            if (committed)
                session->applyConfirmedSkillLevel(characterId, professionId, leafId, level);
            else
            {
                success = false;
                AXLOGE("SkillLocalState: {}", error);
                result = "技能升级确认无效";
            }
        }
        m_pendingUpgradeLeaf = 0;
        auto completion = std::move(m_upgradeCompletion);
        m_upgradeCompletion = {};
        if (completion)
            completion(success, result);
    });
}

const SkillLeafState* SkillLocalState::findLeaf(int32_t leafId) const
{
    return skill_local::findLeaf(m_inv, leafId);
}

std::vector<SkillSlotBinding> SkillLocalState::slotBindings() const
{
    return skill_local::slotBindings(m_inv);
}

int32_t SkillLocalState::leafInSlot(mugen::conf::HotbarSlotId slot) const
{
    return skill_local::leafInSlot(m_inv, slot);
}

void SkillLocalState::assignSlot(mugen::conf::HotbarSlotId slot, int32_t leafId)
{
    if (FeatureProgressSync::instance().professionChangePending())
        return;
    if (!skill_local::assignSlot(m_inv, slot, leafId))
        return;
    AXLOGI("SkillLocalState: slot {} <- leaf {}", static_cast<int>(slot), leafId);
    persistToServer();
}

void SkillLocalState::clearSlot(mugen::conf::HotbarSlotId slot)
{
    if (FeatureProgressSync::instance().professionChangePending())
        return;
    skill_local::clearSlot(m_inv, slot);
    persistToServer();
}

void SkillLocalState::resetSlotsToDefault()
{
    if (FeatureProgressSync::instance().professionChangePending())
        return;
    std::string error;
    if (!skill_local::resetSlotsToDefault(m_inv, error))
    {
        AXLOGE("SkillLocalState: {}", error);
        return;
    }
    persistToServer();
}

void SkillLocalState::loadFromServer(const PB::Types::CharacterInfo& character)
{
    std::string error;
    if (!skill_local::loadForCharacter(m_inv, character.character_id(), character.profession_id(),
                                        slotsFromCharacter(character), error,
                                        levelsFromCharacter(character), character.level()))
    {
        AXLOGE("SkillLocalState: {}", error);
        m_confirmedSlots.clear();
        m_slotSaveState = {};
        cancelUpgrade("角色技能数据无效");
        return;
    }
    m_confirmedSlots = skill_local::snapshotSlots(m_inv);
    m_slotSaveState = {};
    cancelUpgrade("当前角色或职业已切换");
    AXLOGI("SkillLocalState: loaded character {} profession {} with {} learned leaves",
           m_inv.characterId, m_inv.professionId, m_inv.leaves.size());
}

void SkillLocalState::persistToServer()
{
    if (m_inv.professionId <= 0)
    {
        AXLOGE("SkillLocalState: skip skill slot sync, profession unset");
        return;
    }
    FeatureProgressSync::instance().syncSkillSlots();
}

void SkillLocalState::applyConfirmedToSession(int32_t professionId,
                                              const std::vector<game::model::SkillSlotModel>& slots)
{
    auto* session = AppContext::get().gameSession();
    if (!session)
        return;
    session->applyConfirmedProfession(professionId, slots);
}

bool SkillLocalState::commitConfirmedProfession(int32_t professionId,
                                                const std::vector<game::model::SkillSlotModel>& slots,
                                                std::string& error)
{
    skill_local::Inventory next = m_inv;
    if (!skill_local::applyConfirmedProfession(next, professionId, slots, error))
        return false;
    m_inv = std::move(next);
    m_confirmedSlots = skill_local::snapshotSlots(m_inv);
    m_slotSaveState = {};
    applyConfirmedToSession(professionId, skill_local::snapshotSlots(m_inv));
    cancelUpgrade("当前角色或职业已切换");
    return true;
}

void SkillLocalState::beginSlotSave()
{
    m_slotSaveState.pending = true;
    m_slotSaveState.saved = false;
    m_slotSaveState.reason = "保存中";
    ++m_slotSaveState.revision;
}

void SkillLocalState::finishSlotSave(bool success, const std::vector<game::model::SkillSlotModel>& slots,
                                    bool morePending, const std::string& reason)
{
    if (success)
    {
        m_confirmedSlots = slots;
        applyConfirmedToSession(m_inv.professionId, slots);
    }
    else
    {
        std::string error;
        if (!skill_local::applyServerSlots(m_inv, m_confirmedSlots, error))
            AXLOGE("SkillLocalState: failed to restore confirmed slots: {}", error);
    }
    m_slotSaveState.pending = success && morePending;
    m_slotSaveState.saved = success && !morePending;
    m_slotSaveState.reason = success ? (morePending ? "保存中" : "已保存") : reason;
    ++m_slotSaveState.revision;
}

void SkillLocalState::changeProfession(int32_t professionId, ProfessionChangeCompletion completion)
{
    FeatureProgressSync::instance().changeProfession(professionId, std::move(completion));
}

}  // namespace gameui
