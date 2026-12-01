#include "ui/battle/LocalRoleUtils.h"

#include "AppContext.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"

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

}  // namespace gameui
