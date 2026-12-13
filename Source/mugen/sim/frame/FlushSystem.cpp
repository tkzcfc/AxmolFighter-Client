// [12.2] FlushSystem
// 读：待销毁实体、`SpawnRequest` 队列
// 写：回收待销毁实体，清空帧内请求与事实队列
// 消费：—
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/core/MacroDefinition.h"

namespace mugen::sim
{
namespace
{
// 清空全部请求与事实队列（PresentationEvents 不在此清空，保留到下一帧 ClockSystem）。
void clearEventQueues(World& world)
{
    auto& ecs = world.ecs();
    ecs.singleton<EventQueue<SpawnRequest>>().clear();
    ecs.singleton<EventQueue<DespawnRequest>>().clear();
    ecs.singleton<EventQueue<TransformRequest>>().clear();
    ecs.singleton<EventQueue<DeathRequest>>().clear();
    ecs.singleton<EventQueue<RoomRequest>>().clear();
    ecs.singleton<EventQueue<SpawnEvent>>().clear();
    ecs.singleton<EventQueue<ContactEvent>>().clear();
    ecs.singleton<EventQueue<HitEvent>>().clear();
    ecs.singleton<EventQueue<HpEvent>>().clear();
    ecs.singleton<EventQueue<DeathEvent>>().clear();
    ecs.singleton<EventQueue<CastEvent>>().clear();
    ecs.singleton<EventQueue<ActionEvent>>().clear();
    ecs.singleton<EventQueue<StateEvent>>().clear();
    ecs.singleton<EventQueue<BuffEvent>>().clear();
    ecs.singleton<EventQueue<CueEvent>>().clear();
    ecs.singleton<EventQueue<RoomEvent>>().clear();
    ecs.singleton<EventQueue<DespawnEvent>>().clear();
    ecs.singleton<EventQueue<DisplacementEvent>>().clear();
    ecs.singleton<EventQueue<HitStopEvent>>().clear();
    ecs.singleton<EventQueue<DeathCompletedEvent>>().clear();
}
}  // namespace

// 换房和调试追踪完成后，帧内事实不再有读者。
void runFlush(World& world)
{
    // 出生请求应已在同步点排空。回收等请求处理完仍可保留记录到帧末，只断言出生队列。
    MG_ASSERT(world.ecs().singleton<EventQueue<SpawnRequest>>().empty() && "SpawnRequest queue must be drained");
    world.ecs().flushDestroyed();
    clearEventQueues(world);
}
}  // namespace mugen::sim
