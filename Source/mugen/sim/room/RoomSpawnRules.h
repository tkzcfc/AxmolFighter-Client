#pragma once
#include "mugen/sim/room/RoomComponents.h"
#include "mugen/sim/motion/MotionComponents.h"
#include "mugen/conf/tables/MapTables.h"
#include "mugen/sim/base/SpawnStage.h"
#include <optional>

namespace mugen::sim
{
class World;
struct SpawnRequest;
namespace room::rules
{
// 房间怪物按角色类型取 monsterLevels 档位得到的基础等级（未含 levelBonus）；该类型不能出现在房间怪物列表时断言。
int32_t monsterBaseLevel(const conf::RoomConfig& config, EntityRoleType type);
// 初始怪物与波次共用规则房间的难度、等级和掉率，只从放置房间读取角色与坐标。
void spawnRoomMonster(World& world, const conf::RoomConfig& ruleRoom, const conf::RoomConfig& placementRoom,
                      size_t configIndex, std::optional<RoomPlacement> placement = std::nullopt);
// 按房间配置生成障碍、物品与传送门（移植旧实现 RoomDirector::load）。
void load(World& world, const conf::RoomConfig& config);
// 生成单个障碍物并返回实体。
Entity spawnObstacle(World& world, int32_t id, const TransformComponent& transform, int32_t level);
// 生成单个物品并返回实体；spurt 为 true 时按抛射阶段出生。
Entity spawnGoods(World& world, int32_t id, const TransformComponent& transform, bool spurt);
// 生成单个传送门并返回实体。
Entity spawnPortal(World& world, int32_t id, const TransformComponent& transform, int32_t destRoom, int32_t toward,
                   PortalLimitType limit, int32_t limitValue, const FixedVec3& destination);
// 按生成请求装配物品和障碍，由 SpawnFlushSystem 在同步点调用。
Entity materialize(World& world, const SpawnRequest& request, SpawnStage stage);
}  // namespace room::rules
}  // namespace mugen::sim
