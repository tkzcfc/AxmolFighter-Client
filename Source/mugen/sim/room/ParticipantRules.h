#pragma once
#include <cstdint>

namespace mugen::sim
{
class World;
namespace room::rules
{
// 移除 PvE 当前地图槽位及其归属实体，保留初始参战名单和副本参数。
void removeParticipant(World& world, uint32_t slot);
}
}
