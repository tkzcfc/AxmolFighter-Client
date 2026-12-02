#pragma once

#include "axmol.h"
#include "ui/input/KeyBindingsData.h"

#include <map>
#include <optional>

namespace gameui
{
// 物理键 → 逻辑输入的绑定表；持久化使用 UserDefault，改键界面另行提供。
class KeyBindings
{
public:
    // 默认键位：方向键移动；X 普攻、C 跳跃、空格指令键、Z 闪避、V 爆气、B 觉醒；
    // 装配栏第一排 A S D F G H（1-6），第二排 Q W E R T Y（7-12）。
    static KeyBindings defaults();
    // 按键名保存当前整套键位并 flush；非法数据拒绝保存并输出英文日志。
    bool save() const;
    // 读取整套键位；缺少存储时使用默认值，损坏时记录原因并重置存储，返回 false。
    bool load();
    // 显式恢复默认键位，同时覆盖并刷新持久化数据。
    void resetToDefault();
    // 查找物理键的绑定；未绑定返回空。
    std::optional<BoundInput> find(ax::EventKeyboard::KeyCode code) const;
    // 把一次物理键按下/松开写入采样器；未绑定的键忽略。
    void apply(mugen::sim::InputSampler& sampler, ax::EventKeyboard::KeyCode code, bool down) const;

private:
    // 物理键到逻辑输入。
    std::map<ax::EventKeyboard::KeyCode, BoundInput> m_bindings;
};
}  // namespace gameui
