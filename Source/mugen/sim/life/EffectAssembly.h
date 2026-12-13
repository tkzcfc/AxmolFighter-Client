#pragma once
#include "mugen/core/ecs/Entity.h"
#include "mugen/sim/base/SpawnStage.h"

namespace mugen::sim
{
class World;
struct SpawnRequest;

namespace life::rules
{
// 根在首个可重入片段之前登记；配置和请求负载不跨回调借用。
Entity materializeEffect(World& world, const SpawnRequest& request, SpawnStage stage);
}  // namespace life::rules
}  // namespace mugen::sim
