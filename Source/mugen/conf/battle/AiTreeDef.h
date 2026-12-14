#pragma once

#include "mugen/core/reflect/Reflect.h"
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mugen::conf::battle
{
// 动作序号同时用于上次动作判断和战斗快照。
enum class AiAction : uint8_t
{
    Idle,            // 待机。
    CastWakeSkill,   // 进入警戒时尝试的技能。
    CastIdleSkill,   // 槽位待机技能。
    CastBestSkill,   // 按优先级选择普通技能。
    Chase,           // 追击到目标近侧。
    Patrol,          // 未警戒巡逻。
    Wander,          // 警戒范围内游走。
};

// LastActionIs 的可选名称，按 AiAction 序号排列。
inline constexpr std::array<std::string_view, 7> kAiActionNames = {
    "Idle", "CastWakeSkill", "CastIdleSkill", "CastBestSkill", "Chase", "Patrol", "Wander"};

// 怪物行为树节点，组合节点按子列表顺序短路。
enum class AiNodeKind : uint8_t
{
    Selector,           // 任一成功。
    Sequence,           // 全部成功。
    Always,             // 恒真。
    Alerted,            // 已进入警戒。
    Provoked,           // 受击、持有仇恨或被嘲讽。
    HasTarget,          // 已锁定目标。
    TargetInSight,      // 目标在索敌范围内。
    TargetOutsideChase, // 目标在追击范围外。
    SkillReady,         // 施放间隔结束或可续招。
    LastActionIs,       // 上次动作匹配。
    HpBelowPercent,     // 生命百分比严格低于阈值。
    ChancePercent,      // 分支末尾的概率判断。
    EnterAlert,         // 在动作前进入警戒。
    Idle,               // 待机。
    CastWakeSkill,      // 尝试警戒技能。
    CastIdleSkill,      // 尝试待机技能。
    CastBestSkill,      // 选择普通技能。
    Chase,              // 追击。
    Patrol,             // 巡逻。
    Wander,             // 游走。
};

// value 字段的编辑与校验方式。
enum class AiNodeParameter : uint8_t
{
    Unused,  // 不使用，打包值为零。
    Action,  // AiAction 序号。
    Percent, // 闭区间 [0, 100]。
};

// 转换器和编辑器共用的节点字段约束。根节点另受分支槽数限制。
struct AiNodeDescriptor
{
    AiNodeKind kind;                                     // 打包类型。
    std::string_view name;                               // 源表名称。
    uint16_t minChildren = 0;                            // 最少子节点数。
    uint16_t maxChildren = 0;                            // 最多子节点数。
    bool allowNegate = false;                            // 条件叶可取反。
    AiNodeParameter parameter = AiNodeParameter::Unused; // value 的含义。
    bool allowCooldown = false;                          // 末尾动作可设置冷却。
};

inline constexpr uint16_t kMaxAiTreeNodes = 256; // 含根的节点上限。
inline constexpr uint16_t kMaxAiTreeDepth = 16;  // 根为第一层。
inline constexpr uint16_t kMaxAiBranches = 8;     // 对应大脑中的分支冷却槽。

// 按节点序号索引，叶节点没有子项。
inline constexpr std::array<AiNodeDescriptor, 20> kAiNodeDescriptors = {{
    {AiNodeKind::Selector, "Selector", 1, kMaxAiTreeNodes - 1},
    {AiNodeKind::Sequence, "Sequence", 1, kMaxAiTreeNodes - 1},
    {AiNodeKind::Always, "Always", 0, 0, true},
    {AiNodeKind::Alerted, "Alerted", 0, 0, true},
    {AiNodeKind::Provoked, "Provoked", 0, 0, true},
    {AiNodeKind::HasTarget, "HasTarget", 0, 0, true},
    {AiNodeKind::TargetInSight, "TargetInSight", 0, 0, true},
    {AiNodeKind::TargetOutsideChase, "TargetOutsideChase", 0, 0, true},
    {AiNodeKind::SkillReady, "SkillReady", 0, 0, true},
    {AiNodeKind::LastActionIs, "LastActionIs", 0, 0, true, AiNodeParameter::Action},
    {AiNodeKind::HpBelowPercent, "HpBelowPercent", 0, 0, true, AiNodeParameter::Percent},
    {AiNodeKind::ChancePercent, "ChancePercent", 0, 0, true, AiNodeParameter::Percent},
    {AiNodeKind::EnterAlert, "EnterAlert"},
    {AiNodeKind::Idle, "Idle", 0, 0, false, AiNodeParameter::Unused, true},
    {AiNodeKind::CastWakeSkill, "CastWakeSkill", 0, 0, false, AiNodeParameter::Unused, true},
    {AiNodeKind::CastIdleSkill, "CastIdleSkill", 0, 0, false, AiNodeParameter::Unused, true},
    {AiNodeKind::CastBestSkill, "CastBestSkill", 0, 0, false, AiNodeParameter::Unused, true},
    {AiNodeKind::Chase, "Chase", 0, 0, false, AiNodeParameter::Unused, true},
    {AiNodeKind::Patrol, "Patrol", 0, 0, false, AiNodeParameter::Unused, true},
    {AiNodeKind::Wander, "Wander", 0, 0, false, AiNodeParameter::Unused, true},
}};

// 稳定标识用于编辑和诊断，运行时按稠密下标访问。
struct AiNodeDef
{
    int32_t id = 0;                         // 树内唯一的正整数。
    AiNodeKind kind = AiNodeKind::Selector; // 节点类型。
    std::vector<uint16_t> children;         // 按执行顺序排列的 nodes 下标。
    bool negate = false;                    // 条件结果取反。
    int32_t value = 0;                      // 动作序号或百分比。
    int32_t cooldownMs = 0;                 // 尝试动作时写入的分支冷却。
    MG_REFLECT(AiNodeDef, id, kind, children, negate, value, cooldownMs);
};

// 多行怪物决策配置可以引用同一棵只读行为树。
struct AiTreeDef
{
    int32_t id = 0;               // 表内唯一的正整数。
    std::vector<AiNodeDef> nodes; // 首项为根。
    MG_REFLECT(AiTreeDef, id, nodes);
};

// 打包与加载共用的结构和行为约束，失败时返回首个诊断。
bool validateAiTree(const AiTreeDef& tree, std::string& error);
}  // namespace mugen::conf::battle
