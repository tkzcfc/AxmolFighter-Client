#include "ui/battle/LocalRoleUtils.h"

#include "AppContext.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "ui/battle/LocalLoadout.h"
#include "ui/input/ArtifactLoadoutStore.h"
#include "ui/input/ClickRunModeStore.h"
#include "ui/widgets/skill/SkillLocalState.h"

#include <unordered_map>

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

std::optional<mugen::sim::PlayerSetup> resolveSessionPlayerSetup()
{
    auto* session = AppContext::get().gameSession();
    if (!session || session->selectedCharacter.characterID == 0)
    {
        AXLOGE("resolveSessionPlayerSetup: no selected character");
        return std::nullopt;
    }
    const int32_t level = session->selectedCharacter.level;
    if (level <= 0)
    {
        AXLOGE("resolveSessionPlayerSetup: selected character level {} is not positive", level);
        return std::nullopt;
    }
    auto& skills = SkillLocalState::instance();
    if (skills.professionId() <= 0)
        skills.ensureUnlockedForProfession(session->selectedCharacter.professionId);
    auto setup = makeSessionPlayerSetup(session->selectedCharacter.classID, session->selectedCharacter.professionId,
                                        skills.slotToLeaf(), level);
    if (!setup)
    {
        AXLOGE("resolveSessionPlayerSetup: invalid class {} or profession {}", session->selectedCharacter.classID,
               session->selectedCharacter.professionId);
        return setup;
    }
    const auto clickRunMode = resolveSessionClickRunMode();
    if (!clickRunMode)
        return std::nullopt;
    setup->clickRunMode = *clickRunMode;
    const auto artifactSlots = loadArtifactSlotsForCharacter(session->selectedCharacter.characterID);
    if (!artifactSlots)
    {
        AXLOGE("resolveSessionPlayerSetup: stored artifact slots for character {} is invalid",
               session->selectedCharacter.characterID);
        return std::nullopt;
    }
    setup->artifactSlots = *artifactSlots;
    return setup;
}

std::optional<mugen::sim::ClickRunMode> resolveSessionClickRunMode()
{
    auto* session = AppContext::get().gameSession();
    if (!session || session->selectedCharacter.characterID == 0)
    {
        AXLOGE("resolveSessionClickRunMode: no selected character");
        return std::nullopt;
    }
    auto mode = loadClickRunModeForCharacter(session->selectedCharacter.characterID);
    if (!mode)
        AXLOGE("resolveSessionClickRunMode: stored click run mode for character {} is invalid",
               session->selectedCharacter.characterID);
    return mode;
}

std::optional<mugen::sim::PlayerSetup> resolveClassPlayerSetup(int32_t classId)
{
    auto* session = AppContext::get().gameSession();
    const int32_t sessionClassId =
        session && session->selectedCharacter.characterID != 0 ? session->selectedCharacter.classID : 0;
    const int32_t sessionProfessionId =
        session && session->selectedCharacter.characterID != 0 ? session->selectedCharacter.professionId : 0;
    const std::unordered_map<int32_t, int32_t>* sessionSlots = nullptr;
    if (sessionClassId == classId && sessionProfessionId > 0)
    {
        auto& skills = SkillLocalState::instance();
        if (skills.professionId() != sessionProfessionId)
            skills.ensureUnlockedForProfession(sessionProfessionId);
        sessionSlots = &skills.slotToLeaf();
    }
    auto setup = makeClassPlayerSetup(classId, sessionClassId, sessionProfessionId, sessionSlots);
    if (!setup)
        AXLOGE("resolveClassPlayerSetup: invalid class {}", classId);
    return setup;
}

}  // namespace gameui
