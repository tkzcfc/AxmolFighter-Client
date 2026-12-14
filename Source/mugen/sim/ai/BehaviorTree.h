#pragma once

#include "mugen/conf/battle/AiTreeDef.h"
#include <cstdint>
#include <optional>

namespace mugen::sim::ai
{
// 节点返回值决定父节点是否继续遍历。
enum class BehaviorStatus
{
    Failure, // 选择器可尝试下一项。
    Success, // 序列可执行下一项。
    Running, // 本次决策到此结束。
};

// 单次遍历的只读观察接口，空状态表示优先级检查跳过该分支。
class BehaviorObserver
{
public:
    // 观察器由调用方持有，须覆盖整次遍历。
    virtual ~BehaviorObserver() = default;
    // 根节点使用 -1，其余节点沿用所在分支的优先级。
    virtual void visit(int32_t treeId, int32_t nodeId, int branch, std::optional<BehaviorStatus> status) = 0;
};

// 单次决策的外部状态与操作，由调用方提供。
class BehaviorContext
{
public:
    // 允许通过基类销毁上下文。
    virtual ~BehaviorContext() = default;
    // 按当前状态判断根分支是否可尝试。
    virtual bool canTry(uint8_t branch) const = 0;
    // 返回原始条件值，取反由条件节点统一处理。
    virtual bool test(const conf::battle::AiNodeDef& node) = 0;
    // 进入警戒，后续动作失败也保留此效果。
    virtual void enterAlert() = 0;
    // 以根分支的优先级尝试动作。
    virtual BehaviorStatus act(const conf::battle::AiNodeDef& node, uint8_t branch) = 0;
};

// 无状态执行器，配置须已通过校验且在借用期间保持有效。
class BehaviorTree
{
public:
    // 借用整棵树，多个决策可共享同一份配置。
    explicit BehaviorTree(const conf::battle::AiTreeDef& tree);
    // 每次从最高优先级开始决策，仅在本次调用中同步通知可选观察器。
    BehaviorStatus tick(BehaviorContext& context, BehaviorObserver* observer = nullptr) const;

private:
    const conf::battle::AiTreeDef& m_tree; // 只读节点图。
};
} // namespace mugen::sim::ai
