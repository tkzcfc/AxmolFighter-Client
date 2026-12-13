#pragma once

namespace mugen::sim
{
class World;
struct ContactEvent;
namespace combat::rules
{
struct HitContext;

// 接触路由只校验结构、逻辑可用性和阵营；缺少命中行仍可走配置的接触 Buff。
bool routeContact(World& world, const ContactEvent& contact, HitContext& ctx);
}  // namespace combat::rules
}  // namespace mugen::sim
