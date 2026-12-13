#pragma once
#include "mugen/core/ecs/Entity.h"
#include <cstdint>

namespace mugen::sim
{
class World;
namespace timeline::rules
{
// 进入指定片段：播放动作、准入片段 Buff、覆盖位移，并写入落地/撞墙/刹停策略。
// effect 为 true 时读取特效片段表。deferAdvance 为 true 时，下一次时间轴遍历只消费该标记不推进。
// 配置缺失返回 false。
bool enterClip(World& world, Entity entity, int32_t clipId, bool effect, bool deferAdvance);
// 退出当前片段：移除片段 Buff，并清掉位移策略。没有当前片段时直接返回。
void exitClip(World& world, Entity entity);
// 推进计时并派发到期提示。配置缺失或动作完成且尾延时到期时返回 true。
bool advanceClip(World& world, Entity entity);
// 未结束的片段按控制模式调整朝向和速度，进入时转向的模式不重复处理。
void applyClipControl(World& world, Entity entity);
}  // namespace timeline::rules
}  // namespace mugen::sim
