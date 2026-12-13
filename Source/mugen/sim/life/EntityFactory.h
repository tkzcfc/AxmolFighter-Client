#pragma once
#include "mugen/sim/base/SpawnStage.h"
#include "mugen/sim/Events.h"

namespace mugen::sim
{
class World;
namespace life::rules
{
// 按请求装配单个实体，变身时也通过此入口直接创建新形态。
Entity materialize(World& world, const SpawnRequest& request, SpawnStage stage);
// 按入队顺序逐项处理仍有效的出生请求，包括回调追加的请求。
void spawnFlush(World& world, SpawnStage stage);
// 先标记再申请回收，已标记的实体不重复入队。
void despawn(World& world, Entity entity, DespawnReason reason);
// 把来源身上 inherit 含 flag 的 Buff 同步准入到目标（1 召唤 / 2 变身）。
void inheritBuffs(World& world, Entity from, Entity to, int32_t flag);
}  // namespace life::rules
}  // namespace mugen::sim
