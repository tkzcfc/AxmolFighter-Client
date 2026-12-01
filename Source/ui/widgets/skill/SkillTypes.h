#pragma once

#include "mugen/conf/GameDef.h"
#include "mugen/conf/tables/LoadoutTables.h"

#include <cstdint>
#include <string>
#include <vector>

namespace gameui
{

// One unlocked skill-tree leaf (dev/cheat: all profession leaves unlocked).
struct SkillLeafState
{
    int32_t leafId  = 0;
    int32_t skillId = 0;
    bool unlocked   = true;
};

// 一个可编辑的装配栏位绑定；可编辑栏位即 hotbar_slot 表的全部栏位，顺序为表内顺序。
struct SkillSlotBinding
{
    // 装配栏位 id（hotbar_slot 表）。
    mugen::conf::HotbarSlotId slot = mugen::conf::HotbarSlotId::None;
    // 栏位所在的界面页。
    int32_t page = 0;
    // 栏位显示标签（页-页内序号）。
    std::string label;
    // 装配的条目（skill_leaf id），0 表示空栏位。
    int32_t leafId = 0;
    // 条目对应的技能 id；空栏位为 0。
    int32_t skillId = 0;
};

}  // namespace gameui
