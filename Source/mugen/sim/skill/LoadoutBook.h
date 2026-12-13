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
// 技能簿和资源预热按同一顺序读取已校验的装配。固定动作和未装配指令按学习顺序，装配栏按栏位顺序。
std::vector<LoadoutSlotEntry> loadoutEntries(const PlayerSetup& setup);
// 展开已校验装配的连段，排好指令候选并为角色挂载技能簿、施法和时间轴组件。
void buildSkillBook(World& world, Entity entity, const PlayerSetup& setup);
}  // namespace skill::rules
}  // namespace mugen::sim
