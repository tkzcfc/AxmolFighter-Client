#pragma once

#include <algorithm>

namespace mugen
{

// 命中提亮只使用渲染时间；两个档位独立衰减，连续命中不能无限维持高亮。
class HitFlashEnvelope
{
public:
    // 全局视觉初值，仍需实机验收：普通命中的亮度增量及衰减秒数。
    static constexpr float kNormalBoost = 0.4f;
    static constexpr float kNormalSeconds = 0.08f;
    // 暴击更亮、稍长，不改变任何模拟顿帧或动作时间。
    static constexpr float kCriticalBoost = 0.7f;
    static constexpr float kCriticalSeconds = 0.12f;
    // 密集命中最多连续提亮这些秒数，随后强制留出恢复原色的间隔。
    static constexpr float kMaxContinuousSeconds = 0.24f;
    static constexpr float kRecoverySeconds = 0.06f;

    // 消费命中时立即起亮；同批同档请求只刷新到相同上限，不累加时长或强度。
    void trigger(bool critical);
    // 每个渲染帧调用一次，与模拟帧是否推进无关。
    void advance(float renderDelta);
    // 清除当前提亮及密集命中预算，不向新实体或新地图传递瞬态。
    void reset();
    // 当前的额外亮度；查询不改变衰减或重触发预算。
    float boost() const;
    // 保留更强的状态亮度，命中结束后自然回到最新 RoleIntensity。
    float intensity(float stateIntensity) const;

private:
    // 两档剩余渲染秒数；普通请求不重置暴击的寿命。
    float m_normalRemaining = 0.0f;
    float m_criticalRemaining = 0.0f;
    // 一段连续提亮剩余的总预算，重触发不能延长这个期限。
    float m_continuousRemaining = 0.0f;
    // 强制恢复期间暂时合并新请求，防止密集击打变成常亮。
    float m_recoveryRemaining = 0.0f;
};

}  // namespace mugen
