// [2.1b] ArtifactSystem
// 读：神器槽、玩家请求、角色状态与控制权限、退场与停用标记、暂停、世界时长、Boss 警告与非 PvP 剧情阻塞
// 写：神器使用次数、延迟、冷却与玩家请求列表
// 消费：PlayerControlComponent.requests 中的 Artifact1 和 Artifact2
// 产生：施放时同步触发 BeforeArtifactSkill 和 AfterArtifactSkill
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/artifact/ArtifactRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include <algorithm>

namespace mugen::sim
{
namespace
{
// 仅按下可施放，拒绝的请求也不缓存。每次施放回调结束后再移除该请求，保留其余按键顺序。
void drainArtifactRequests(World& world, Entity entity, ArtifactSlotsComponent& slots, PlayerControlComponent& control,
                           bool allowCast)
{
    auto& requests = control.requests;
    for (size_t i = 0; i < requests.size();)
    {
        const auto key = requests[i].key;
        if (key != InputKey::Artifact1 && key != InputKey::Artifact2)
        {
            ++i;
            continue;
        }
        if (allowCast && requests[i].edge == KeyEdge::Pressed)
        {
            const int32_t index = key == InputKey::Artifact1 ? 1 : 2;
            auto& slot = slots.slots[static_cast<size_t>(index - 1)];
            if (artifact::rules::canCast(world, entity, slot))
                artifact::rules::cast(world, entity, slot, index);
        }
        requests.erase(requests.begin() + static_cast<ptrdiff_t>(i));
    }
}

// 所有按键都用扣减前的计时判定，本帧新写入的延迟和冷却也扣一次。
void tickArtifactTimers(ArtifactSlotsComponent& slots, Fixed dtSec)
{
    for (auto& slot : slots.slots)
    {
        slot.cdLeft    = std::max(Fixed{}, slot.cdLeft - dtSec);
        slot.delayLeft = std::max(Fixed{}, slot.delayLeft - dtSec);
    }
}
}  // namespace

// 暂停和顿帧只禁止施放。角色退场、停用或更新受阻时，计时也停止。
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
            drainArtifactRequests(world, entity, slots, control, !blocked && !frozen);
            if (!blocked)
                tickArtifactTimers(slots, dtSec);
        });
}
}  // namespace mugen::sim
