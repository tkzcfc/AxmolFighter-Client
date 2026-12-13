#include "mugen/sim/World.h"
#include "mugen/sim/debug/DebugCommands.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/sim/skill/SkillRules.h"

namespace mugen::sim::debug
{
// 只允许待机或移动中的角色预选技能，准备和提交仍由技能请求阶段执行。
bool debugCastEntry(World& world, Entity player, SkillEntryKey entry)
{
    auto& ecs = world.ecs();
    if (!ecs.alive(player) || (ecs.has<DespawningComponent>(player) || ecs.has<InactiveComponent>(player)) ||
        !ecs.has<SkillBookComponent>(player))
        return false;
    const auto* state = ecs.tryGet<RoleStateComponent>(player);
    if (!state)
        return false;
    if (state->state != RoleStateId::Idle && !role::isMoveState(state->state))
        return false;
    const int32_t next = skill::rules::resolveCastSkill(world, player, entry);
    if (skill::rules::queryCastAvailability(world, player, next, CastSource::PlayerKey) != skill::rules::CastAvailability::Ok)
        return false;
    auto& intent = ecs.get<IntentComponent>(player);
    intent.presetSkillIndex = next;
    intent.castSource = CastSource::PlayerKey;
    return true;
}
}
