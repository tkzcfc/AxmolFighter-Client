#pragma once
#include "mugen/core/ecs/Entity.h"
#include "mugen/conf/tables/EntityTables.h"

namespace mugen::sim
{
class World;
namespace room::rules
{
// 收集入口决定是否允许尚未落地的运行时物品。
enum class GoodsCollectMode : uint8_t
{
    // 物理接触只接纳待机物品。
    Physical,
    // FinalBoss 自动拾取也接纳抛射中的物品。
    Automatic
};
// 一次性准入收集：锁定拾取者、记录放置、授予钥匙并共用收集动作与音效。
bool acceptGoodsCollect(World& world, Entity goods, Entity collector, const conf::GoodsConfig& config,
                        GoodsCollectMode mode);
}  // namespace room::rules
}  // namespace mugen::sim
