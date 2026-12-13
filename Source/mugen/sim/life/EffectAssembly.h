#pragma once
#include "mugen/core/ecs/Entity.h"
#include "mugen/sim/base/SpawnStage.h"

namespace mugen::sim
{
class World;
struct SpawnRequest;

namespace life::rules
{
// 装配并登记特效。出生回调中止后仍返回已创建的句柄，由调用方检查存活状态。
Entity materializeEffect(World& world, const SpawnRequest& request, SpawnStage stage);
}  // namespace life::rules
}  // namespace mugen::sim
