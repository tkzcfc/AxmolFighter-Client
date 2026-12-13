#pragma once
#include "mugen/conf/battle/BuffDef.h"
#include "mugen/conf/GameDef.h"
#include "mugen/core/math/Fixed.h"
#include "mugen/core/reflect/Reflect.h"
#include <algorithm>
#include <array>
#include <optional>

namespace mugen::sim
{
// 将可映射的 Buff 标记转换为额外状态；资源状态和逻辑条件不映射。
constexpr std::optional<mugen::ExtraState> extraStateForBuffFlag(mugen::conf::battle::BuffFlag flag)
{
    using mugen::conf::battle::BuffFlag;
    switch (flag)
    {
    case BuffFlag::Durance:
        return mugen::ExtraState::Durance;
    case BuffFlag::Palsy:
        return mugen::ExtraState::Palsy;
    case BuffFlag::Stun:
        return mugen::ExtraState::Stun;
    case BuffFlag::Silence:
        return mugen::ExtraState::Silence;
    case BuffFlag::SuperArmor:
        return mugen::ExtraState::SuperArmor;
    case BuffFlag::Invincible:
        return mugen::ExtraState::Invincible;
    case BuffFlag::Stealth:
        return mugen::ExtraState::Stealth;
    case BuffFlag::Frozen:
        return mugen::ExtraState::Frozen;
    case BuffFlag::None:
    case BuffFlag::NoHeal:
    case BuffFlag::NoCrystalCost:
    case BuffFlag::Crazy:
    case BuffFlag::NotCrazy:
    case BuffFlag::NotSuperArmor:
        return std::nullopt;
    }
    return std::nullopt;
}

// 同一状态可由多个来源同时施加，最后一个来源解除后才失效。
struct StatusFlagsComponent
{
    // 各限制状态的引用计数，下标由 extraStateIndex 生成。
    std::array<int32_t, mugen::kExtraStateCount> refs{};
    // 判断限制状态是否生效。
    bool active(mugen::ExtraState state) const
    {
        const auto index = mugen::extraStateIndex(state);
        return index >= 0 && index < static_cast<int32_t>(refs.size()) && refs[static_cast<size_t>(index)] > 0;
    }
    // 为有效的额外状态登记一个来源。
    void add(mugen::ExtraState state)
    {
        const auto index = mugen::extraStateIndex(state);
        if (index >= 0 && index < static_cast<int32_t>(refs.size()))
            ++refs[static_cast<size_t>(index)];
    }
    // 解除一个来源，重复解除不会把计数减成负数。
    void remove(mugen::ExtraState state)
    {
        const auto index = mugen::extraStateIndex(state);
        if (index >= 0 && index < static_cast<int32_t>(refs.size()) && refs[static_cast<size_t>(index)] > 0)
            --refs[static_cast<size_t>(index)];
    }
    // 登记 Buff 标记，禁疗和免晶体消耗单独计数。
    void addFlag(mugen::conf::battle::BuffFlag flag)
    {
        if (flag == mugen::conf::battle::BuffFlag::NoHeal)
            ++noHeal;
        else if (flag == mugen::conf::battle::BuffFlag::NoCrystalCost)
            ++noCrystal;
        else if (const auto state = extraStateForBuffFlag(flag))
            add(*state);
    }
    // 撤销 Buff 标记时沿用施加时的计数归属。
    void removeFlag(mugen::conf::battle::BuffFlag flag)
    {
        if (flag == mugen::conf::battle::BuffFlag::NoHeal)
            noHeal = std::max(0, noHeal - 1);
        else if (flag == mugen::conf::battle::BuffFlag::NoCrystalCost)
            noCrystal = std::max(0, noCrystal - 1);
        else if (const auto state = extraStateForBuffFlag(flag))
            remove(*state);
    }
    // 是否可接收控制。
    bool canControl() const { return !active(mugen::ExtraState::Stun) && !active(mugen::ExtraState::Frozen); }
    // 是否可移动。
    bool canMove() const
    {
        return canControl() && !active(mugen::ExtraState::Durance) && !active(mugen::ExtraState::Palsy);
    }
    // 禁疗引用计数。
    int32_t noHeal = 0;
    // 免晶体消耗引用计数。
    int32_t noCrystal = 0;
    MG_REFLECT(StatusFlagsComponent, refs, noHeal, noCrystal)
};
}  // namespace mugen::sim
