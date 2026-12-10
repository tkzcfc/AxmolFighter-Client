#pragma once

#include "mugen/core/math/Fixed.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace gameui
{
// 一扇传送门触发的静态数据；radius 按配置原值使用，不做任何数值假设（真实门半径 10 到 10000）。
struct TownPortalGate
{
    // 门的配置 id，仅供调用方回查，不参与判定。
    int32_t portalId = 0;
    // 触发圆心 X。
    mugen::Fixed x;
    // 触发圆心 Z。
    mugen::Fixed z;
    // 触发半径。
    mugen::Fixed radius;
};

// 纯规则类：城镇传送门逐门边沿触发。只依赖定点数与基础类型，不触碰 Screen 或渲染。
// 触发语义：仅在外→内边沿触发；触发过的门保持锁存，直到角色离开其圆圈；
// 门禁（遮罩/过渡）期间只跟踪圈内状态、绝不触发；解除门禁时仍在圈内的门必须先离开再进入才会再触发。
class TownPortalTrigger
{
public:
    // 整体重置：替换门列表并清空全部锁存与门禁位。
    void resetGates(std::vector<TownPortalGate> gates);
    // 只读门列表，下标即 update 返回的触发门下标。
    const std::vector<TownPortalGate>& gates() const noexcept;

    // 进场初始化：按当前位置同步逐门圈内状态；出生即在门内的门不产生触发。
    void initializeAt(mugen::Fixed x, mugen::Fixed z);
    // 服务端位置校正后重置锁存：校正本身不制造触发边沿，语义与进场初始化一致。
    void reinitializeAfterCorrection(mugen::Fixed x, mugen::Fixed z);

    // 门禁位：为真期间 update 只跟踪圈内状态，绝不触发。
    void setGated(bool gated);

    // 每帧推进：至多触发一扇门，返回其下标；未触发返回空。
    // 与既有行为一致，触发第一扇后立即返回，本帧未判定的门保留旧状态，其边沿顺延到下一帧。
    std::optional<size_t> update(mugen::Fixed x, mugen::Fixed z);

private:
    // X/Z 平面圆判定，半径按配置原值；边界（恰好落在半径上）视为在圈内。
    bool contains(const TownPortalGate& gate, mugen::Fixed x, mugen::Fixed z) const;
    // 按当前位置重置逐门锁存；当前位置本身不构成边沿。
    void syncLatches(mugen::Fixed x, mugen::Fixed z);

    // 按调用方给定的顺序排列的门。
    std::vector<TownPortalGate> m_gates;
    // 逐门当前是否在圈内，即边沿锁存；触发后保持为真直到角色离开圆圈。
    std::vector<bool> m_inside;
    // 门禁位（遮罩/过渡进行中）。
    bool m_gated = false;
};
}  // namespace gameui
