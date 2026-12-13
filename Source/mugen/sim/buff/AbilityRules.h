#pragma once
#include "mugen/sim/base/SpawnStage.h"

namespace mugen::sim
{
class World;
}

namespace mugen::sim::buff::rules
{
// 校验根请求的创建者；空身份属于普通特效，非活动能力仍可交付。
bool validRootCreator(World& world, AbilityRef creator);
// 无回调装配完成后、首个出生回调前追加根；创建者已通过校验。
void registerRoot(World& world, AbilityRef creator, Entity entity);
// 每次出生回调后按身份重查，停止保留的历史不能越过回收标签。
bool continueRootBirth(World& world, Entity entity, AbilityRef creator);
}  // namespace mugen::sim::buff::rules
