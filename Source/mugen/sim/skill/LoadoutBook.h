#pragma once
#include "mugen/sim/World.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/tables/SkillTables.h"
#include <vector>

namespace mugen::sim
{
namespace skill::rules
{
// 装配换算出的一个技能簿槽位来源。
struct LoadoutSlotEntry
{
    // 装配来源对应的技能簿条目键。
    SkillEntryKey key;
    // 来源条目（skill_leaf id）。
    conf::SkillLeafId leafId = conf::SkillLeafId::None;
    // 链首技能 id。
    int32_t skillId = 0;
    // 来源条目占用的固定按键动作；装配栏与搓招来源为 None。
    conf::EnumBasicAction basicAction = conf::EnumBasicAction::None;
    // 来源装配栏位在 hotbar_slot 表中的下标；非装配栏来源为 −1。
    int32_t hotbarIndex = -1;
};
// 装配 → 技能簿槽位来源，顺序即技能簿插入顺序：职业链已学会的固定动作条目（学习顺序）、装配栏条目（栏位顺序）、
// 已学会但不在装配栏上的指令条目（学习顺序）。技能簿构建与资源预热共用这一入口。setup 必须已通过 loadout::validate。
std::vector<LoadoutSlotEntry> loadoutEntries(const PlayerSetup& setup);
// 按玩家装配构建技能簿（展开 next 链），并挂载 SkillBookComponent / SkillCastComponent / ActionTimelineComponent。
// 来源依次为：职业链已学会的固定动作条目、装配栏条目、不在装配栏上的已学指令条目；同时排好指令候选顺序。setup 必须已通过 loadout::validate。
void buildSkillBook(World& world, Entity entity, const PlayerSetup& setup);
}  // namespace skill::rules
}  // namespace mugen::sim
