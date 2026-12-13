#pragma once
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/battle/SkillDef.h"

namespace mugen::sim::skill::rules::detail
{
// 预检与扣费共享的实际资源消耗。
struct SkillCost
{
    Fixed mp; // 魔力消耗。
    Fixed ep; // 能量消耗。
};
// 准备事件之前的条目检查，与可施放查询共用。
CastAvailability queryCastEntry(const World& world, Entity entity, int32_t index);
// 技能修正来源绑定的技能身份。
int32_t boundSkillForMod(const World& world, Entity entity, const SkillMod& mod);
// 预检与扣费必须使用同一消耗计算。
SkillCost skillCost(const World& world, Entity entity, const SkillBookComponent& book, const SkillRuntime& skill,
                    const conf::battle::SkillDef& def);
// 技能所属条目键。
SkillEntryKey slotOf(const SkillBookComponent& book, const SkillRuntime& skill);
// 配置中的取消控制权限。
bool hasSorderControl(const conf::battle::SkillDef* def, int32_t value);
} // namespace mugen::sim::skill::rules::detail
