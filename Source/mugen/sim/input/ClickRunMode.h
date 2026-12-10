#pragma once
#include <cstdint>

namespace mugen::sim
{
// 方向点按的走跑选项：第一次走或连点跑；PlayerSetup 与玩家控制共用。当前不驱动移动。
enum class ClickRunMode : uint8_t
{
    // 方向点按直接跑。
    Run = 0,
    // 方向第一次点按走、连点改跑。
    WalkThenRun = 1,
};
}  // namespace mugen::sim
