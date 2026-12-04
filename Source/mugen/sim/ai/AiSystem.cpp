// [3.1] AiSystem
// 读：`AiBrain`、`TransformComponent`、`HealthComponent`、`RoleStateComponent`、`SkillBookComponent`、`TauntTableComponent`、`HitStateComponent`(受击记录)
// 写：`IntentComponent`、`AiBrain`、`SkillBookComponent`（AI 尝试）；准备 Buff 的同步副作用；RNG
// 消费：—
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/ai/AiRules.h"
#include "mugen/sim/room/RoomWarning.h"

namespace mugen::sim
{
// 系统 AiSystem：3.1 行，见 DESIGN.md §3.2。AI 关闭时完全跳过。
// AI 在选择阶段准备施法，写入单个已准备意图；提交与移动仍走公共路径，不直接改 FSM。
void runAi(World& world)
{
    if (!world.setup().aiEnabled || world.setup().mode == WorldMode::Town)
        return;
    world.ecs().each<IdentityComponent, TransformComponent>(
        [&](Entity entity, const IdentityComponent& identity, const TransformComponent&) {
            if (identity.kind != SpawnKind::Role)
                return;
            // 玩家槽位角色（含离线玩家）由输入驱动，不参与怪物 AI；与旧实现 isAi=false 语义一致。
            if (identity.playerSlot.has_value())
                return;
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            if (room::rules::roleUpdatesBlocked(world, entity))
                return;
            // 难度已随 SpawnRequest 落盘到 IdentityComponent（出生时写），这里按实体的难度解析 AiDef。
            ai::rules::ensureBrain(world, entity, identity.aiDifficulty);
            ai::rules::updateAgent(world, entity);
        });
}
}  // namespace mugen::sim
