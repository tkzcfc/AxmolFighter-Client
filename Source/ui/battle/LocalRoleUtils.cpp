#include "ui/battle/LocalRoleUtils.h"

#include "AppContext.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "ui/widgets/skill/SkillLocalState.h"

namespace gameui
{

std::optional<int32_t> resolveLocalPlayerRoleId()
{
    auto* session = AppContext::get().gameSession();
    if (!session || session->selectedCharacter.characterID == 0)
    {
        AXLOGE("resolveLocalPlayerRoleId: no selected character");
        return std::nullopt;
    }

    const auto cls = mugen::character_class::fromId(session->selectedCharacter.classID);
    if (!cls)
    {
        AXLOGE("resolveLocalPlayerRoleId: selected class {} is invalid", session->selectedCharacter.classID);
        return std::nullopt;
    }
    const auto roleId = mugen::character_class::defaultRoleId(*cls);
    if (!roleId)
    {
        AXLOGE("resolveLocalPlayerRoleId: selected class has no default role");
        return std::nullopt;
    }
    if (!mugen::conf::Config::instance().find<mugen::conf::battle::RoleDef>(*roleId))
    {
        AXLOGE("resolveLocalPlayerRoleId: role {} is missing config", *roleId);
        return std::nullopt;
    }
    return roleId;
}

std::optional<mugen::sim::PlayerSetup> resolveClassPlayerSetup(int32_t classId)
{
    const auto cls = mugen::character_class::fromId(classId);
    if (!cls)
    {
        AXLOGE("resolveClassPlayerSetup: invalid class {}", classId);
        return std::nullopt;
    }
    const auto roleId = mugen::character_class::defaultRoleId(*cls);
    if (!roleId)
    {
        AXLOGE("resolveClassPlayerSetup: class {} has no default role", classId);
        return std::nullopt;
    }
    auto setup      = mugen::loadout::defaultSetup(*roleId);
    auto* session   = AppContext::get().gameSession();
    if (session && session->selectedCharacter.classID == classId)
    {
        auto& skills = SkillLocalState::instance();
        skills.ensureUnlockedForOccupation(classId);
        const auto& slots = mugen::conf::Config::instance().table<mugen::conf::HotbarSlotConfig>();
        setup.hotbarLeafIds.assign(slots.size(), mugen::conf::SkillLeafId::None);
        for (size_t i = 0; i < slots.size(); ++i)
            setup.hotbarLeafIds[i] = static_cast<mugen::conf::SkillLeafId>(skills.leafInSlot(slots[i].id));
    }
    return setup;
}

}  // namespace gameui
