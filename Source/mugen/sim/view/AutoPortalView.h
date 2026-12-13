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
    // 从玩家到门中心或临时脱离点的位移。
    FixedVec3 delta;
    // 上次接触仍有效，必须先离开门的接触范围。
    bool needsReentry = false;
};

// 只读查询可通行的前进门，实际传送仍由玩家首次接触触发。
std::optional<AutoPortalView> readAutoPortal(const World& world, Entity player);
}  // namespace view
}  // namespace mugen::sim
