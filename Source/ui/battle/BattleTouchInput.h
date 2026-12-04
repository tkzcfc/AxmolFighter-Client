#pragma once

#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/view/WorldView.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

namespace gameui
{

// HUD 与输入生产者共享的触屏边界；不改写键盘物理电平或协议采样基线。
class BattleTouchInput
{
public:
    // 按钮的一次触屏所有权；取消代次与手指标识必须同时匹配才能松开。
    struct ButtonTouch
    {
        // 鼠标事件使用 -1，也必须与未持有状态区分。
        std::optional<int> touchId;
        // 按下时的取消代次。
        uint64_t generation = 0;
        // 按下时的逻辑键，不能被翻页后的绑定覆盖。
        mugen::sim::InputKey key = mugen::sim::InputKey::None;
    };

    explicit BattleTouchInput(mugen::sim::InputSampler& sampler) : m_sampler(sampler) {}

    // 每次采样前及世界恢复后重读权威事实；入口当帧尚未 blocking，也需要取消触屏。
    void syncWarning(const mugen::sim::BossWarningView& warning);
    bool enabled() const { return m_enabled; }
    uint64_t generation() const { return m_generation; }
    // 只接受当前代次的一根手指；过期的 TouchEnd 不得松开新按下的按钮。
    bool beginButton(ButtonTouch& owner, mugen::sim::InputKey key, int touchId);
    bool endButton(ButtonTouch& owner, int touchId);
    // 翻页前取消该按钮，防止旧手指影响重新绑定的栏位。
    void cancelButton(ButtonTouch& owner);
    // 只清空 Touch 来源，保留正常 Released 边沿。
    void cancel();
    // HUD 挂接摇杆与装配栏所有权的清理，不负责键盘或模拟状态。
    void setCancelCallback(std::function<void()> callback) { m_onCancel = std::move(callback); }
    // 禁用期间拒绝触屏按下，但始终允许松开。
    void setKey(mugen::sim::InputKey key, bool down);
    void setDirectionKey(mugen::sim::DirectionKey key, bool down);

private:
    mugen::sim::InputSampler& m_sampler;
    // 只记录当前禁用窗口；过期快照不取消，回退重新进入活动窗口则取消一次。
    std::optional<std::pair<int32_t, uint64_t>> m_warningOccurrence;
    uint64_t m_generation = 0;
    bool m_enabled = true;
    std::function<void()> m_onCancel;
};

}  // namespace gameui
