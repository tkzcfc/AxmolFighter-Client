#pragma once
#include "mugen/sim/WorldSetup.h"
#include "mugen/core/ecs/Entity.h"
#include <vector>

namespace mugen::sim
{
class World;
// 按配置顺序创建玩家，进入房间后按槽位号升序返回实体。
// 引导失败时将世界恢复为默认未初始化状态并返回空向量。
std::vector<Entity> bootstrapBattle(World& world, const WorldSetup& setup);
}  // namespace mugen::sim
