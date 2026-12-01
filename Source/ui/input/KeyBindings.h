#pragma once

#include "axmol.h"
#include "mugen/sim/input/InputSampler.h"

#include <map>
#include <optional>

namespace gameui
{
// 一个物理键绑定到的逻辑输入：方向键或逻辑按键二选一。
struct BoundInput
{
    // 是否绑定到方向键。
    bool isDirection = false;
    // 方向键（isDirection 为 true 时有效）。
    mugen::sim::DirectionKey direction = mugen::sim::DirectionKey::Left;
    // 逻辑按键（isDirection 为 false 时有效）。
    mugen::sim::InputKey key = mugen::sim::InputKey::None;
};

// 物理键 → 逻辑输入的绑定表。持久化与改键界面以后再做，目前只有默认键位。
class KeyBindings
{
public:
    // 默认键位：方向键移动；X 普攻、C 跳跃、空格指令键、Z 闪避、V 爆气、B 觉醒；
    // 装配栏第一排 A S D F G H（1-6），第二排 Q W E R T Y（7-12）。
    static KeyBindings defaults();
    // 查找物理键的绑定；未绑定返回空。
    std::optional<BoundInput> find(ax::EventKeyboard::KeyCode code) const;
    // 把一次物理键按下/松开写入采样器；未绑定的键忽略。
    void apply(mugen::sim::InputSampler& sampler, ax::EventKeyboard::KeyCode code, bool down) const;

private:
    // 物理键到逻辑输入。
    std::map<ax::EventKeyboard::KeyCode, BoundInput> m_bindings;
};
}  // namespace gameui
