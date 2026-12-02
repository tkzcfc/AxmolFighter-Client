// [4.1] SkillRequestSystem
// 读：`IntentComponent`、`SkillBookComponent`、`SkillCastComponent`、`RoleStateComponent`、`HitStateComponent`、`HealthComponent`、`StatusFlagsComponent`
// 写：`IntentComponent`、`AiBrain`（选中槽的共享间隔）、`TransformComponent`（朝向）、`SkillCastComponent`、`ActionTimelineComponent`；准备 Buff 的同步副作用
// 消费：—
// 产生：`CastEvent`
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/ai/AiRules.h"

namespace mugen::sim
{
// 系统 SkillRequestSystem：4.1 行，见 DESIGN.md §3.2。把按键意图转换为施法请求。
void runSkillRequest(World& world)
{
    world.ecs().each<IntentComponent, SkillBookComponent, SkillCastComponent, RoleStateComponent, HitStateComponent, StatusFlagsComponent>(
        [&](Entity entity, IntentComponent& intent, const SkillBookComponent&, const SkillCastComponent&, const RoleStateComponent& state,
            const HitStateComponent& hit, const StatusFlagsComponent& flags) {
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            // 死亡、木偶、挤开、待处理受击不能开新技能；受击中能否施放由条目的 castWhileHit 许可决定。
            if (state.state == RoleStateId::Death || state.state == RoleStateId::Puppet ||
                state.state == RoleStateId::Jostled || state.deathRequested || hit.pendingHitDefId != 0)
                return;
            if (world.ecs().has<HealthComponent>(entity))
            {
                const auto& health = world.ecs().get<HealthComponent>(entity);
                if (health.dead || health.hp <= Fixed{})
                    return;
            }
            if (flags.canControl() && intent.presetSkillIndex >= 0)
            {
                // 直发请求只尝试一次，避免非 AI 来源在下一帧重复提交。
                const int32_t requested = intent.presetSkillIndex;
                intent.presetSkillIndex = kNoSkill;
                if (const auto prepared = skill::rules::prepareCast(world, entity, requested, intent.castSource))
                    skill::rules::commitCast(world, entity, *prepared);
            }
            if (flags.canControl() && intent.aiCastCandidateCount > 0)
            {
                // 候选顺序同时决定失败抽样、检查冷却与可用次数的消耗，不能只准备首选。
                const auto candidates = intent.aiCastCandidates;
                const uint32_t count = intent.aiCastCandidateCount;
                intent.aiCastCandidates = {};
                intent.aiCastCandidateCount = 0;
                for (uint32_t i = 0; i < count; ++i)
                    if (const auto prepared = skill::rules::prepareCast(world, entity, candidates[i], CastSource::AiDirect))
                    {
                        ai::rules::completeCastSelection(world, entity, prepared->skillIndex);
                        skill::rules::commitCast(world, entity, *prepared);
                        break;
                    }
            }
            for (const auto& button : intent.buttons)
                if (flags.canControl() || button.edge == KeyEdge::Released)
                    skill::rules::resolveKeyPress(world, entity, button.key, button.edge, intent.castSource,
                                                 button.historySerial);
        });
}
}  // namespace mugen::sim
