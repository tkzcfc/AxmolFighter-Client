#pragma once

#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/FixedVec3.h"
#include <cstdint>
#include <optional>

namespace mugen::sim
{
class World;
enum class InputKey : uint32_t;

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
};

// 优先保留存活可见的敌人，失效时按距离和创建顺序选取。
std::optional<AutoFightTarget> readAutoFightTarget(const World& world, Entity player, Entity preferred);
// 检查神器槽位就绪及其自动施放距离，其他按键一律拒绝。
bool autoFightArtifactInRange(const World& world, Entity player, Entity target, InputKey key);
}  // namespace view
}  // namespace mugen::sim
