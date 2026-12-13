#pragma once

namespace mugen::sim
{
class World;
struct ContactEvent;
namespace combat::rules
{
struct HitContext;

// 路由成功时填充接触上下文，命中次数与间隔不影响接触 Buff 的路由。
bool routeContact(World& world, const ContactEvent& contact, HitContext& ctx);
}  // namespace combat::rules
}  // namespace mugen::sim
