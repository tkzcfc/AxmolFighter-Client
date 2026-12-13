#pragma once
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/math/FixedVec3.h"
#include <string>
#include <vector>

namespace mugen::sim
{
// 动作播放进度与完成标记，随世界快照恢复。
struct MotionStateComponent
{
    // 动作文件，更新阶段据此重建临时播放器。
    std::string motionFile;
    // 当前动作名称。
    std::string motionName;
    // 当前动作入口标识。
    std::string entryId;
    // 当前动作的采样时间（毫秒）。
    Fixed timeMs;
    // 动作时间缩放倍率。
    Fixed rate = Fixed::fromInt(1);
    // 是否循环播放。
    bool loop = true;
    // 是否推进播放时间，停播时仍可采框。
    bool playing = true;
    // 已完成循环次数。
    int64_t completedLoops = 0;
    // 最近一次动作更新是否完成一轮，供后续时间轴和状态机读取。
    bool completedThisFrame = false;
    MG_REFLECT(MotionStateComponent, motionFile, motionName, entryId, timeMs, rate, loop, playing, completedLoops,
               completedThisFrame)
};
// 位于世界坐标的轴对齐碰撞框。X 为横向，Y 为纵深，Z 为高度。
struct WorldBox
{
    // 三轴最小角。
    FixedVec3 pos;
    // 三轴尺寸。
    FixedVec3 size;
    MG_REFLECT(WorldBox, pos, size)
};
// 实体最近一次采样的攻击框与受击框。
struct HitboxesComponent
{
    // 攻击碰撞框列表。
    std::vector<WorldBox> attack;
    // 受击碰撞框列表。
    std::vector<WorldBox> damage;
    // 移动和推挤半径，房间物件缺少受击框时也用于补框。
    Fixed radius;
    // 命中深度全长。0 表示采用动作框自身的深度。
    Fixed depth;
    // 本次采样发生的逻辑帧。
    uint64_t sampledFrame = 0;
    MG_REFLECT(HitboxesComponent, attack, damage, radius, depth, sampledFrame)
};
}  // namespace mugen::sim
