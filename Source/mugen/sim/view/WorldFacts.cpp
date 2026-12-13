#include "mugen/sim/view/WorldFacts.h"
#include "mugen/sim/World.h"

namespace mugen::sim::view
{
// 输入由当前 tick 的调用方持有，帧外不可借用。
const FrameInput& readTickInput(const World& world)
{
    return *world.m_input;
}
}  // namespace mugen::sim::view
