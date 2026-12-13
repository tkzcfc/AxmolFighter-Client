// [0.2] ScheduledActionSystem
// 读：`ScheduledActions`、`WorldClock`、`IdentityComponent`、房间警告和剧情状态
// 写：`ScheduledActions`、`PauseComponent.freezeMs`
// 消费：到期的延迟动作
// 产生：`HitStopEvent`
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/room/RoomWarning.h"

namespace mugen::sim
{
// 按登记顺序扣除缩放后的毫秒数。到期写入的顿帧会在本帧 PauseTick 再扣一次帧时长。
void runScheduledAction(World& world)
{
    auto& actions = world.ecs().singleton<ScheduledActions>();
    const Fixed dt = world.ecs().singleton<WorldClock>().dtMs;
    for (size_t i = 0; i < actions.actions.size();)
    {
        auto& action = actions.actions[i];
        // Boss 警告或剧情阻塞角色时，连受击顿帧的等待时间也保留。
        if (world.ecs().alive(action.owner) && room::rules::roleUpdatesBlocked(world, action.owner))
        {
            ++i;
            continue;
        }
        action.dueMs -= dt;
        if (action.dueMs > Fixed{})
        {
            ++i;
            continue;
        }
        // 恰好归零也到期。目标已失效时仍移除动作，但不产生顿帧事实。
        if (world.ecs().alive(action.owner) && world.ecs().has<PauseComponent>(action.owner))
        {
            world.ecs().get<PauseComponent>(action.owner).freezeMs = action.freezeMs;
            HitStopEvent event;
            event.entity   = action.owner;
            event.freezeMs = action.freezeMs;
            world.ecs().singleton<EventQueue<HitStopEvent>>().push(event);
        }
        actions.actions.erase(actions.actions.begin() + static_cast<std::ptrdiff_t>(i));
    }
}
}  // namespace mugen::sim
