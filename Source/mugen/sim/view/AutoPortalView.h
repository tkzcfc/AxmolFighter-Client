#pragma once

#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/FixedVec3.h"
#include <optional>

namespace mugen::sim
{
class World;

namespace view
{
// 自动前往未探索房间的当前移动目标。
struct AutoPortalView
{
    // 从玩家到钥匙、门中心或临时脱离点的位移。
    FixedVec3 delta;
    // 上次接触仍有效，必须先离开门的接触范围。
    bool needsReentry = false;
};

// 房间结构上是否有通向其他房间的门，不受临时准入条件影响。
bool hasRoomExit(const World& world);

// 清场后先拾钥匙，再寻门；拾取和传送仍由玩家接触触发。
std::optional<AutoPortalView> readAutoPortal(const World& world, Entity player);
}  // namespace view
}  // namespace mugen::sim
