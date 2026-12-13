#pragma once
#include "mugen/core/ecs/Entity.h"
#include "mugen/sim/skill/SkillEntryKey.h"

namespace mugen::sim
{
class World;
namespace debug
{
// 调试面板 Cast：对空闲或可移动角色按槽位开始施法。
bool debugCastEntry(World& world, Entity player, SkillEntryKey entry);
}
}
