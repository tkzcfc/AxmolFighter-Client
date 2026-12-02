#pragma once

#include "mugen/core/reflect/Reflect.h"
#include "mugen/conf/SkillLeafId.h"
#include "mugen/conf/tables/ProfessionTables.h"

#include <cstdint>
#include <vector>

namespace mugen::conf
{
// 装配栏位 id（hotbar_slot 表 id）。栏位数量即该表行数。
enum class HotbarSlotId : int32_t
{
    None = 0,  // 无栏位。
};

// hotbar_slot 表映射的装配栏位配置；表内顺序即栏位顺序。
struct HotbarSlotConfig
{
    // 栏位 id。
    HotbarSlotId id = HotbarSlotId::None;
    // 栏位所在的界面页，从 1 开始。
    int32_t page = 0;

    MG_REFLECT(HotbarSlotConfig, id, page)
};

// default_loadout 表映射的职业默认装配。
struct DefaultLoadoutConfig
{
    // 按 hotbar_slot 表顺序排列的条目 id（skill_leaf id），长度等于栏位数，0 表示空栏位。
    std::vector<SkillLeafId> hotbarLeafIds;
    // 职业 id。
    ProfessionId id = ProfessionId::None;

    MG_REFLECT(DefaultLoadoutConfig, hotbarLeafIds, id)
};
}  // namespace mugen::conf
