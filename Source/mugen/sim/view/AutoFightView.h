#pragma once

#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/FixedVec3.h"
#include <cstdint>
#include <optional>

namespace mugen::sim
{
class World;
enum class InputKey : uint32_t;
enum class InputDirection : uint8_t;

namespace view
{
// 自动输入本帧可观察到的敌人和角色追击站位。
struct AutoFightTarget
{
    Entity entity;       // 敌人句柄，包含代次。
    FixedVec3 delta;     // 敌人相对玩家的世界坐标。
    Fixed minGap;        // 横向中心距下限。
    Fixed maxGap;        // 横向中心距上限。
    Fixed zTolerance;    // 允许的纵深偏差，至少容纳一帧纵深位移。
    Fixed step;          // 正常跑动一帧的水平距离。
    int32_t towardX;     // 玩家当前朝向。
    bool canAttack;      // 当前状态允许尝试攻击或续招。
    bool canRetreat;     // 背离目标还有一步空间。
    bool taunted = false; // 可见嘲讽冻结换目标周期。
    std::optional<Fixed> alertMinMs; // 未配置警戒延迟时不走位。
    Fixed alertMaxMs; // 警戒延迟上限。
};

// 无目标时使用的本地警戒走位事实。
struct AutoFightIdleTarget
{
    FixedVec3 delta;        // 已按地图边界修正的移动目标相对位置。
    FixedVec3 goal;         // 已按地图边界修正的绝对移动目标。
    Fixed step;             // 按跑速预留一帧的停止距离。
    FixedVec3 playerPosition; // 玩家当前世界位置。
    Fixed hp;                // 玩家当前生命。
    int32_t roomId = 0;      // 当前房间标识。
    uint64_t frame = 0;      // 当前模拟帧。
    bool hasEnemy = false;  // 存在有效敌人但当前不在索敌范围。
    bool waiting = false;   // 本帧不允许巡逻。
    bool awaitingSpawn = false; // 等待下一波怪物。
    bool cleared = false;   // 已清场且没有后续波次。
    bool patrolBlocked = false; // 当前巡逻方向已到横向边界或路径被传送门挡住。
};

// 优先保留存活可见的敌人，失效时按距离和创建顺序选取。
std::optional<AutoFightTarget> readAutoFightTarget(const World& world, Entity player, Entity preferred);
// 按配置索敌；传入独立确定性随机比例以生成巡逻点，不读取或消耗模拟随机流。
AutoFightIdleTarget readAutoFightIdleTarget(const World& world, Entity player, Fixed randomX, Fixed randomZ,
                                           std::optional<FixedVec3> retainedGoal = std::nullopt, Entity alertTarget = {},
                                           bool reversePatrol = false);
// 检查自动方向的一步移动是否越界或可能触发传送。
bool autoFightMoveSafe(const World& world, Entity player, InputDirection direction);
// 读取自动策略需要的玩家生命、位置、房间和帧事实。
AutoFightIdleTarget readAutoFightState(const World& world, Entity player);
// 检查神器槽位就绪及其自动施放距离，其他按键一律拒绝。
bool autoFightArtifactInRange(const World& world, Entity player, Entity target, InputKey key);
}  // namespace view
}  // namespace mugen::sim
