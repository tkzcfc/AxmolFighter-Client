#pragma once

#include "mugen/conf/GameDef.h"
#include "mugen/conf/tables/ProfessionTables.h"
#include "mugen/conf/tables/SkillTables.h"
#include "mugen/core/MacroDefinition.h"
#include "mugen/core/StdC.h"

#include <cstdint>
#include <vector>

namespace mugen::conf
{
struct ConfigArchive;
}  // namespace mugen::conf

NS_MG_BEGIN

// 职业链与技能树归属规则。默认版本读取已加载的 Config；带 ConfigArchive 的版本供转换器在打包时复用同一规则。
// 调用前职业表必须已通过转换器校验（父职业存在、无环）。
namespace profession
{
// 返回该创角职业的唯一基础职业；转换器保证每个职业恰有一个。
const conf::ProfessionConfig& baseProfession(CharacterClass characterClass);
// child 等于 ancestor，或沿父职业链能到达 ancestor。
bool isSameOrDescendant(conf::ProfessionId child, conf::ProfessionId ancestor);
// 职业在职业链中的层级对应的技能树类别：基础职业为 BaseProfession，一次转职为 FirstProfession，更深层级为 None。
conf::EnumTreeCategory treeCategory(conf::ProfessionId professionId);
// 按 (professionId, category) 精确查找技能树，没有则返回空。
const conf::SkillTreeConfig* findSkillTree(conf::ProfessionId professionId, conf::EnumTreeCategory category);
// 从基础职业到当前职业，依次收集各级职业对应类别技能树的全部非 0 条目，顺序即学习顺序。
std::vector<int32_t> learnedLeafIds(conf::ProfessionId professionId);

conf::EnumTreeCategory treeCategory(const conf::ConfigArchive& archive, conf::ProfessionId professionId);
const conf::SkillTreeConfig* findSkillTree(const conf::ConfigArchive& archive,
                                           conf::ProfessionId professionId,
                                           conf::EnumTreeCategory category);
std::vector<int32_t> learnedLeafIds(const conf::ConfigArchive& archive, conf::ProfessionId professionId);

// 技能树 leafIds 中的全部非 0 条目，保持配置顺序。
std::vector<int32_t> treeLeafIds(const conf::SkillTreeConfig& tree);
}  // namespace profession

NS_MG_END
