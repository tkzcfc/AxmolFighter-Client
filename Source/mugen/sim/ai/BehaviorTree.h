#pragma once

#include "mugen/conf/battle/AiTreeDef.h"
#include <cstdint>

namespace mugen::sim::ai
{
// 节点返回值决定父节点是否继续遍历。
enum class BehaviorStatus
{
    Failure, // 选择器可尝试下一项。
    Success, // 序列可执行下一项。
    Running, // 本次决策到此结束。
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
    // 每次从最高优先级开始决策。
    BehaviorStatus tick(BehaviorContext& context) const;

private:
    const conf::battle::AiTreeDef& m_tree; // 只读节点图。
};
} // namespace mugen::sim::ai
