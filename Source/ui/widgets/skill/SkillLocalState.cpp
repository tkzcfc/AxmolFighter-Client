#include "SkillLocalState.h"

#include "AppContext.h"

#include "ui/progress/FeatureProgressSync.h"

#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/SkillTables.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/ProfessionRules.h"

#include <algorithm>
#include <fmt/format.h>
#include <unordered_set>

namespace gameui
{

SkillLocalState& SkillLocalState::instance()
{
    auto* p = AppContext::get().skillLocalState();
    AXASSERT(p, "SkillLocalState not owned by AppContext");
    return *p;
}

void SkillLocalState::seedLeaves(int32_t occupation)
{
    const auto cls = mugen::character_class::fromId(occupation);
    if (!cls)
    {
        AXLOGE("SkillLocalState: invalid occupation {}", occupation);
        return;
    }
    m_leaves.clear();
    const auto& config    = mugen::conf::Config::instance();
    const auto profession = mugen::profession::baseProfession(*cls).id;
    for (const mugen::conf::SkillLeafId leafId : mugen::profession::learnedLeafIds(profession))
    {
        const auto& leaf = config.getById<mugen::conf::SkillLeafConfig>(leafId);
        if (leaf.activation != mugen::conf::EnumSkillActivation::Active ||
            leaf.basicAction != mugen::conf::EnumBasicAction::None)
            continue;
        if (leaf.skillId <= 0)
        {
            AXLOGE("SkillLocalState: active leaf {} has no skill id", static_cast<int32_t>(leafId));
            continue;
        }
        const int32_t id = static_cast<int32_t>(leafId);
        auto& st    = m_leaves[id];
        st.leafId   = id;
        st.skillId  = leaf.skillId;
        st.unlocked = true;
    }
    AXLOGI("SkillLocalState: unlocked {} hotbar leaves for occupation {}", m_leaves.size(), occupation);
}

void SkillLocalState::seedSlotsFromDefaultLoadout(int32_t occupation)
{
    const auto cls = mugen::character_class::fromId(occupation);
    if (!cls)
    {
        AXLOGE("SkillLocalState: invalid occupation {}", occupation);
        return;
    }
    m_slotToLeaf.clear();
    const auto& config    = mugen::conf::Config::instance();
    const auto profession = mugen::profession::baseProfession(*cls).id;
    const auto& defaults  = config.getById<mugen::conf::DefaultLoadoutConfig>(profession);
    const auto& slots     = config.table<mugen::conf::HotbarSlotConfig>();
    for (size_t i = 0; i < slots.size(); ++i)
        if (defaults.hotbarLeafIds[i] != mugen::conf::SkillLeafId::None)
            m_slotToLeaf[static_cast<int32_t>(slots[i].id)] = static_cast<int32_t>(defaults.hotbarLeafIds[i]);
}

void SkillLocalState::ensureUnlockedForOccupation(int32_t occupation)
{
    if (m_seededOccupation == occupation && !m_leaves.empty())
        return;

    m_seededOccupation = occupation;
    seedLeaves(occupation);
    seedSlotsFromDefaultLoadout(occupation);
}

std::vector<SkillLeafState> SkillLocalState::listLeaves() const
{
    std::vector<SkillLeafState> out;
    out.reserve(m_leaves.size());
    for (const auto& [_, st] : m_leaves)
        out.push_back(st);
    std::sort(out.begin(), out.end(), [](const SkillLeafState& a, const SkillLeafState& b) {
        return a.leafId < b.leafId;
    });
    return out;
}

const SkillLeafState* SkillLocalState::findLeaf(int32_t leafId) const
{
    auto it = m_leaves.find(leafId);
    return it == m_leaves.end() ? nullptr : &it->second;
}

std::vector<SkillSlotBinding> SkillLocalState::slotBindings() const
{
    const auto& slots = mugen::conf::Config::instance().table<mugen::conf::HotbarSlotConfig>();
    std::vector<SkillSlotBinding> out;
    out.reserve(slots.size());
    int32_t pageIndex = 0;
    int32_t lastPage  = 0;
    for (const auto& slot : slots)
    {
        pageIndex = slot.page == lastPage ? pageIndex + 1 : 1;
        lastPage  = slot.page;
        SkillSlotBinding b;
        b.slot  = slot.id;
        b.page  = slot.page;
        b.label = fmt::format("{}-{}", slot.page, pageIndex);
        auto it = m_slotToLeaf.find(static_cast<int32_t>(slot.id));
        if (it != m_slotToLeaf.end())
        {
            b.leafId = it->second;
            if (const auto* leaf = findLeaf(b.leafId))
                b.skillId = leaf->skillId;
        }
        out.push_back(std::move(b));
    }
    return out;
}

int32_t SkillLocalState::leafInSlot(mugen::conf::HotbarSlotId slot) const
{
    auto it = m_slotToLeaf.find(static_cast<int32_t>(slot));
    return it == m_slotToLeaf.end() ? 0 : it->second;
}

void SkillLocalState::assignSlot(mugen::conf::HotbarSlotId slot, int32_t leafId)
{
    if (leafId <= 0 || !findLeaf(leafId))
        return;
    // One leaf per slot; also clear other slots that already hold this leaf.
    for (auto it = m_slotToLeaf.begin(); it != m_slotToLeaf.end();)
    {
        if (it->second == leafId)
            it = m_slotToLeaf.erase(it);
        else
            ++it;
    }
    m_slotToLeaf[static_cast<int32_t>(slot)] = leafId;
    AXLOGI("SkillLocalState: slot {} <- leaf {}", static_cast<int>(slot), leafId);
    persistToServer();
}

void SkillLocalState::clearSlot(mugen::conf::HotbarSlotId slot)
{
    m_slotToLeaf.erase(static_cast<int32_t>(slot));
    persistToServer();
}

void SkillLocalState::resetSlotsToDefault()
{
    if (m_seededOccupation > 0)
        seedSlotsFromDefaultLoadout(m_seededOccupation);
    persistToServer();
}

void SkillLocalState::loadFromServer(int32_t occupation, const PB::Types::CharacterInfo& character)
{
    ensureUnlockedForOccupation(occupation);
    if (character.skill_slots_size() == 0)
        return;

    const auto& slots = mugen::conf::Config::instance().table<mugen::conf::HotbarSlotConfig>();
    std::unordered_map<int32_t, int32_t> next;
    std::unordered_set<int32_t> seenSlots;
    std::unordered_set<int32_t> seenLeaves;
    for (const auto& s : character.skill_slots())
    {
        const int32_t slot   = s.slot();
        const int32_t leafId = s.leaf_id();
        bool knownSlot       = false;
        for (const auto& row : slots)
        {
            if (static_cast<int32_t>(row.id) == slot)
            {
                knownSlot = true;
                break;
            }
        }
        if (!knownSlot)
        {
            AXLOGE("SkillLocalState: rejecting skill slots, unknown slot {}", slot);
            return;
        }
        if (!seenSlots.insert(slot).second)
        {
            AXLOGE("SkillLocalState: rejecting skill slots, duplicate slot {}", slot);
            return;
        }
        if (leafId < 0)
        {
            AXLOGE("SkillLocalState: rejecting skill slots, negative leaf id {} in slot {}", leafId, slot);
            return;
        }
        if (leafId == 0)
            continue;
        if (!findLeaf(leafId))
        {
            AXLOGE("SkillLocalState: rejecting skill slots, unknown leaf {} in slot {}", leafId, slot);
            return;
        }
        if (!seenLeaves.insert(leafId).second)
        {
            AXLOGE("SkillLocalState: rejecting skill slots, duplicate leaf {} in slot {}", leafId, slot);
            return;
        }
        next[slot] = leafId;
    }
    m_slotToLeaf = std::move(next);
}

void SkillLocalState::persistToServer()
{
    FeatureProgressSync::instance().syncSkillSlots();
}

}  // namespace gameui
