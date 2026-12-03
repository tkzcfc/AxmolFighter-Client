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
    int32_t level   = 1;
    bool equippable = false;
};

// 免费升级的显示事实；等级和上限保留配置/服务器原值。
struct SkillUpgradeState
{
    int32_t level             = 1;
    int32_t maxLevel          = 1;
    int32_t requiredRoleLevel = 0;
    bool canUpgrade          = false;
    bool pending             = false;
    std::string reason;
};

// 装配保存结果可被界面轮询；revision 在当前角色/职业上下文内状态变化时递增。
struct SkillSlotSaveState
{
    bool pending = false;
    bool saved   = true;
    uint64_t revision = 0;
    std::string reason;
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
