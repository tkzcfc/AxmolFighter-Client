#include "mugen/conf/battle/AiTreeDef.h"

#include <set>

namespace mugen::conf::battle
{
namespace
{
// 诊断使用源表的稳定标识，方便调整节点顺序后定位。
bool rejectNode(const AiNodeDef& node, std::string& error, const std::string& reason)
{
    error = "node " + std::to_string(node.id) + ": " + reason;
    return false;
}

// 先验证本地字段，后续遍历才能安全地索引描述表和非空子列表。
bool validateNodeFields(const AiNodeDef& node, std::string& error)
{
    const auto index = static_cast<uint8_t>(node.kind);
    if (index >= kAiNodeDescriptors.size())
        return rejectNode(node, error, "invalid kind");
    const auto& descriptor = kAiNodeDescriptors[index];
    if (node.children.size() < descriptor.minChildren || node.children.size() > descriptor.maxChildren)
        return rejectNode(node, error, "invalid number of children");
    if (node.negate && !descriptor.allowNegate)
        return rejectNode(node, error, "negate is only valid on condition leaves");
    if (node.cooldownMs < 0 || (node.cooldownMs != 0 && !descriptor.allowCooldown))
        return rejectNode(node, error, "invalid cooldownMs");
    switch (descriptor.parameter)
    {
    case AiNodeParameter::Unused:
        if (node.value != 0) return rejectNode(node, error, "unexpected value");
        break;
    case AiNodeParameter::Action:
        if (node.value < 0 || static_cast<size_t>(node.value) >= kAiActionNames.size())
            return rejectNode(node, error, "invalid AiAction value");
        break;
    case AiNodeParameter::Percent:
        if (node.value < 0 || node.value > 100)
            return rejectNode(node, error, "percentage must be in [0, 100]");
        break;
    }
    return true;
}

// 分支内只有最后一个直属条件可以消耗随机数，子组必须是纯判断。
bool validateCondition(const AiTreeDef& tree, const AiNodeDef& node, uint16_t depth, bool allowChance,
                       size_t& visited, std::string& error)
{
    if (depth > kMaxAiTreeDepth) return rejectNode(node, error, "tree exceeds depth limit");
    ++visited;
    if (node.kind == AiNodeKind::ChancePercent && !allowChance)
        return rejectNode(node, error, "ChancePercent must be the final direct condition");
    if (node.children.empty() && !kAiNodeDescriptors[static_cast<uint8_t>(node.kind)].allowNegate)
        return rejectNode(node, error, "expected a condition");
    for (const auto child : node.children)
        if (!validateCondition(tree, tree.nodes[child], depth + 1, false, visited, error)) return false;
    return true;
}
}  // namespace

// 根无入边，其余节点至多一条入边，因此根可达部分无环；未访问部分含孤点或独立环。
bool validateAiTree(const AiTreeDef& tree, std::string& error)
{
    error.clear();
    if (tree.id <= 0)
    {
        error = "tree id must be positive";
        return false;
    }
    if (tree.nodes.empty() || tree.nodes.size() > kMaxAiTreeNodes)
    {
        error = "tree must contain 1 to 256 nodes";
        return false;
    }
    std::set<int32_t> ids;
    std::array<bool, kMaxAiTreeNodes> hasParent{};
    for (const auto& node : tree.nodes)
    {
        if (node.id <= 0 || !ids.insert(node.id).second)
            return rejectNode(node, error, "id must be positive and unique");
        if (!validateNodeFields(node, error)) return false;
        for (const auto child : node.children)
        {
            if (child >= tree.nodes.size()) return rejectNode(node, error, "child index out of range");
            if (child == 0) return rejectNode(node, error, "root cannot be a child");
            if (hasParent[child]) return rejectNode(node, error, "duplicate child or multiple parents");
            hasParent[child] = true;
        }
    }

    const auto& root = tree.nodes.front();
    if (root.kind != AiNodeKind::Selector || root.children.size() > kMaxAiBranches)
        return rejectNode(root, error, "root must be a Selector with 1 to " + std::to_string(kMaxAiBranches) + " branches");
    size_t visited = 1;
    for (const auto index : root.children)
    {
        const auto& branch = tree.nodes[index];
        if (branch.kind != AiNodeKind::Sequence)
            return rejectNode(branch, error, "branch must be a Sequence");
        const auto& action = tree.nodes[branch.children.back()];
        if (!kAiNodeDescriptors[static_cast<uint8_t>(action.kind)].allowCooldown)
            return rejectNode(action, error, "branch must end with an action");
        visited += 2;
        size_t conditions = branch.children.size() - 1;
        if (conditions > 0 && tree.nodes[branch.children[conditions - 1]].kind == AiNodeKind::EnterAlert)
        {
            --conditions;
            ++visited;
        }
        for (size_t i = 0; i < conditions; ++i)
            if (!validateCondition(tree, tree.nodes[branch.children[i]], 3, i + 1 == conditions, visited, error))
                return false;
    }
    if (visited != tree.nodes.size()) return rejectNode(root, error, "unreachable nodes or disconnected cycle");
    return true;
}
}  // namespace mugen::conf::battle
