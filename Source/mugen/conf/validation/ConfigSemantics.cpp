#include "ConfigSemantics.h"

#include "mugen/conf/ConfigFormat.h"
#include "mugen/conf/battle/AiTreeDef.h"

#include <algorithm>
#include <initializer_list>
#include <set>
#include <string>

namespace mugen::conf::battle
{
namespace
{
// 诊断使用源表的稳定标识，方便调整节点顺序后定位。
bool rejectNode(const AiNodeDef& node, std::string& error, const char* reason)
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
        return rejectNode(root, error, "root must be a Selector with 1 to 8 branches");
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

namespace mugen::conf
{
namespace
{
using namespace battle;

// 每次诊断都保留表、行和完整字段路径。
bool requireValue(bool accepted, const char* table, int32_t id, const std::string& path, int64_t value)
{
    if (!accepted)
        MG_LOG_E("Config semantic error: table={} row={} field={} value={}", table, id, path, value);
    return accepted;
}

// 稀疏域使用明确成员集合，不能用最大值推断中间成员。
bool member(int64_t value, std::initializer_list<int64_t> domain)
{
    return std::find(domain.begin(), domain.end(), value) != domain.end();
}

// 检查由声明确定的连续数值域。
template <class T>
bool range(T value, int32_t low, int32_t high, const char* table, int32_t id, const std::string& path)
{
    const auto code = static_cast<int64_t>(value);
    return requireValue(code >= low && code <= high, table, id, path, code);
}

// 检查由声明确定的稀疏数值域。
template <class T>
bool domain(T value, std::initializer_list<int64_t> values, const char* table, int32_t id, const std::string& path)
{
    const auto code = static_cast<int64_t>(value);
    return requireValue(member(code, values), table, id, path, code);
}

// 两类归档片段保留相同的控制和位移策略。
template <class T>
bool clip(const T& row, const char* table)
{
    if (!range(row.control.mode, -1, 3, table, row.id, "control.mode") ||
        !range(row.displacementPolicy.wall, 0, 3, table, row.id, "displacementPolicy.wall") ||
        !range(row.displacementPolicy.floor, 0, 1, table, row.id, "displacementPolicy.floor"))
        return false;
    for (size_t i = 0; i < row.cues.size(); ++i)
        if (!range(row.cues[i].kind, 0, 11, table, row.id, "cues[" + std::to_string(i) + "].kind"))
            return false;
    return true;
}

// 目标键的值域取决于其类别；Command 的零值是已定义的通配。
bool targets(const std::vector<sim::SkillEntryKey>& keys, const char* table, int32_t id, const std::string& path)
{
    for (size_t i = 0; i < keys.size(); ++i)
    {
        const auto& key = keys[i];
        const auto field = path + "[" + std::to_string(i) + "]";
        if (!range(key.kind, 1, 5, table, id, field + ".kind")) return false;
        bool valid = false;
        switch (key.kind)
        {
        case sim::SkillEntryKind::BasicAction: valid = key.value >= 1 && key.value <= 4; break;
        case sim::SkillEntryKind::Hotbar: valid = key.value >= 1 && key.value <= 12; break;
        case sim::SkillEntryKind::Command: valid = key.value >= 0; break;
        case sim::SkillEntryKind::Monster: valid = key.value >= 0; break;
        case sim::SkillEntryKind::MonsterSpecial: valid = key.value >= 1 && key.value <= 3; break;
        }
        if (!requireValue(valid, table, id, field + ".value", key.value)) return false;
    }
    return true;
}

// 子类字段只在对应谓词种类下解释，普通 id 不作为通用外键处理。
bool predicate(const Predicate& pred, const char* table, int32_t id, const std::string& path)
{
    if (!range(pred.kind, 0, 13, table, id, path + ".kind") ||
        !range(pred.subject, 0, 2, table, id, path + ".subject") ||
        !range(pred.effect, 0, 3, table, id, path + ".effect") ||
        !targets(pred.targets, table, id, path + ".targets")) return false;
    constexpr uint32_t roleTagMask = (1u << kRoleTagMaxCode) - 1u;
    const auto tags = static_cast<uint32_t>(pred.roleTags);
    if (!requireValue((tags & ~roleTagMask) == 0, table, id, path + ".roleTags", tags)) return false;
    bool valid = true;
    switch (pred.kind)
    {
    case PredKind::None:
    case PredKind::HasRule:
    case PredKind::HasBuff:
    case PredKind::HasBuffType: break;
    case PredKind::HasFlag:
        if (!range(pred.id, 1, 13, table, id, path + ".id")) return false;
        break;
    case PredKind::Motion: valid = member(pred.subKind, {1,2,3,4}); break;
    case PredKind::Ratio: valid = member(pred.subKind, {1,2,3}); break;
    case PredKind::Delta: valid = member(pred.subKind, {1,2,3,4,5}); break;
    case PredKind::RoleType: valid = member(pred.subKind, {1,2,3,4}); break;
    case PredKind::Skill: valid = member(pred.subKind, {1,2,3,4,5,6,7,8,10,11,12}); break;
    case PredKind::Artifact: valid = member(pred.subKind, {1,2}); break;
    case PredKind::Event: valid = member(pred.subKind, {1,2,3,4,5,6}); break;
    case PredKind::Timer: valid = member(pred.subKind, {1,2,3}); break;
    case PredKind::Misc: valid = member(pred.subKind, {1,2,3,5}); break;
    }
    return requireValue(valid, table, id, path + ".subKind", pred.subKind);
}

// 每个条件列表都走相同的字段路径校验。
bool predicates(const std::vector<Predicate>& values, const char* table, int32_t id, const std::string& path)
{
    for (size_t i = 0; i < values.size(); ++i)
        if (!predicate(values[i], table, id, path + "[" + std::to_string(i) + "]")) return false;
    return true;
}

// 资源和计数池只在读取它们的表达式中要求非空语义。
bool expression(const ValueExpr& value, const char* table, int32_t id, const std::string& path)
{
    if (!range(value.kind, 0, 18, table, id, path + ".kind") ||
        !range(value.res, 0, 5, table, id, path + ".res")) return false;
    switch (value.kind)
    {
    case ValueKind::MaxRatio:
    case ValueKind::Lost:
    case ValueKind::Cur:
    case ValueKind::CurMul:
    case ValueKind::RegOfMax:
        return range(value.res, 1, 5, table, id, path + ".res");
    case ValueKind::TypeCount:
    case ValueKind::MaxTimes:
        return domain(value.pool, {1,2}, table, id, path + ".pool");
    case ValueKind::None:
    case ValueKind::Const:
    case ValueKind::PerStack:
    case ValueKind::HpAmount:
    case ValueKind::BaseMaxHp:
    case ValueKind::SpeedBonus:
    case ValueKind::CoolingSlots:
    case ValueKind::CoolingSlotTable:
    case ValueKind::ComboTable:
    case ValueKind::LastDamage:
    case ValueKind::Reg:
    case ValueKind::HpMaxAdjust: break;
    }
    return true;
}

// 所有 op 容器逐项校验，空作用也保留有限枚举与载荷检查。
bool operations(const std::vector<BuffOp>& ops, const char* table, int32_t id, const std::string& path)
{
    for (size_t i = 0; i < ops.size(); ++i)
    {
        const auto& op = ops[i];
        const auto field = path + "[" + std::to_string(i) + "]";
#define MG_CHECK_RANGE(name, low, high) if (!range(op.name, low, high, table, id, field + "." #name)) return false
        MG_CHECK_RANGE(kind, 0, 28);
        MG_CHECK_RANGE(effect, 0, 3);
        MG_CHECK_RANGE(flag, 0, 13);
        MG_CHECK_RANGE(field, 0, 5);
        MG_CHECK_RANGE(immune, 0, 3);
        MG_CHECK_RANGE(to, 0, 5);
        MG_CHECK_RANGE(pick, 0, 3);
        MG_CHECK_RANGE(by, 0, 3);
        MG_CHECK_RANGE(stacks, 0, 2);
        MG_CHECK_RANGE(cdTarget, 0, 6);
        MG_CHECK_RANGE(cdMode, 0, 6);
        MG_CHECK_RANGE(watch, 0, 2);
        MG_CHECK_RANGE(state, 0, 3);
        MG_CHECK_RANGE(visual, 0, 4);
        MG_CHECK_RANGE(countBy, 0, 3);
        MG_CHECK_RANGE(stackCmp, 0, 4);
        MG_CHECK_RANGE(res, 0, 5);
#undef MG_CHECK_RANGE
        if (!domain(op.scope, {0,1,2,3,4,5,7}, table, id, field + ".scope") ||
            !domain(op.stat, {-1,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,100,101,102,103,106,108,109,111,112,113,114,115,200,201,202,203,204,205,206,207,208,209,210,300}, table, id, field + ".stat") ||
            !predicate(op.when, table, id, field + ".when") ||
            !expression(op.value, table, id, field + ".value") ||
            !targets(op.targets, table, id, field + ".targets") ||
            !predicates(op.predicates, table, id, field + ".predicates")) return false;
        // 未使用字段可以保留 None；解释器读取的枚举必须表达具体操作。
        switch (op.kind)
        {
        case BuffOpKind::Stat:
            if (!requireValue(op.stat != BuffStat::None, table, id, field + ".stat", static_cast<int32_t>(op.stat))) return false;
            break;
        case BuffOpKind::Flag:
            if (!range(op.flag, 1, 13, table, id, field + ".flag")) return false;
            break;
        case BuffOpKind::SkillMod:
            if (!range(op.field, 1, 5, table, id, field + ".field") ||
                !requireValue(op.scope != SkillScope::None, table, id, field + ".scope", static_cast<int32_t>(op.scope))) return false;
            break;
        case BuffOpKind::Immune:
            if (!range(op.immune, 1, 3, table, id, field + ".immune")) return false;
            break;
        case BuffOpKind::Visual:
            if (!range(op.visual, 1, 4, table, id, field + ".visual")) return false;
            break;
        case BuffOpKind::Resource:
            if (!range(op.res, 1, 5, table, id, field + ".res")) return false;
            break;
        case BuffOpKind::Remove:
            if (!range(op.by, 1, 3, table, id, field + ".by")) return false;
            break;
        case BuffOpKind::Cooldown:
            if (!range(op.cdTarget, 1, 6, table, id, field + ".cdTarget") ||
                !range(op.cdMode, 1, 6, table, id, field + ".cdMode")) return false;
            break;
        case BuffOpKind::Watch:
            if (!range(op.watch, 1, 2, table, id, field + ".watch")) return false;
            break;
        case BuffOpKind::StateTimer:
            if (!range(op.state, 1, 3, table, id, field + ".state")) return false;
            break;
        case BuffOpKind::Count:
            if (!range(op.countBy, 1, 3, table, id, field + ".countBy")) return false;
            break;
        case BuffOpKind::Apply:
            if (op.to == ApplyTo::Area && !range(op.i0, 1, 10, table, id, field + ".i0")) return false;
            break;
        case BuffOpKind::None:
        case BuffOpKind::HpLock:
        case BuffOpKind::Shield:
        case BuffOpKind::Taunt:
        case BuffOpKind::Kids:
        case BuffOpKind::Dot:
        case BuffOpKind::Extend:
        case BuffOpKind::Ability:
        case BuffOpKind::SpawnEffect:
        case BuffOpKind::EnterCrazy:
        case BuffOpKind::Interrupt:
        case BuffOpKind::SetCost:
        case BuffOpKind::Sound:
        case BuffOpKind::ExitSelf:
        case BuffOpKind::Choice:
        case BuffOpKind::SummonLink:
        case BuffOpKind::OnSummonDeath: break;
        }
    }
    return true;
}

// 触发点的空洞不属于合法事件。
bool trigger(TriggerPoint value, const char* table, int32_t id, const std::string& path)
{
    return domain(value, {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,50,51,60,61,62,63,64,65}, table, id, path);
}

// 仅在操作实际读取子项路由时检查目标域，不把缺失外键升级为加载错误。
bool childRoutes(const ConfigArchive& archive, const std::vector<BuffOp>& ops, int32_t id, const char* path)
{
    for (size_t i = 0; i < ops.size(); ++i)
    {
        const auto& op = ops[i];
        if (op.effect != OpEffect::Active) continue;
        if (op.kind != BuffOpKind::Kids && op.kind != BuffOpKind::Watch && op.kind != BuffOpKind::StateTimer &&
            !(op.kind == BuffOpKind::Apply && (op.to == ApplyTo::None || op.to == ApplyTo::ByChildTarget)) &&
            !(op.kind == BuffOpKind::Remove && op.to == ApplyTo::ByChildTarget)) continue;
        for (size_t j = 0; j < op.ids.size(); ++j)
        {
            const auto child = std::find_if(archive.battle_buff.begin(), archive.battle_buff.end(),
                [&](const BuffDef& buff) { return buff.id == op.ids[j]; });
            if (child != archive.battle_buff.end() &&
                !range(child->admission.target, 1, 9, "battle_buff", id,
                       std::string(path) + "[" + std::to_string(i) + "].ids[" + std::to_string(j) + "].admission.target"))
                return false;
        }
    }
    return true;
}
}  // namespace

bool validateConfigSemantics(const ConfigArchive& archive)
{
    // 加载时直接发布归档，树键必须严格递增才能按 id 二分查找。
    int32_t previousTreeId = 0;
    for (const auto& tree : archive.battle_ai_tree)
    {
        std::string error;
        if (!battle::validateAiTree(tree, error))
        {
            MG_LOG_E("Config semantic error: table=battle_ai_tree row={} {}", tree.id, error);
            return false;
        }
        if (tree.id <= previousTreeId)
        {
            MG_LOG_E("Config semantic error: table=battle_ai_tree row={} ids must be strictly increasing", tree.id);
            return false;
        }
        previousTreeId = tree.id;
    }
    for (const auto& row : archive.battle_ai)
    {
        const auto& trees = archive.battle_ai_tree;
        const auto it = std::lower_bound(trees.begin(), trees.end(), row.treeId,
            [](const battle::AiTreeDef& tree, int32_t id) { return tree.id < id; });
        if (!requireValue(row.treeId > 0 && it != trees.end() && it->id == row.treeId,
                          "battle_ai", row.id, "treeId", row.treeId)) return false;
    }
    for (const auto& row : archive.battle_clip) if (!clip(row, "battle_clip")) return false;
    for (const auto& row : archive.battle_effect_clip) if (!clip(row, "battle_effect_clip")) return false;
    for (const auto& row : archive.battle_effect)
        if (!range(row.hitTarget, -1, 2, "battle_effect", row.id, "hitTarget")) return false;
    for (const auto& row : archive.res_spine)
        if (!requireValue(row.scale > Fixed{}, "res_spine", row.id, "scale.raw", row.scale.raw)) return false;
    for (const auto& row : archive.battle_buff)
    {
        constexpr const char* table = "battle_buff";
        if (!range(row.status, 0, 2, table, row.id, "status") ||
            !range(row.hitProtectRole, 0, 6, table, row.id, "hitProtectRole") ||
            !requireValue(row.watch.size() <= 32, table, row.id, "watch.size", row.watch.size()) ||
            !trigger(row.activation.beginOn, table, row.id, "activation.beginOn") ||
            !trigger(row.activation.endOn, table, row.id, "activation.endOn") ||
            !predicates(row.activation.conditions, table, row.id, "activation.conditions")) return false;
#define MG_CHECK_OPS(name) if (!operations(row.name, table, row.id, #name) || !childRoutes(archive, row.name, row.id, #name)) return false
        MG_CHECK_OPS(persistent);
        MG_CHECK_OPS(onEnter);
        MG_CHECK_OPS(onTick);
        MG_CHECK_OPS(onBegin);
        MG_CHECK_OPS(onEnd);
        MG_CHECK_OPS(onExit);
        MG_CHECK_OPS(watch);
        MG_CHECK_OPS(choicePool);
#undef MG_CHECK_OPS
    }
    for (const auto& row : archive.battle_ability)
    {
        constexpr const char* table = "battle_ability";
        if (!range(row.status, 0, 2, table, row.id, "status") ||
            !predicates(row.conditions, table, row.id, "conditions") ||
            !operations(row.ops, table, row.id, "ops")) return false;
        for (size_t i = 0; i < row.events.size(); ++i)
            if (!trigger(row.events[i], table, row.id, "events[" + std::to_string(i) + "]")) return false;
        for (size_t i = 0; i < row.ops.size(); ++i)
        {
            const auto& op = row.ops[i];
            if (op.kind != BuffOpKind::Apply || op.effect != OpEffect::Active) continue;
            const auto path = "ops[" + std::to_string(i) + "]";
            if (!domain(op.to, {1,3}, table, row.id, path + ".to") ||
                !domain(op.pick, {0}, table, row.id, path + ".pick")) return false;
            for (size_t j = 0; j < op.ids.size(); ++j)
            {
                const auto child = std::find_if(archive.battle_buff.begin(), archive.battle_buff.end(),
                    [&](const BuffDef& buff) { return buff.id == op.ids[j]; });
                // 缺失引用仍由原有转换报告处理；存在时校验实际会被读取的路由。
                if (child != archive.battle_buff.end() &&
                    !domain(child->admission.target, {1,4,5,6,7,9}, table, row.id,
                            path + ".ids[" + std::to_string(j) + "].admission.target")) return false;
            }
        }
    }
    return true;
}
}  // namespace mugen::conf
