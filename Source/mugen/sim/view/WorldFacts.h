#pragma once

namespace mugen::sim
{
class World;
struct FrameInput;

namespace view
{
// 仅在该世界的 tick 内同步读取，输入及其子对象的引用不得跨帧保留。
const FrameInput& readTickInput(const World& world);
}  // namespace view
}  // namespace mugen::sim
