#pragma once
#include "mugen/sim/World.h"
#include "mugen/sim/Events.h"

namespace mugen::sim
{
namespace effect::rules
{
// 按配置和基准实体放置特效，ground 为真时贴地。
void placeFrom(World& world, Entity entity, Entity base, bool ground);
// 按主人位姿和技能来源提交特效出生请求。
void spawnFromRole(World& world, Entity owner, int32_t effectId, const SourceContext& source);
// 战斗归属与放置基准独立；可选根引用只供出生时登记，普通调用保持空引用。
void spawnFromBase(World& world, Entity owner, Entity base, int32_t effectId, const SourceContext& source,
                   AbilityRef abilityRootCreator = {});
// 后继特效：主人与技能来源沿用父特效，放置以父特效当前位置为基准。
void spawnChild(World& world, Entity parent, int32_t effectId);
// 同配置同目标的受击特效可在新接触点重播，否则提交出生请求。
void spawnHitEffect(World& world, Entity owner, Entity sourceEffect, int32_t effectId, Entity hitEntity,
                    const SourceContext& source, const ContactEvent& contact);
}  // namespace effect::rules
}  // namespace mugen::sim
