#pragma once
#include <cstdint>

namespace mugen::sim
{
// 玩家点按方向时的走跑方式，随玩家配置进入战斗。
enum class ClickRunMode : uint8_t
{
    // 方向点按直接跑。
    Run = 0,
    // 方向第一次点按走、连点改跑。
    WalkThenRun = 1,
};
}  // namespace mugen::sim
