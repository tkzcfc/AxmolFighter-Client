// [3.1] AiSystem
// 读：角色身份与状态、位置、生命、嘲讽、技能、移动边界、世界时长、Boss 警告与非 PvP 剧情阻塞
// 写：AI 决策与意图、位置和朝向、技能簿与尝试计数、随机流，按需补齐施法与时间轴组件
// 消费：—
// 产生：施法准备时同步触发 BeforePrepareSkill
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/ai/AiRules.h"
#include "mugen/sim/room/RoomWarning.h"

namespace mugen::sim
{
// 怪物每帧至多预约一个准备成功的技能，由施法系统提交。
void runAi(World& world)
{
    if (!world.setup().aiEnabled || world.setup().mode == WorldMode::Town)
        return;
    world.ecs().each<IdentityComponent, TransformComponent>(
        [&](Entity entity, const IdentityComponent& identity, const TransformComponent&) {
            if (identity.kind != SpawnKind::Role)
                return;
            // 离线玩家同样由玩家槽位的输入驱动。
            if (identity.playerSlot.has_value())
                return;
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            if (room::rules::roleUpdatesBlocked(world, entity))
                return;
            // 召唤物也使用出生时记录的难度。
            ai::rules::ensureBrain(world, entity, identity.aiDifficulty);
            ai::rules::updateAgent(world, entity);
        });
}
}  // namespace mugen::sim
