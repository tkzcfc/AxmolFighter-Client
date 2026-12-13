// [4.1] SkillRequestSystem
// 读：房间阻断、角色状态、待受击、生命、控制权限、输入历史、移动意图与技能簿
// 写：施法意图、技能次数与冷却、指令历史下界、施法与片段状态、资源、动作、朝向、位移及拒绝诊断
// 消费：意图中的 AI 候选和可控时的直发请求，按序读取按键列表
// 产生：CastEvent、ActionEvent、CueEvent、DespawnRequest，准备与施法过程同步触发 Buff
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/SkillRules.h"

namespace mugen::sim
{
namespace
{
// 整批拒绝只记录第一个按下沿，避免持续按住时逐帧重复诊断。
void logRequestGate(World& world, Entity entity, const IntentComponent& intent, const char* reason)
{
    for (const auto& button : intent.buttons)
    {
        if (button.edge != KeyEdge::Pressed)
            continue;
        skill::rules::logPlayerCastReject(world, entity, button.key, reason);
        return;
    }
}

// AI 已完成准备。即使随后因待受击或死亡拒绝提交，候选也不能留到下一帧。
int32_t takePreparedAiSkill(IntentComponent& intent)
{
    const int32_t prepared = intent.aiCastCandidateCount > 0 ? intent.aiCastCandidates[0] : kNoSkill;
    intent.aiCastCandidates = {};
    intent.aiCastCandidateCount = 0;
    return prepared;
}

// 待处理的受击阻止整批请求。已经进入受击状态时，改由技能自身的受击施放权限裁决。
const char* requestBlockReason(const World& world, Entity entity, const RoleStateComponent& state,
                               const HitStateComponent& hit)
{
    if (world.ecs().has<DespawningComponent>(entity))
        return "Despawned";
    if (world.ecs().has<InactiveComponent>(entity))
        return "Inactive";
    if (state.state == RoleStateId::Death)
        return "Death";
    if (state.state == RoleStateId::Puppet)
        return "Puppet";
    if (state.state == RoleStateId::Jostled)
        return "Jostled";
    if (state.deathRequested)
        return "DeathRequested";
    if (hit.pendingHitDefId != 0)
        return "PendingHit";
    if (world.ecs().has<HealthComponent>(entity) && health::rules::isDead(world.ecs().get<HealthComponent>(entity)))
        return "Dead";
    return nullptr;
}

// 直发请求在准备前取走，准备失败也只尝试一次。
void tryPresetSkill(World& world, Entity entity, IntentComponent& intent)
{
    const int32_t requested = intent.presetSkillIndex;
    intent.presetSkillIndex = kNoSkill;
    if (const auto prepared = skill::rules::prepareCast(world, entity, requested, intent.castSource))
        skill::rules::commitCast(world, entity, *prepared);
}

// 前一次施法可能同步改变控制权限。失控时仍需把松开交给当前招和排队招。
void resolveButtons(World& world, Entity entity, const IntentComponent& intent, const StatusFlagsComponent& flags)
{
    for (const auto& button : intent.buttons)
    {
        if (flags.canControl() || button.edge == KeyEdge::Released)
            skill::rules::resolveKeyPress(world, entity, button.key, button.edge, intent.castSource, button.historySerial);
        else if (button.edge == KeyEdge::Pressed)
            skill::rules::logPlayerCastReject(world, entity, button.key, "CannotControl");
    }
}
}  // namespace

// 房间阻断保留候选。放行后按直发、已准备的 AI、按键、跑动的顺序处理。
void runSkillRequest(World& world)
{
    world.ecs().each<IntentComponent, SkillBookComponent, SkillCastComponent, RoleStateComponent, HitStateComponent, StatusFlagsComponent>(
        [&](Entity entity, IntentComponent& intent, const SkillBookComponent&, const SkillCastComponent&, const RoleStateComponent& state,
            const HitStateComponent& hit, const StatusFlagsComponent& flags) {
            if (room::rules::roleUpdatesBlocked(world, entity))
                return;
            const int32_t preparedAiSkill = takePreparedAiSkill(intent);
            if (const auto* reason = requestBlockReason(world, entity, state, hit))
            {
                logRequestGate(world, entity, intent, reason);
                return;
            }

            if (flags.canControl() && intent.presetSkillIndex >= 0)
                tryPresetSkill(world, entity, intent);
            if (flags.canControl() && preparedAiSkill != kNoSkill)
                skill::rules::commitCast(world, entity, {preparedAiSkill, InputKey::None});
            resolveButtons(world, entity, intent, flags);
            if (state.state == RoleStateId::Attack)
                skill::rules::acceptRun(world, entity);
        });
}
}  // namespace mugen::sim
