#include "TownPortalTrigger.h"

#include <utility>

namespace gameui
{
void TownPortalTrigger::resetGates(std::vector<TownPortalGate> gates)
{
    m_gates  = std::move(gates);
    m_inside.assign(m_gates.size(), false);
    m_gated  = false;
}

const std::vector<TownPortalGate>& TownPortalTrigger::gates() const noexcept
{
    return m_gates;
}

bool TownPortalTrigger::contains(const TownPortalGate& gate, mugen::Fixed x, mugen::Fixed z) const
{
    const auto dx = x - gate.x;
    const auto dz = z - gate.z;
    return dx * dx + dz * dz <= gate.radius * gate.radius;
}

void TownPortalTrigger::syncLatches(mugen::Fixed x, mugen::Fixed z)
{
    m_inside.assign(m_gates.size(), false);
    for (size_t index = 0; index < m_gates.size(); ++index)
        m_inside[index] = contains(m_gates[index], x, z);
}

void TownPortalTrigger::initializeAt(mugen::Fixed x, mugen::Fixed z)
{
    syncLatches(x, z);
}

void TownPortalTrigger::reinitializeAfterCorrection(mugen::Fixed x, mugen::Fixed z)
{
    // 校正后的当前位置同样不构成边沿：必须先离开再进入才会触发。
    syncLatches(x, z);
}

void TownPortalTrigger::setGated(bool gated)
{
    m_gated = gated;
}

std::optional<size_t> TownPortalTrigger::update(mugen::Fixed x, mugen::Fixed z)
{
    for (size_t index = 0; index < m_gates.size(); ++index)
    {
        const bool inside = contains(m_gates[index], x, z);
        if (m_gated)
        {
            // 门禁期间只跟踪，绝不触发；因此解除门禁时仍在圈内的门没有待触发边沿。
            m_inside[index] = inside;
            continue;
        }
        if (inside && !m_inside[index])
        {
            // 外→内边沿触发；立即返回，本帧未判定的门保留旧状态，边沿顺延到下一帧。
            m_inside[index] = true;
            return index;
        }
        m_inside[index] = inside;
    }
    return std::nullopt;
}
}  // namespace gameui
