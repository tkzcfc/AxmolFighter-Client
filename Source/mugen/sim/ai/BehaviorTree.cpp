#include "mugen/sim/ai/BehaviorTree.h"

namespace mugen::sim::ai
{
namespace
{
using conf::battle::AiNodeDef;
using conf::battle::AiNodeKind;
using conf::battle::AiTreeDef;

// 嵌套条件组沿用根分支的优先级，递归深度由配置校验限制。
struct Branch
{
    const AiTreeDef& tree;    // 子节点索引所属的配置。
    BehaviorContext& context; // 当前决策共享的上下文。
    uint8_t priority;         // 根节点下的零基位置。
    BehaviorObserver* observer; // 仅在本次遍历期间借用。

    // 按稠密索引执行分支内的节点。
    BehaviorStatus tick(uint16_t index) const;
};

// 同类节点共享无状态实现，参数来自当前配置记录。
class BehaviorNode
{
public:
    // 执行当前节点并向父节点传递结果。
    virtual BehaviorStatus tick(const Branch& branch, const AiNodeDef& node) const = 0;

protected:
    // 实现对象具有静态存储期，禁止通过基类释放。
    ~BehaviorNode() = default;
};

// 条件选择器只在子项失败时继续。
class Selector final : public BehaviorNode
{
public:
    // 保留首个成功或运行中的结果。
    BehaviorStatus tick(const Branch& branch, const AiNodeDef& node) const override
    {
        for (uint16_t child : node.children)
        {
            const auto status = branch.tick(child);
            if (status != BehaviorStatus::Failure)
                return status;
        }
        return BehaviorStatus::Failure;
    }
};

// 序列按配置顺序执行条件和动作。
class Sequence final : public BehaviorNode
{
public:
    // 短路避免前置条件失败后仍消耗随机数或触发动作。
    BehaviorStatus tick(const Branch& branch, const AiNodeDef& node) const override
    {
        for (uint16_t child : node.children)
        {
            const auto status = branch.tick(child);
            if (status != BehaviorStatus::Success)
                return status;
        }
        return BehaviorStatus::Success;
    }
};

// 原子条件统一处理取反。
class Condition final : public BehaviorNode
{
public:
    // 每次访问只求值一次，包括概率条件。
    BehaviorStatus tick(const Branch& branch, const AiNodeDef& node) const override
    {
        const bool passed = branch.context.test(node) != node.negate;
        return passed ? BehaviorStatus::Success : BehaviorStatus::Failure;
    }
};

// 警戒效果先于分支末尾的动作生效。
class EnterAlert final : public BehaviorNode
{
public:
    // 警戒本身不阻断序列。
    BehaviorStatus tick(const Branch& branch, const AiNodeDef&) const override
    {
        branch.context.enterAlert();
        return BehaviorStatus::Success;
    }
};

// 动作的实际执行交给上下文。
class Action final : public BehaviorNode
{
public:
    // 直接传递尝试结果，让失败的动作可在同帧回落。
    BehaviorStatus tick(const Branch& branch, const AiNodeDef& node) const override
    {
        return branch.context.act(node, branch.priority);
    }
};

// 按已校验的节点种类选择共享实现。
BehaviorStatus Branch::tick(uint16_t index) const
{
    static const Selector selector;
    static const Sequence sequence;
    static const Condition condition;
    static const EnterAlert enterAlert;
    static const Action action;

    const auto& node = tree.nodes[index];
    const auto run = [&](const BehaviorNode& implementation) {
        const auto result = implementation.tick(*this, node);
        if (observer)
            observer->visit(tree.id, node.id, priority, result);
        return result;
    };
    switch (node.kind)
    {
    case AiNodeKind::Selector:
        return run(selector);
    case AiNodeKind::Sequence:
        return run(sequence);
    case AiNodeKind::Always:
    case AiNodeKind::Alerted:
    case AiNodeKind::Provoked:
    case AiNodeKind::HasTarget:
    case AiNodeKind::TargetInSight:
    case AiNodeKind::TargetOutsideChase:
    case AiNodeKind::SkillReady:
    case AiNodeKind::LastActionIs:
    case AiNodeKind::HpBelowPercent:
    case AiNodeKind::ChancePercent:
        return run(condition);
    case AiNodeKind::EnterAlert:
        return run(enterAlert);
    case AiNodeKind::Idle:
    case AiNodeKind::CastWakeSkill:
    case AiNodeKind::CastIdleSkill:
    case AiNodeKind::CastBestSkill:
    case AiNodeKind::Chase:
    case AiNodeKind::Patrol:
    case AiNodeKind::Wander:
        return run(action);
    }
    return BehaviorStatus::Failure;
}
} // namespace

// 节点图已在配置发布前完成校验。
BehaviorTree::BehaviorTree(const AiTreeDef& tree) : m_tree(tree) {}

// 失败动作可能改变抢占限制，必须在抵达每个分支时重新询问。
BehaviorStatus BehaviorTree::tick(BehaviorContext& context, BehaviorObserver* observer) const
{
    const auto& branches = m_tree.nodes.front().children;
    auto status = BehaviorStatus::Failure;
    for (uint8_t priority = 0; priority < branches.size(); ++priority)
    {
        if (!context.canTry(priority))
        {
            if (observer)
                observer->visit(m_tree.id, m_tree.nodes[branches[priority]].id, priority, std::nullopt);
            continue;
        }
        const Branch branch{m_tree, context, priority, observer};
        status = branch.tick(branches[priority]);
        if (status != BehaviorStatus::Failure)
            break;
    }
    if (observer)
        observer->visit(m_tree.id, m_tree.nodes.front().id, -1, status);
    return status;
}
} // namespace mugen::sim::ai
