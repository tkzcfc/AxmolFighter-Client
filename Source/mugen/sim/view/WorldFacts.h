#pragma once

namespace mugen::sim
{
class World;
struct FrameInput;

namespace view
{
// 仅供 tick 中的同步消费者读取；引用及其子对象不得保留到 tick 之外。
// 调用时必须正在执行该世界的 tick，不提供帧外替代输入。
const FrameInput& readTickInput(const World& world);
}  // namespace view
}  // namespace mugen::sim
