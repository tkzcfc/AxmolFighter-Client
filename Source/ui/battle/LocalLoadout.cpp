#include "ui/battle/LocalLoadout.h"

#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/tables/ProfessionTables.h"
#include "mugen/sim/skill/LoadoutRules.h"

namespace gameui
{

std::optional<mugen::sim::PlayerSetup> makeProfessionPlayerSetup(int32_t classId, int32_t professionId)
{
    const auto cls = mugen::character_class::fromId(classId);
    if (!cls)
        return std::nullopt;
    const auto roleId = mugen::character_class::defaultRoleId(*cls);
    if (!roleId)
        return std::nullopt;
    const auto* profession =
        mugen::conf::Config::instance().find<mugen::conf::ProfessionConfig>(professionId);
    if (!profession || profession->baseClassId != *cls)
        return std::nullopt;
    return mugen::loadout::defaultSetup(*roleId, profession->id);
}

std::optional<mugen::sim::PlayerSetup> makeExplicitOfflinePlayerSetup(int32_t roleId)
{
    if (roleId <= 0)
        return std::nullopt;
    const auto cls = mugen::character_class::fromRoleId(roleId);
    if (!cls)
        return std::nullopt;
    if (!mugen::conf::Config::instance().find<mugen::conf::battle::RoleDef>(roleId))
        return std::nullopt;
    return mugen::loadout::defaultSetup(roleId);
}

void applyHotbarLeaves(mugen::sim::PlayerSetup& setup, const std::unordered_map<int32_t, int32_t>& slotToLeaf)
{
    const auto& slots = mugen::conf::Config::instance().table<mugen::conf::HotbarSlotConfig>();
    setup.hotbarLeafIds.assign(slots.size(), mugen::conf::SkillLeafId::None);
    for (size_t i = 0; i < slots.size(); ++i)
    {
        auto it = slotToLeaf.find(static_cast<int32_t>(slots[i].id));
        if (it != slotToLeaf.end())
            setup.hotbarLeafIds[i] = static_cast<mugen::conf::SkillLeafId>(it->second);
    }
}

std::optional<mugen::sim::PlayerSetup> makeSessionPlayerSetup(int32_t classId, int32_t professionId,
                                                              const std::unordered_map<int32_t, int32_t>& slotToLeaf,
                                                              int32_t level)
{
    if (level <= 0)
        return std::nullopt;
    auto setup = makeProfessionPlayerSetup(classId, professionId);
    if (!setup)
        return std::nullopt;
    applyHotbarLeaves(*setup, slotToLeaf);
    setup->level = level;
    return setup;
}

std::optional<mugen::sim::PlayerSetup> makeClassPlayerSetup(int32_t classId, int32_t sessionClassId,
                                                            int32_t sessionProfessionId,
                                                            const std::unordered_map<int32_t, int32_t>* sessionSlots)
{
    if (sessionClassId == classId && sessionProfessionId > 0)
    {
        if (sessionSlots)
            return makeSessionPlayerSetup(classId, sessionProfessionId, *sessionSlots, 1);
        return makeProfessionPlayerSetup(classId, sessionProfessionId);
    }

    const auto cls = mugen::character_class::fromId(classId);
    if (!cls)
        return std::nullopt;
    const auto roleId = mugen::character_class::defaultRoleId(*cls);
    if (!roleId)
        return std::nullopt;
    return mugen::loadout::defaultSetup(*roleId);
}

}  // namespace gameui
