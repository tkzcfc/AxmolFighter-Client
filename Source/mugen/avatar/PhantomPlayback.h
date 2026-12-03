#pragma once

#include "mugen/sim/view/WorldView.h"

#include <algorithm>
#include <cstdint>

namespace mugen
{

// 随身幻影当前需要播放的表现动画。
enum class PhantomFollowAnimation : uint8_t
{
    // 移动和其他动作期间隐藏。
    Hidden,
    // 待机时循环播放。
    Idle,
    // 从移动回到待机时先播放一次过渡。
    Fade,
};

// 仅用于渲染的活动切换和发射节拍，不修改模拟状态。
class PhantomPlayback
{
public:
    // 装备替换或卸下时丢弃所有活动历史和未满的间隔。
    void reset()
    {
        m_activity        = sim::VisualRoleActivity::Other;
        m_followAnimation = PhantomFollowAnimation::Hidden;
        m_elapsedMs       = 0.0;
    }

    // 返回本次是否生成一枚地面幻影；切入移动的那一帧只建立新的计时起点。
    bool advance(sim::VisualRoleActivity activity, double deltaMs, int32_t intervalMs, bool ready)
    {
        if (activity != m_activity)
        {
            switch (activity)
            {
            case sim::VisualRoleActivity::Idle:
                m_followAnimation = m_activity == sim::VisualRoleActivity::Moving
                                        ? PhantomFollowAnimation::Fade
                                        : PhantomFollowAnimation::Idle;
                break;
            case sim::VisualRoleActivity::Moving:
            case sim::VisualRoleActivity::Other:
                m_followAnimation = PhantomFollowAnimation::Hidden;
                break;
            }
            m_activity  = activity;
            m_elapsedMs = 0.0;
            return false;
        }
        if (!ready || activity != sim::VisualRoleActivity::Moving)
        {
            m_elapsedMs = 0.0;
            return false;
        }
        m_elapsedMs += std::max(0.0, deltaMs);
        if (m_elapsedMs < static_cast<double>(intervalMs))
            return false;
        // 长帧只发一枚，余量丢弃，不在后续帧补发。
        m_elapsedMs = 0.0;
        return true;
    }

    // 完成通知仅在仍处于过渡时有效，避免被打断的动画改变新活动。
    void completeFade()
    {
        if (m_followAnimation == PhantomFollowAnimation::Fade)
            m_followAnimation = PhantomFollowAnimation::Idle;
    }

    PhantomFollowAnimation followAnimation() const { return m_followAnimation; }

private:
    // 上一次渲染观察到的权威角色活动。
    sim::VisualRoleActivity m_activity = sim::VisualRoleActivity::Other;
    // 随身动画的期望状态，等待渲染节点执行。
    PhantomFollowAnimation m_followAnimation = PhantomFollowAnimation::Hidden;
    // 当前移动中尚未达到下一次生成间隔的渲染毫秒数。
    double m_elapsedMs = 0.0;
};

}  // namespace mugen
