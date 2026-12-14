#pragma once

#include "mugen/sim/World.h"
#include "mugen/sim/ai/BehaviorTree.h"

namespace mugen::sim::debug
{
// 节点完成时的值拷贝，不借用组件或配置。
struct AiTraceEvent
{
    uint64_t frame;                           // 决策帧。
    Entity entity;                            // 含代数的实体句柄。
    int32_t treeId;                           // 树配置编号。
    int32_t nodeId;                           // 节点配置编号。
    int branch;                               // 零基优先级，根为 -1。
    std::optional<ai::BehaviorStatus> status; // 跳过的分支没有返回值。
};

// 调用方负责消费事件，模拟层不持有日志。
class AiTraceSink
{
public:
    // 接收器由调用方销毁，须晚于挂载作用域。
    virtual ~AiTraceSink() = default;
    // 同步接收完成顺序的事件，回调返回后事件引用失效。
    virtual void record(const AiTraceEvent& event) = 0;
};

// 世界和接收器须比作用域长寿，嵌套作用域须按逆序销毁。
// 挂载期间禁止移动、交换、覆盖或销毁任一对象。移动世界会复制裸指针，
// 析构时只能恢复原地址的绑定，因此须先退出作用域，再移动并重新挂载。
class ScopedAiTrace
{
public:
    // 支持同一世界嵌套观察。
    ScopedAiTrace(World& world, AiTraceSink& sink) : m_world(world), m_previous(world.m_aiTraceSink)
    {
        world.m_aiTraceSink = &sink;
    }
    // 离开作用域即恢复之前的接收器。
    ~ScopedAiTrace() { m_world.m_aiTraceSink = m_previous; }
    // 每次挂载只能由一个作用域恢复。
    ScopedAiTrace(const ScopedAiTrace&) = delete;
    // 禁止覆盖尚未恢复的绑定。
    ScopedAiTrace& operator=(const ScopedAiTrace&) = delete;

private:
    World& m_world;          // 借用目标。
    AiTraceSink* m_previous; // 外层接收器。
};
} // namespace mugen::sim::debug
