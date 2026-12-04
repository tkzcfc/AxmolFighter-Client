#pragma once

#include "FairyGUI.h"
#include "mugen/sim/input/InputSampler.h"

#include <array>
#include <functional>
#include <optional>

namespace gameui
{

// 虚拟摇杆控制器：绑定 FairyGUI Joystick 组件（含 touchArea 与 thumb），
// 按死区阈值将拖拽偏移映射为四个方向的按下/抬起状态。
class VirtualJoystick
{
public:
    using DirectionCallback = std::function<void(mugen::sim::DirectionKey key, bool pressed)>;
    using TouchEnabledCallback = std::function<bool()>;

    // 摇杆死区占半径的比例。
    static constexpr float kDeadZone = 0.25f;

    bool bind(fairygui::GComponent* joystick, DirectionCallback onDirectionChanged,
              TouchEnabledCallback touchEnabled = {});
    void release();

    bool isDirectionPressed(mugen::sim::DirectionKey key) const;
    const std::array<bool, 4>& directions() const { return m_direction; }

private:
    void update(const ax::Vec2& stagePos);
    void setDirection(bool left, bool right, bool up, bool down);

    fairygui::GComponent* m_joystick = nullptr;
    fairygui::GObject* m_thumb       = nullptr;
    ax::Vec2 m_thumbOrigin{};
    // 鼠标也使用 -1 手指标识，空值才表示没有拖拽所有者。
    std::optional<int> m_touchId;
    std::array<bool, 4> m_direction{};
    DirectionCallback m_onDirectionChanged;
    // 由所属 HUD 读取触屏是否开放；城镇未设置时保持原行为。
    TouchEnabledCallback m_touchEnabled;
};

}  // namespace gameui
