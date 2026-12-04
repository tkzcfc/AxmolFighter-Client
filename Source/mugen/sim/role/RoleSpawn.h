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
    // 可选覆盖配置默认阵营。
    std::optional<int32_t> camp;
    // 角色等级。
    int32_t level = 1;
    // AI 难度等级。
    int32_t aiDifficulty = 1;
    // 出生坐标。
    FixedVec3 position;
    // 初始朝向，仅取 -1 或 1。
    int32_t toward = 1;
    // 可选绑定到本场世界的玩家槽位。
    std::optional<uint32_t> playerSlot;
    // 是否由 AI 驱动。
    bool isAi = false;
    // 召唤归属。
    Entity owner;
    // 可选的怪物药品掉率；有值即挂 DropTable，零掉率仍挂表。
    std::optional<RoomMonsterDropRates> dropRates;
    // 可选的房间放置身份；缺省表示运行时实体，不加放置组件。
    std::optional<RoomPlacement> placement;
};
namespace role::rules
{
// 按角色类型、等级和属性倍率计算初始基础属性；曲线分段由 RoleDef::attributeProfileId 指定。
std::array<Fixed, kBaseStatCount> loadAttributes(const conf::battle::RoleDef& role, int32_t level);
// 英雄在该等级是否有属性行；进入战斗的边界用它拒绝不支持的等级。
bool heroLevelSupported(const conf::battle::RoleDef& role, int32_t level);
// 将阵营位掩码转换为可碰撞的敌对阵营掩码。
EntityCamp hostileMask(EntityCamp camp);
// 按配置生成角色：追加一条 SpawnRequest 到队列，由 SpawnFlushSystem 实体化。
void spawnRole(World& world, const RoleSpawnParams& params);
}  // namespace role::rules
}  // namespace mugen::sim
