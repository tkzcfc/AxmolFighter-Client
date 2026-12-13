// [2.4] PauseTickSystem
// 读：`WorldClock`、房间警告与剧情、实体身份与活动状态、`PauseComponent`、`HitTrackerComponent`
// 写：`PauseComponent`（顿帧、定身与暂停标记）、`HitTrackerComponent`（本帧次数与命中间隔）
// 消费：—
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/room/RoomWarning.h"

namespace mugen::sim
{
// 先扣本帧时长再判定暂停。剩余时间恰好归零时，本帧即可恢复推进。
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
        // 暂停时也清零本帧次数，命中间隔从恢复当帧起递减。已命中目标保留用于跨帧去重。
        tracker->hitCount = 0;
        if (!pause.paused && tracker->hitInterval > Fixed{})
            tracker->hitInterval = std::max(Fixed{}, tracker->hitInterval - dt);
    });
}
}  // namespace mugen::sim
