#include "HitFlashEnvelope.h"

namespace mugen
{

void HitFlashEnvelope::trigger(bool critical)
{
    if (m_recoveryRemaining > 0.0f)
        return;
    if (m_continuousRemaining <= 0.0f)
        m_continuousRemaining = kMaxContinuousSeconds;
    if (critical)
        m_criticalRemaining = kCriticalSeconds;
    else
        m_normalRemaining = kNormalSeconds;
}

void HitFlashEnvelope::advance(float renderDelta)
{
    const float delta = std::max(0.0f, renderDelta);
    if (m_recoveryRemaining > 0.0f)
    {
        m_recoveryRemaining = std::max(0.0f, m_recoveryRemaining - delta);
        return;
    }
    if (m_continuousRemaining <= 0.0f)
        return;

    // 只有早于连续预算结束才免除恢复期；恰好同时结束仍须给密集命中留出恢复间隔。
    const float activeRemaining = std::max(m_normalRemaining, m_criticalRemaining);
    if (delta >= activeRemaining && activeRemaining < m_continuousRemaining)
    {
        m_normalRemaining = m_criticalRemaining = m_continuousRemaining = 0.0f;
        return;
    }

    const float step = std::min(delta, m_continuousRemaining);
    m_normalRemaining = std::max(0.0f, m_normalRemaining - step);
    m_criticalRemaining = std::max(0.0f, m_criticalRemaining - step);
    m_continuousRemaining = std::max(0.0f, m_continuousRemaining - step);
    if (m_continuousRemaining <= 0.0f)
    {
        m_normalRemaining = m_criticalRemaining = 0.0f;
        m_recoveryRemaining = std::max(0.0f, kRecoverySeconds - (delta - step));
    }
    else if (m_normalRemaining <= 0.0f && m_criticalRemaining <= 0.0f)
        m_continuousRemaining = 0.0f;
}

void HitFlashEnvelope::reset()
{
    m_normalRemaining = m_criticalRemaining = 0.0f;
    m_continuousRemaining = m_recoveryRemaining = 0.0f;
}

float HitFlashEnvelope::boost() const
{
    return std::max(kNormalBoost * (m_normalRemaining / kNormalSeconds),
                    kCriticalBoost * (m_criticalRemaining / kCriticalSeconds));
}

float HitFlashEnvelope::intensity(float stateIntensity) const
{
    const float extra = boost();
    return extra > 0.0f ? std::max(stateIntensity, 1.0f + extra) : stateIntensity;
}

}  // namespace mugen
