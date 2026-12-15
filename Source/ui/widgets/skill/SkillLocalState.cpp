#include "SkillLocalState.h"

#include "AppContext.h"
#include "model/GameSessionModel.h"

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
    m_save.loaded(false, false);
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
    auto state = skill_local::upgradeState(m_inv, leafId, roleLevel, leafId != 0 && m_save.pendingLeaf() == leafId);
    if (auto reason = m_save.blockedReason(); !state.pending && !reason.empty())
    {
        state.canUpgrade = false;
        state.reason = std::move(reason);
    }
    return state;
}

void SkillLocalState::upgradeLeaf(int32_t leafId, UpgradeCompletion completion)
{
    m_save.upgradeLeaf(leafId, std::move(completion));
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
    if (!m_save.canEditSlots())
        return;
    if (!skill_local::assignSlot(m_inv, slot, leafId))
        return;
    AXLOGI("SkillLocalState: slot {} <- leaf {}", static_cast<int>(slot), leafId);
    persistToServer();
}

void SkillLocalState::clearSlot(mugen::conf::HotbarSlotId slot)
{
    if (!m_save.canEditSlots())
        return;
    skill_local::clearSlot(m_inv, slot);
    persistToServer();
}

void SkillLocalState::resetSlotsToDefault()
{
    if (!m_save.canEditSlots())
        return;
    std::string error;
    if (!skill_local::resetSlotsToDefault(m_inv, error))
    {
        AXLOGE("SkillLocalState: {}", error);
        return;
    }
    persistToServer();
}

void SkillLocalState::hydrateFromCharacter(const PB::Types::CharacterInfo& character)
{
    auto* session = AppContext::get().gameSession();
    if (!session || character.character_id() <= 0 || character.character_id() != session->selectedCharacterID ||
        character.character_id() != session->selectedCharacter.characterID ||
        character.profession_id() != session->selectedCharacter.professionId)
        return;
    const auto identity = session->party.identity();
    if (identity.characterId != character.character_id() || !session->party.matches(identity) || m_save.hydrated(identity))
        return;
    loadFromServer(character, true);
}

void SkillLocalState::loadFromServer(const PB::Types::CharacterInfo& character)
{
    loadFromServer(character, false);
}

void SkillLocalState::loadFromServer(const PB::Types::CharacterInfo& character, bool hydrate)
{
    // 装载失败时仍需保留待核对的编辑，等下一份有效的权威数据。
    skill_local::Inventory next;
    std::string error;
    if (!skill_local::loadForCharacter(next, character.character_id(), character.profession_id(),
                                        slotsFromCharacter(character), error,
                                        levelsFromCharacter(character), character.level()))
    {
        AXLOGE("SkillLocalState: {}", error);
        return;
    }
    m_inv = std::move(next);
    m_save.loaded(hydrate, character.skill_slots_size() == 0);
}

void SkillLocalState::persistToServer()
{
    m_save.saveSlots();
}

void SkillLocalState::changeProfession(int32_t professionId, ProfessionChangeCompletion completion)
{
    m_save.changeProfession(professionId, std::move(completion));
}

}  // namespace gameui
