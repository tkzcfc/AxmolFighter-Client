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
    std::string error;
    if (!skill_local::seedProfession(next, professionId, error))
    {
        AXLOGE("SkillLocalState: {}", error);
        return;
    }
    m_inv = std::move(next);
    AXLOGI("SkillLocalState: unlocked {} hotbar leaves for profession {}", m_inv.leaves.size(), professionId);
}

std::vector<SkillLeafState> SkillLocalState::listLeaves() const
{
    return skill_local::listLeaves(m_inv);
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
    if (!skill_local::assignSlot(m_inv, slot, leafId))
        return;
    AXLOGI("SkillLocalState: slot {} <- leaf {}", static_cast<int>(slot), leafId);
    persistToServer();
}

void SkillLocalState::clearSlot(mugen::conf::HotbarSlotId slot)
{
    skill_local::clearSlot(m_inv, slot);
    persistToServer();
}

void SkillLocalState::resetSlotsToDefault()
{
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
                                       slotsFromCharacter(character), error))
    {
        AXLOGE("SkillLocalState: {}", error);
        return;
    }
    AXLOGI("SkillLocalState: loaded character {} profession {} with {} hotbar leaves",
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
    applyConfirmedToSession(professionId, skill_local::snapshotSlots(m_inv));
    return true;
}

void SkillLocalState::changeProfession(int32_t professionId, ProfessionChangeCompletion completion)
{
    FeatureProgressSync::instance().changeProfession(professionId, std::move(completion));
}

}  // namespace gameui
