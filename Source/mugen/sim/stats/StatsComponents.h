#pragma once
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/math/Fixed.h"
#include "mugen/conf/battle/BuffDef.h"
#include <array>
#include <cstdint>
#include <vector>

namespace mugen::sim
{
// 基础属性编号同时用作 base、overlay 的数组下标和属性修正的匹配键。
enum class StatId : int32_t
{
    SourceForce = 0,   // 力量
    Agility,           // 敏捷
    Habitus,           // 体质
    Spirit,            // 精神
    Hp,                // 生命
    Atk,               // 攻击
    Def,               // 防御
    Matk,              // 魔法攻击
    Mdef,              // 魔法防御
    Crit,              // 暴击
    CritResist,        // 抗暴击
    CritDamage,        // 暴击伤害
    CritDamageResist,  // 抗暴击伤害
    Dodge,             // 闪避
    Hit,               // 命中
    BaseDamage         // 基础伤害
};
// 基础属性数量。
inline constexpr int32_t kBaseStatCount = 16;
// 扩展属性在存储数组中的零基下标。
constexpr size_t extendedStatIndex(conf::battle::BuffStat stat)
{
    return static_cast<size_t>(static_cast<int32_t>(stat) - static_cast<int32_t>(conf::battle::BuffStat::AddHurt));
}
// 一条属性修正，按来源实例撤销。
struct StatMod
{
    // 属性号。基础 0–15，扩展 100 起，倍率 200 起，锁血 300。
    int32_t stat = 0;
    // 已求值的增量。
    Fixed value;
    // 来源实例序号。
    uint32_t source = 0;
    // 周期重算。
    bool live = false;
    MG_REFLECT(StatMod, stat, value, source, live)
};
// 角色属性按基础槽和扩展槽存储，查询时叠加各来源仍生效的修正。
struct StatsComponent
{
    // 基础属性。
    std::array<Fixed, kBaseStatCount> base{};
    // 临时叠加值。
    std::array<Fixed, kBaseStatCount> overlay{};
    // 扩展属性（下标 = 扩展属性 id - 100）。
    std::array<Fixed, kBaseStatCount> extend{};
    // 基础属性、叠加值与修正之和。
    Fixed value(StatId stat) const
    {
        const int32_t index = static_cast<int32_t>(stat);
        return base[static_cast<size_t>(index)] + overlay[static_cast<size_t>(index)] + sumMods(index);
    }
    // 扩展属性与叠加修正之和。
    Fixed extended(conf::battle::BuffStat stat) const
    {
        const int32_t id = static_cast<int32_t>(stat);
        return extend[extendedStatIndex(stat)] + sumMods(id);
    }
    // 生命上限由基础生命和扩展生命组成。
    Fixed maxHp() const { return value(StatId::Hp) + extended(conf::battle::BuffStat::AddMaxHp); }
    // 基础和扩展属性读取对应槽。倍率通常从 1 起算，治疗效率和锁血只取修正之和。
    Fixed finalStat(conf::battle::BuffStat stat) const
    {
        const int32_t id = static_cast<int32_t>(stat);
        if (id >= static_cast<int32_t>(StatId::SourceForce) && id <= static_cast<int32_t>(StatId::BaseDamage))
            return value(static_cast<StatId>(id));
        if (id >= static_cast<int32_t>(conf::battle::BuffStat::AddHurt) &&
            id <= static_cast<int32_t>(conf::battle::BuffStat::AddFloorTime))
            return extended(stat);
        if (stat == conf::battle::BuffStat::HealingScale || stat == conf::battle::BuffStat::HpLock)
            return sumMods(id);
        if (id >= static_cast<int32_t>(conf::battle::BuffStat::MoveScaleX) &&
            id <= static_cast<int32_t>(conf::battle::BuffStat::ArtifactCdRate))
            return Fixed::fromInt(1) + sumMods(id);
        return sumMods(id);
    }
    // 同一属性号的修正之和。
    Fixed sumMods(int32_t stat) const
    {
        Fixed total;
        for (const auto& mod : mods)
            if (mod.stat == stat)
                total += mod.value;
        return total;
    }
    // 按来源登记的修正。
    std::vector<StatMod> mods;
    MG_REFLECT(StatsComponent, base, overlay, extend, mods)
};
}  // namespace mugen::sim
