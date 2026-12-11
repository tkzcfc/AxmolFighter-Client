#pragma once
#include <cstdint>

namespace mugen::sim
{
class World;
namespace room::rules
{
// 仅移除 PvE 当前地图槽位及其归属实体，不修改初始 roster 或副本参数。
void removeParticipant(World& world, uint32_t slot);
}
}
