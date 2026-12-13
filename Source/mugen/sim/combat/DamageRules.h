#pragma once
#include "mugen/core/ecs/Entity.h"
#include "mugen/sim/stats/StatsComponents.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/core/math/Fixed.h"
#include <algorithm>

namespace mugen::sim
{
class World;
namespace combat::rules
{
// 解析标准伤害；召唤物递归使用最终主人。
Fixed standardHurt(const World& world, Entity attacker);
// 伤害公式输入。
struct DamageInput
{
    // 攻击方属性。
    const StatsComponent* attacker;
    // 受击方属性。
    const StatsComponent* target;
    // 命中配置。
    const conf::battle::HitDef* hit;
    // 已解析的标准伤害。
    Fixed standardHurt;
    // 技能等级加成，命中结算时默认为零。
    Fixed addition;
    // 是否 PVP。
    bool pvp = false;
};
// 属性闪避率最高为一半，百分比恰好等于抽样值时也算闪避。
inline bool attributeDodge(const DamageInput& input, Fixed draw)
{
    if (input.hit->hitMust != 0)
        return false;
    const Fixed dodge = input.target->value(StatId::Dodge) + input.target->extended(conf::battle::BuffStat::AddDodge);
    const Fixed accuracy =
        input.attacker->value(StatId::Hit) + input.attacker->extended(conf::battle::BuffStat::AddHit);
    const Fixed rate     = std::clamp((dodge - accuracy) / "100"_fx, "0"_fx, "0.5"_fx);
    return rate * "100"_fx >= draw;
}
// 按攻防、技能倍率、暴击、增减伤、浮动的顺序计算。定点乘除会截断，最终伤害向下取整。
inline Fixed calculateDamage(const DamageInput& input, Fixed critDraw, Fixed floatDraw, bool& critical)
{
    const StatsComponent& attack = *input.attacker;
    const StatsComponent& target = *input.target;
    const auto& hit     = *input.hit;
    const bool physical =
        hit.hurtType == 0 || (hit.hurtType == 2 && attack.value(StatId::Atk) >= attack.value(StatId::Matk));
    Fixed atk = attack.value(physical ? StatId::Atk : StatId::Matk);
    Fixed def = target.value(physical ? StatId::Def : StatId::Mdef);
    // 对战中参与攻防比的属性先向下取整。类型 3 跳过攻防比。
    if (input.pvp && hit.hurtType != 3)
    {
        atk = atk.floor();
        def = def.floor();
    }
    const Fixed rate    = hit.hurtType == 3 ? "1"_fx : (atk + def == "0"_fx ? "0"_fx : atk / (atk + def));
    Fixed hurt          = input.standardHurt * rate;
    hurt *= (input.pvp ? hit.pvpHurtRate : hit.hurtRate) * ("1"_fx + input.addition);
    const Fixed critRate =
        std::clamp((attack.value(StatId::Crit) + attack.extended(conf::battle::BuffStat::AddCrit) -
                    target.value(StatId::CritResist) - target.extended(conf::battle::BuffStat::AvoidCrit)) /
                       "100"_fx,
                   "0.01"_fx, "1"_fx) *
        "100"_fx;
    const Fixed critMultiplier = std::clamp(
        "1.5"_fx + (attack.value(StatId::CritDamage) + attack.extended(conf::battle::BuffStat::AddCritHurt) -
                    target.value(StatId::CritDamageResist) - target.extended(conf::battle::BuffStat::AddCritHurtDef)) /
                       "100"_fx,
        "1.5"_fx, "2.5"_fx);
    critical = critRate >= critDraw;
    if (critical)
        hurt = critMultiplier * hurt;
    hurt *= "1"_fx + attack.extended(conf::battle::BuffStat::AddHurt);
    hurt *= "1"_fx - target.extended(conf::battle::BuffStat::AvoidHurt);
    hurt = hurt * ("0.02"_fx * floatDraw + "99"_fx) / "100"_fx;
    return std::max(hurt, "0"_fx).floor();
}
}  // namespace combat::rules
}  // namespace mugen::sim
