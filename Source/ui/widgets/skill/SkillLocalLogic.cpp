#include "SkillLocalLogic.h"

#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/tables/SkillTables.h"

#include <algorithm>
#include <string>
#include <unordered_set>
#include <utility>

namespace gameui::skill_local
{
namespace
{

const mugen::conf::ProfessionConfig* findProfession(int32_t professionId)
{
    return mugen::conf::Config::instance().find<mugen::conf::ProfessionConfig>(professionId);
}

bool fillLeaves(Inventory& inv, int32_t professionId, std::string& error)
{
    const auto& config = mugen::conf::Config::instance();
    const auto profession = static_cast<mugen::conf::ProfessionId>(professionId);
    for (const mugen::conf::SkillLeafId leafId : mugen::profession::learnedLeafIds(profession))
    {
        const auto* leaf = config.find<mugen::conf::SkillLeafConfig>(static_cast<int32_t>(leafId));
        if (!leaf)
        {
            error = "learned leaf is missing from skill_leaf";
            return false;
        }
        if (leaf->activation != mugen::conf::EnumSkillActivation::Active ||
            leaf->basicAction != mugen::conf::EnumBasicAction::None)
            continue;
        if (leaf->skillId <= 0)
        {
            error = "active leaf has no skill id";
            return false;
        }
        const int32_t id = static_cast<int32_t>(leafId);
        auto& st    = inv.leaves[id];
        st.leafId   = id;
        st.skillId  = leaf->skillId;
        st.unlocked = true;
    }
    return true;
}

bool fillDefaultSlots(Inventory& inv, int32_t professionId, std::string& error)
{
    const auto& config = mugen::conf::Config::instance();
    const auto* defaults =
        config.find<mugen::conf::DefaultLoadoutConfig>(professionId);
    if (!defaults)
    {
        error = "profession has no default loadout";
        return false;
    }
    const auto& slots = config.table<mugen::conf::HotbarSlotConfig>();
    if (defaults->hotbarLeafIds.size() != slots.size())
    {
        error = "default loadout hotbar length mismatch";
        return false;
    }
    inv.slotToLeaf.clear();
    for (size_t i = 0; i < slots.size(); ++i)
        if (defaults->hotbarLeafIds[i] != mugen::conf::SkillLeafId::None)
            inv.slotToLeaf[static_cast<int32_t>(slots[i].id)] = static_cast<int32_t>(defaults->hotbarLeafIds[i]);
    return true;
}

}  // namespace

void reset(Inventory& inv)
{
    inv = {};
}

bool seedProfession(Inventory& inv, int32_t professionId, std::string& error)
{
    error.clear();
    if (professionId <= 0 || !findProfession(professionId))
    {
        error = "unknown profession";
        return false;
    }
    Inventory next;
    next.characterId  = inv.characterId;
    next.professionId = professionId;
    if (!fillLeaves(next, professionId, error))
        return false;
    if (!fillDefaultSlots(next, professionId, error))
        return false;
    inv = std::move(next);
    return true;
}

bool applyServerSlots(Inventory& inv, const std::vector<game::model::SkillSlotModel>& slots, std::string& error)
{
    error.clear();
    if (slots.empty())
        return true;

    const auto& slotRows = mugen::conf::Config::instance().table<mugen::conf::HotbarSlotConfig>();
    std::unordered_map<int32_t, int32_t> next;
    std::unordered_set<int32_t> seenSlots;
    std::unordered_set<int32_t> seenLeaves;
    for (const auto& s : slots)
    {
        const int32_t slot   = s.slot;
        const int32_t leafId = s.leafId;
        bool knownSlot       = false;
        for (const auto& row : slotRows)
        {
            if (static_cast<int32_t>(row.id) == slot)
            {
                knownSlot = true;
                break;
            }
        }
        if (!knownSlot)
        {
            error = "unknown skill slot";
            return false;
        }
        if (!seenSlots.insert(slot).second)
        {
            error = "duplicate skill slot";
            return false;
        }
        if (leafId < 0)
        {
            error = "negative leaf id in skill slot";
            return false;
        }
        if (leafId == 0)
            continue;
        if (!findLeaf(inv, leafId))
        {
            error = "unknown leaf in skill slot";
            return false;
        }
        if (!seenLeaves.insert(leafId).second)
        {
            error = "duplicate leaf in skill slots";
            return false;
        }
        next[slot] = leafId;
    }
    if (seenSlots.size() != slotRows.size())
    {
        error = "incomplete skill slot coverage";
        return false;
    }
    inv.slotToLeaf = std::move(next);
    return true;
}

bool applyConfirmedProfession(Inventory& inv, int32_t professionId,
                              const std::vector<game::model::SkillSlotModel>& slots, std::string& error)
{
    error.clear();
    const auto& slotRows = mugen::conf::Config::instance().table<mugen::conf::HotbarSlotConfig>();
    if (slots.size() != slotRows.size())
    {
        error = "incomplete skill slot coverage";
        return false;
    }
    Inventory next;
    next.characterId = inv.characterId;
    if (!seedProfession(next, professionId, error))
        return false;
    if (!applyServerSlots(next, slots, error))
        return false;
    inv = std::move(next);
    return true;
}

bool loadForCharacter(Inventory& inv, int64_t characterId, int32_t professionId,
                      const std::vector<game::model::SkillSlotModel>& slots, std::string& error)
{
    reset(inv);
    Inventory next;
    next.characterId = characterId;
    if (!seedProfession(next, professionId, error))
        return false;
    if (!applyServerSlots(next, slots, error))
        return false;
    inv = std::move(next);
    return true;
}

std::vector<SkillLeafState> listLeaves(const Inventory& inv)
{
    std::vector<SkillLeafState> out;
    out.reserve(inv.leaves.size());
    for (const auto& [_, st] : inv.leaves)
        out.push_back(st);
    std::sort(out.begin(), out.end(), [](const SkillLeafState& a, const SkillLeafState& b) {
        return a.leafId < b.leafId;
    });
    return out;
}

const SkillLeafState* findLeaf(const Inventory& inv, int32_t leafId)
{
    auto it = inv.leaves.find(leafId);
    return it == inv.leaves.end() ? nullptr : &it->second;
}

std::vector<SkillSlotBinding> slotBindings(const Inventory& inv)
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
        b.label = std::to_string(slot.page) + "-" + std::to_string(pageIndex);
        auto it = inv.slotToLeaf.find(static_cast<int32_t>(slot.id));
        if (it != inv.slotToLeaf.end())
        {
            b.leafId = it->second;
            if (const auto* leaf = findLeaf(inv, b.leafId))
                b.skillId = leaf->skillId;
        }
        out.push_back(std::move(b));
    }
    return out;
}

