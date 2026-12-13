#include "mugen/sim/view/WorldFacts.h"
#include "mugen/sim/World.h"

namespace mugen::sim::view
{
// 直接借用已安装的输入，保持原有采样位置和生命周期前置条件。
const FrameInput& readTickInput(const World& world)
{
    return *world.m_input;
}
}  // namespace mugen::sim::view
