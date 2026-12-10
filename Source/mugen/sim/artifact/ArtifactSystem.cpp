// [2.1b] ArtifactSystem
// 读：`ArtifactSlotsComponent`、`PlayerControlComponent.requests`、`RoleStateComponent`、`StatusFlagsComponent`、`PauseComponent`、`RoomState.paused`、`WorldClock`、房间 Boss 警告
// 写：`ArtifactSlotsComponent`（冷却、延迟递减与施放）
// 消费：`PlayerControlComponent.requests` 中的 Artifact1/Artifact2（本系统为唯一排空者）
// 产生：同步触发 BeforeArtifactSkill / AfterArtifactSkill
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/artifact/ArtifactRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include <algorithm>

namespace mugen::sim
{
// 系统 ArtifactSystem：2.1b 行，见 DESIGN.md §3.2。神器两槽的按键排空与计时。
// 冷却/延迟与技能冷却同策略：顿帧期间照常递减，Boss 警告期间不更新。
// 暂停帧只排空不施放（神器无预输入槽，按下即消费）；延迟到点不启动 ArtifactButton 表现层。
void runArtifact(World& world)
{
    const Fixed dtSec = world.ecs().singleton<WorldClock>().dtSec;
    const bool paused = world.ecs().singleton<RoomState>().paused;
    world.ecs().each<ArtifactSlotsComponent, PlayerControlComponent>(
        [&](Entity entity, ArtifactSlotsComponent& slots, PlayerControlComponent& control) {
            const bool blocked = world.ecs().has<DespawningComponent>(entity) ||
                                 world.ecs().has<InactiveComponent>(entity) ||
                                 room::rules::roleUpdatesBlocked(world, entity);
            const bool frozen = paused || world.ecs().get<PauseComponent>(entity).paused;
            // 排空本帧神器按键请求：按下边沿在门通过时施放，其余边沿只消费，避免按住连发重复施放。
            for (size_t i = 0; i < control.requests.size();)
            {
                const InputRequest& request = control.requests[i];
                const int32_t index = request.key == InputKey::Artifact1   ? 1
                                      : request.key == InputKey::Artifact2 ? 2
                                                                           : 0;
                if (index == 0)
                {
                    ++i;
                    continue;
                }
                if (!blocked && !frozen && request.edge == KeyEdge::Pressed)
                {
                    auto& slot = slots.slots[static_cast<size_t>(index - 1)];
                    if (artifact::rules::canCast(world, entity, slot))
                        artifact::rules::cast(world, entity, slot, index);
                }
                control.requests.erase(control.requests.begin() + static_cast<ptrdiff_t>(i));
            }
            if (blocked)
                return;
            for (auto& slot : slots.slots)
            {
                slot.cdLeft    = std::max(Fixed{}, slot.cdLeft - dtSec);
                slot.delayLeft = std::max(Fixed{}, slot.delayLeft - dtSec);
            }
        });
}
}  // namespace mugen::sim
