// [4.1] SkillRequestSystem
// 读：`IntentComponent`、`SkillBookComponent`、`SkillCastComponent`、`RoleStateComponent`、`HitStateComponent`、`HealthComponent`、`StatusFlagsComponent`
// 写：`IntentComponent`、`TransformComponent`（朝向）、`SkillCastComponent`、`ActionTimelineComponent`；玩家请求准备 Buff 的同步副作用；World 诊断行
// 消费：—
// 产生：`CastEvent`
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/SkillRules.h"

namespace mugen::sim
{
namespace
{
// 门禁早退时记录本帧玩家按下；按住重复每帧都会到达这里，记录会刷屏，Released 仍可能走 HoldRelease，均不记。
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

}  // namespace

// 系统 SkillRequestSystem：4.1 行，见 DESIGN.md §3.2。把按键意图转换为施法请求。
void runSkillRequest(World& world)
{
    world.ecs().each<IntentComponent, SkillBookComponent, SkillCastComponent, RoleStateComponent, HitStateComponent, StatusFlagsComponent>(
        [&](Entity entity, IntentComponent& intent, const SkillBookComponent&, const SkillCastComponent&, const RoleStateComponent& state,
            const HitStateComponent& hit, const StatusFlagsComponent& flags) {
            if (room::rules::roleUpdatesBlocked(world, entity))
                return;
            // 已准备的 AI 请求只在产生当帧有效；受击等原因阻止提交时也必须消费。
            const int32_t preparedAiSkill = intent.aiCastCandidateCount > 0 ? intent.aiCastCandidates[0] : kNoSkill;
            intent.aiCastCandidates = {};
            intent.aiCastCandidateCount = 0;
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
            {
                logRequestGate(world, entity, intent,
                               world.ecs().has<DespawningComponent>(entity) ? "Despawned" : "Inactive");
                return;
            }
            // 死亡、木偶、挤开、待处理受击不能开新技能；受击中能否施放由条目的 castWhileHit 许可决定。
            if (state.state == RoleStateId::Death || state.state == RoleStateId::Puppet ||
                state.state == RoleStateId::Jostled || state.deathRequested || hit.pendingHitDefId != 0)
            {
                const char* reason = "PendingHit";
                if (state.state == RoleStateId::Death)
                    reason = "Death";
                else if (state.state == RoleStateId::Puppet)
                    reason = "Puppet";
                else if (state.state == RoleStateId::Jostled)
                    reason = "Jostled";
                else if (state.deathRequested)
                    reason = "DeathRequested";
                logRequestGate(world, entity, intent, reason);
                return;
            }
            if (world.ecs().has<HealthComponent>(entity))
            {
                const auto& health = world.ecs().get<HealthComponent>(entity);
                if (health::rules::isDead(health))
                {
                    logRequestGate(world, entity, intent, "Dead");
                    return;
                }
            }
            if (flags.canControl() && intent.presetSkillIndex >= 0)
            {
                // 直发请求只尝试一次，避免非 AI 来源在下一帧重复提交。
                const int32_t requested = intent.presetSkillIndex;
                intent.presetSkillIndex = kNoSkill;
                if (const auto prepared = skill::rules::prepareCast(world, entity, requested, intent.castSource))
                    skill::rules::commitCast(world, entity, *prepared);
            }
            if (flags.canControl() && preparedAiSkill != kNoSkill)
            {
                // AI 阶段已按顺序完成准备；此处只提交，避免重复抽样、扣次数与触发准备 Buff。
                skill::rules::commitCast(world, entity, {preparedAiSkill, InputKey::None});
            }
            for (const auto& button : intent.buttons)
                // 施法解析同步消费控制意图与指令历史，才能让本帧准备 Buff 的结果参与同一次施法判定。
                if (flags.canControl() || button.edge == KeyEdge::Released)
                    skill::rules::resolveKeyPress(world, entity, button.key, button.edge, intent.castSource,
                                                 button.historySerial);
                else if (button.edge == KeyEdge::Pressed)
                    skill::rules::logPlayerCastReject(world, entity, button.key, "CannotControl");
            if (state.state == RoleStateId::Attack)
                skill::rules::acceptRun(world, entity);
        });
}
}  // namespace mugen::sim