std::vector<game::model::SkillSlotModel> snapshotSlots(const Inventory& inv)
{
    std::vector<game::model::SkillSlotModel> out;
    for (const auto& b : slotBindings(inv))
        out.push_back({static_cast<int32_t>(b.slot), b.leafId});
    return out;
}

int32_t leafInSlot(const Inventory& inv, mugen::conf::HotbarSlotId slot)
{
    auto it = inv.slotToLeaf.find(static_cast<int32_t>(slot));
    return it == inv.slotToLeaf.end() ? 0 : it->second;
}

bool assignSlot(Inventory& inv, mugen::conf::HotbarSlotId slot, int32_t leafId)
{
    if (leafId <= 0 || !findLeaf(inv, leafId))
        return false;
    for (auto it = inv.slotToLeaf.begin(); it != inv.slotToLeaf.end();)
    {
        if (it->second == leafId)
            it = inv.slotToLeaf.erase(it);
        else
            ++it;
    }
    inv.slotToLeaf[static_cast<int32_t>(slot)] = leafId;
    return true;
}

void clearSlot(Inventory& inv, mugen::conf::HotbarSlotId slot)
{
    inv.slotToLeaf.erase(static_cast<int32_t>(slot));
}

bool resetSlotsToDefault(Inventory& inv, std::string& error)
{
    if (inv.professionId <= 0)
    {
        error = "unknown profession";
        return false;
    }
    return fillDefaultSlots(inv, inv.professionId, error);
}

}  // namespace gameui::skill_local
