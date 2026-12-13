#pragma once
#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/FixedVec3.h"
#include <cstdint>
#include <optional>

namespace mugen::sim
{
class World;
namespace town
{
// 立即生成城镇可控角色并返回实体。
Entity spawnTownRole(World& world, int32_t roleId, int32_t level, const FixedVec3& position, int32_t towardX,
                     std::optional<uint32_t> playerSlot);
// 立即生成城镇远端木偶并返回实体。
Entity spawnTownPuppet(World& world, int32_t roleId, const FixedVec3& position, int32_t towardX);
// 立即生成城镇常开传送门并返回实体（仅展示与位置，触发逻辑由城镇界面处理）。
Entity spawnTownPortal(World& world, int32_t portalId, const FixedVec3& position);
// 从玩家槽位移除并销毁城镇实体。
void destroyTownEntity(World& world, Entity entity);
// 写入城镇实体世界坐标。
void setTownEntityPosition(World& world, Entity entity, const FixedVec3& position);
}
}
