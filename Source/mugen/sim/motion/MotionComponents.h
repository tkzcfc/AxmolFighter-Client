#pragma once
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/math/FixedVec3.h"

namespace mugen::sim
{
// 实体的世界坐标、朝向和缩放。
struct TransformComponent
{
    // X 横向、Y 高度、Z 纵深。
    FixedVec3 position;
    // 水平朝向，仅取 -1 或 1。
    int32_t towardX = 1;
    // 朝向对应的 X 方向向量。
    Fixed vectorX = Fixed::fromInt(1);
    // 朝向对应的 Z 方向向量。
    Fixed vectorZ;
    // 逻辑碰撞框缩放倍率。
    Fixed scale = Fixed::fromInt(1);
    MG_REFLECT(TransformComponent, position, towardX, vectorX, vectorZ, scale)
};
// 实体的位移曲线、积分状态与接触结果。
struct DisplacementComponent
{
    // 当前位移已推进的毫秒数。
    Fixed elapsedMs;
    // 三轴速度保持时长（毫秒）。
    FixedVec3 velocityTime;
    // 三轴加速度，横向和纵深在积分时计入方向。
    FixedVec3 acceleration;
    // 三轴加速时长（毫秒）。
    FixedVec3 accelerationTime;
    // 地面与地图修正后的本帧位移，不含后续跟随。
    FixedVec3 offset;
    // 移动时的三轴倍率，禁行时也用于横向和纵深。
    FixedVec3 velocityScale{Fixed::fromInt(1), Fixed::fromInt(1), Fixed::fromInt(1)};
    // 非移动状态下的默认速度缩放。
    Fixed defaultVelocityScale = Fixed::fromInt(1);
    // 垂直方向重力倍率。
    Fixed gravity = Fixed::fromInt(1);
    // 落地反弹倍率。
    Fixed bounces;
    // 逻辑时间的额外缩放倍率。
    Fixed extraTimeScale = Fixed::fromInt(1);
    // 控制速度经积分和落地响应后留给下一帧。
    FixedVec3 velocity;
    // 当前位移配置标识（-1 无）。
    int32_t curveId = -1;
    bool brake = false;  // 落地响应前三轴速度均为零。
    bool air = false;    // 离地且正在下落。
    bool floor = false;  // 撞地达到反弹条件，策略仍可阻止反弹。
    bool lie = false;    // 贴地静止或落地未达到反弹条件。
    bool wall = false;   // 地图边界修正了位置。
    int32_t floorPolicy = 0;  // 当前片段的落地策略。
    int32_t wallPolicy = 0;   // 当前片段的撞墙策略。
    bool endOnBrake = false;  // 刹停时结束片段。
    // 受击后浮空值耗尽时禁止反弹。
    bool noFloorBounce = false;
    MG_REFLECT(DisplacementComponent, elapsedMs, velocityTime, acceleration, accelerationTime, offset, velocityScale,
               defaultVelocityScale, gravity, bounces, extraTimeScale, velocity, curveId,
               brake, air, floor, lie, wall, floorPolicy, wallPolicy, endOnBrake, noFloorBounce)
};
}  // namespace mugen::sim
