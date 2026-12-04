// [2.4] PauseTickSystem
// 读：`PauseComponent`（角色与特效）、`HitTrackerComponent`、`WorldClock`
// 写：`PauseComponent`（顿帧/定身递减并计算 `paused`）、`HitTrackerComponent`（每帧清零 hitCount；未暂停时递减 hitInterval）
// 消费：—
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/room/RoomWarning.h"

namespace mugen::sim
{
// 系统 PauseTickSystem：2.4 行，见 DESIGN.md §3.2。
void runPauseTick(World& world)
{
    const Fixed dt = world.ecs().singleton<WorldClock>().dtMs;
    world.ecs().each<PauseComponent>([&](Entity entity, PauseComponent& pause) {
        if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
            return;
        if (room::rules::roleUpdatesBlocked(world, entity))
            return;
        pause.freezeMs = std::max(Fixed{}, pause.freezeMs - dt);
        pause.staticMs = std::max(Fixed{}, pause.staticMs - dt);
        pause.paused   = pause.freezeMs > Fixed{} || pause.staticMs > Fixed{};
        auto* tracker = world.ecs().tryGet<HitTrackerComponent>(entity);
        if (!tracker)
            return;
        // 上一帧若有命中：清零本帧计数。hit_interval>0 时 hit_counts 限的是单帧命中数；
        // 冻结也清零（间隔在解冻后才递减）。hitTargets 不清，供 hit_interval==-1 按目标去重。
        tracker->hitCount = 0;
        if (!pause.paused && tracker->hitInterval > Fixed{})
            tracker->hitInterval = std::max(Fixed{}, tracker->hitInterval - dt);
    });
}
}  // namespace mugen::sim
