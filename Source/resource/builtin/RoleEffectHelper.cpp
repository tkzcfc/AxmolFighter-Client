#include "resource/builtin/RoleEffectHelper.h"
#include "mugen/sim/present/ResourcePlanQuery.h"

#include "resource/ResourceLoader.h"
#include "resource/builtin/SpineResource.h"


namespace gameres
{

void addRoleEffects(ResourceLoader& loader, int32_t roleId, int32_t aiDifficulty)
{
    for (const int32_t spineId : mugen::sim::present::collectRoleEffectSpineIds(roleId, aiDifficulty))
        loader.add<SpineResource>(spineId);
}

void addPlayerEffects(ResourceLoader& loader, const mugen::sim::PlayerSetup& setup)
{
    for (const int32_t spineId : mugen::sim::present::collectPlayerEffectSpineIds(setup))
        loader.add<SpineResource>(spineId);
}

}  // namespace gameres
