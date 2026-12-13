#pragma once
#include "mugen/sim/World.h"
#include "mugen/sim/room/RoomComponents.h"
#include "mugen/conf/battle/RoleDef.h"
#include <array>
#include <optional>

namespace mugen::sim
{
// 创建角色时使用的身份、阵营、位置和控制归属。
struct RoleSpawnParams
{
    // 角色配置标识。
    int32_t roleId = 0;
    // 缺省时使用角色配置中的阵营。
    std::optional<int32_t> camp;
    // 角色等级。
    int32_t level = 1;
    // AI 难度等级。
    int32_t aiDifficulty = 1;
    // 出生坐标。
    FixedVec3 position;
    // 初始朝向，仅取 -1 或 1。
    int32_t toward = 1;
    // 玩家槽位可为零，未绑定时留空。
    std::optional<uint32_t> playerSlot;
    // 是否由 AI 驱动。
    bool isAi = false;
    // 召唤归属。
    Entity owner;
    // 指定掉率即挂载掉落表，零掉率也保留。
    std::optional<RoomMonsterDropRates> dropRates;
    // 房间放置身份，运行时生成的角色可留空。
    std::optional<RoomPlacement> placement;
};
namespace role::rules
{
// 按角色属性曲线、等级和倍率计算出生属性。
std::array<Fixed, kBaseStatCount> loadAttributes(const conf::battle::RoleDef& role, int32_t level);
// 英雄的等级须在有效范围内且有对应职业属性行。
bool heroLevelSupported(const conf::battle::RoleDef& role, int32_t level);
// 将阵营位掩码转换为可碰撞的敌对阵营掩码。
EntityCamp hostileMask(EntityCamp camp);
// 提交角色出生请求，到出生同步阶段才创建实体。
void spawnRole(World& world, const RoleSpawnParams& params);
}  // namespace role::rules
}  // namespace mugen::sim
