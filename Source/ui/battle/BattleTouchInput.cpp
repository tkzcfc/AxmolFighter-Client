#include "ui/battle/BattleTouchInput.h"

namespace gameui
{
namespace
{
using mugen::sim::InputKey;
using mugen::sim::InputSource;
}  // namespace

void BattleTouchInput::syncWarning(const mugen::sim::BossWarningView& warning)
{
    // present 保留到警告尾段；只禁用入口当帧与权威 blocking 窗口，不重算模拟时长。
    m_enabled = !(warning.present && (warning.blocking || warning.elapsedFrames == 0));
    if (m_enabled)
    {
        m_warningOccurrence.reset();
        return;
    }
    const auto occurrence = std::pair{warning.roomId, warning.startFrame};
    if (m_warningOccurrence == occurrence)
        return;
    // 先记录发生身份，清理摇杆触发方向松开回调时不会再次进入取消。
    m_warningOccurrence = occurrence;
    cancel();
}

bool BattleTouchInput::beginButton(ButtonTouch& owner, InputKey key, int touchId)
{
    if (!m_enabled || key == InputKey::None || (owner.touchId.has_value() && owner.generation == m_generation))
        return false;
    owner = {touchId, m_generation, key};
    setKey(key, true);
    return true;
}

bool BattleTouchInput::endButton(ButtonTouch& owner, int touchId)
{
    if (owner.touchId != touchId || owner.generation != m_generation)
        return false;
    setKey(owner.key, false);
    owner = {};
    return true;
}

void BattleTouchInput::cancelButton(ButtonTouch& owner)
{
    if (owner.touchId.has_value() && owner.generation == m_generation)
        setKey(owner.key, false);
    owner = {};
}

void BattleTouchInput::cancel()
{
    ++m_generation;
    m_sampler.setKey(InputKey::Any, false, InputSource::Touch);
    for (const auto key : {mugen::sim::DirectionKey::Left, mugen::sim::DirectionKey::Right,
                          mugen::sim::DirectionKey::Up, mugen::sim::DirectionKey::Down})
        m_sampler.setDirectionKey(key, false, InputSource::Touch);
    if (m_onCancel)
        m_onCancel();
}

void BattleTouchInput::setKey(InputKey key, bool down)
{
    if (!down || m_enabled)
        m_sampler.setKey(key, down, InputSource::Touch);
}

void BattleTouchInput::setDirectionKey(mugen::sim::DirectionKey key, bool down)
{
    if (!down || m_enabled)
        m_sampler.setDirectionKey(key, down, InputSource::Touch);
}

}  // namespace gameui
