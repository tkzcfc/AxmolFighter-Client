#pragma once

#include "mugen/core/StdC.h"

#include <string_view>

NS_MG_BEGIN

// 镜头：焦点居中 → viewPos，指数平滑拉近；地图根 setPosition(viewPos)
class VirtualCamera
{
public:
    VirtualCamera();

    static std::unique_ptr<VirtualCamera> create();

    bool init();

    void setViewPortSize(const ax::Size& viewSize);
    void setRegion(const ax::Size& regionSize);
    void setWorldSize(const ax::Size& worldSize) { setRegion(worldSize); }

    void setFocusPosition(const ax::Vec2& focusPos);
    void setTargetPosition(const ax::Vec2& targetPos) { setFocusPosition(targetPos); }

    void snapToFocus();

    /** 按配置启动震屏；逻辑顿帧由调用方处理。 */
    bool shake(float amplitudeX, float amplitudeY, float durationMs, int32_t times, std::string_view modifier,
               int32_t level);
    /** 立即停止震屏并清除当前偏移。 */
    void cancelShake();

    const ax::Vec2& getViewPosition() const { return m_glPosition; }
    const ax::Vec2& getFocusPosition() const { return m_focusPosition; }
    const ax::Vec2& getShakeOffset() const { return m_shakeOffset; }

    void setCall(const std::function<void(float, float, float)>& call) { m_call = call; }

    void doUpdate(float delta);

public:
    MG_SYNTHESIZE(float, m_zoom, Zoom);
    MG_SYNTHESIZE_IS(bool, m_enableCollision, EnableCollision);
    // 指数衰减跟随速度（越大越快跟上）。<=0 瞬时跟随。推荐 3~12。
    MG_SYNTHESIZE(float, m_smoothSpeed, SmoothSpeed);
    MG_SYNTHESIZE_PASS_BY_REF(ax::Vec2, m_anchorPoint, AnchorPoint);

private:
    // 震屏包络曲线；输入字符串只在启动时解析一次。
    enum class ShakeEnvelope : uint8_t
    {
        Increase,
        Decrease,
        IncreaseThenDecrease
    };

    ax::Vec2 computeIdealViewPosition() const;
    void clampViewPosition(ax::Vec2& viewPos) const;
    void applyCall();
    void updateShake(float deltaSec);

private:
    ax::Size m_viewSize;
    ax::Size m_regionSize;

    ax::Vec2 m_focusPosition;
    ax::Vec2 m_glPosition;

    bool m_hasFocus = false;
    ax::Vec2 m_cachePos;
    float m_cacheScale = 0.0f;

    // 震屏
    bool m_shaking = false;
    // 当前震屏优先级；只有更高等级才能替换。
    int32_t m_shakeLevel = 0;
    // 横纵震屏振幅。
    float m_shakeAmplitudeX = 0.0f;
    float m_shakeAmplitudeY = 0.0f;
    // 震屏时长与已播放时间，单位为毫秒。
    float m_shakeDurationMs = 0.0f;
    float m_shakeElapsedMs  = 0.0f;
    // 每次震屏周期数。
    int32_t m_shakeTimes = 0;
    // 按配置解析出的震屏包络。
    ShakeEnvelope m_shakeEnvelope = ShakeEnvelope::Increase;
    // 当前震屏偏移。
    ax::Vec2 m_shakeOffset;

    std::function<void(float, float, float)> m_call;
};

NS_MG_END
