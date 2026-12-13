#pragma once
#include "mugen/core/math/Fixed.h"
#include "mugen/core/ecs/Entity.h"

namespace mugen::sim
{
class World;
namespace displacement
{
// 单轴积分结果。
struct AxisStep
{
    Fixed offset;    // 本步位移，尚未修正边界。
    Fixed velocity;  // 本步结束时的速度。
};
// time 为本步结束时的累计毫秒数，dt 为本步时长。
AxisStep integrate(Fixed time,
                   Fixed velocity,
                   Fixed acceleration,
                   Fixed accelerationTime,
                   Fixed velocityTime,
                   Fixed dt,
                   Fixed gravity = {});
namespace rules
{
// id 为 -1 时保持原状并返回成功。配置缺失返回 false，替换时先发 Replaced 再发 Began。
bool set(World& world, Entity entity, int32_t id);
// 重置速度和加速度，恢复默认重力。endAirborne 为假时保留空中曲线，交给后续结算。
void reset(World& world, Entity entity, bool endAirborne = true);
// 速度与加速度都耗尽时发出 Ended，并清掉活动曲线 id。
void settle(World& world, Entity entity);
}  // namespace rules
}  // namespace displacement
}  // namespace mugen::sim
