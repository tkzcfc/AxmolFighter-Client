#pragma once
#include "mugen/core/math/Fixed.h"
#include <cstdint>
#include <map>

namespace mugen::sim
{
class World;
}

namespace mugen::sim::room
{
// 玩家英雄的阵营生命汇总，不保存生存人数或胜负策略。
struct CampHealthSummary
{
    // 按实体创建顺序累加的当前生命，包含死亡英雄。
    std::map<int32_t, Fixed> hpSum;
    // 按同一顺序累加的生命上限。
    std::map<int32_t, Fixed> maxHpSum;
    // 按阵营排序的总生命比例；总上限非正时为零。
    std::map<int32_t, Fixed> ratios;
};

// 只读汇总有玩家槽位且未休眠、未退场的英雄。
CampHealthSummary queryCampHealthSummary(const World& world);
}  // namespace mugen::sim::room
