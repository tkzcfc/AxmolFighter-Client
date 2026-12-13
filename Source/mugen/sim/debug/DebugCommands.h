#pragma once
#include "mugen/core/ecs/Entity.h"
#include "mugen/conf/SkillEntryKey.h"

namespace mugen::sim
{
class World;
namespace debug
{
// 按技能簿条目写入调试施法意图。成功表示已写入，实际施放还要通过本帧技能请求判定。
bool debugCastEntry(World& world, Entity player, SkillEntryKey entry);
}
}
