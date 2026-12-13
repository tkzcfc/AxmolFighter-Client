#pragma once

#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/Fixed.h"
#include <cstdint>
#include <optional>

namespace mugen::sim
{
class World;
enum class InputKey : uint32_t;

namespace view
{
// 普通按键的只读决策，神器由调用方独立调度。
struct AutoFightSkill
{
    InputKey key{};                    // 射程内的首选键，空值为 None。
    bool continuing = false;           // 选中当前槽位的下一段。
    bool pending = false;              // 已预约下一招，本帧不再发键。
    std::optional<Fixed> approachGap;   // 就绪技能可达的最大横向间距，进入射程后仍保留。
    bool casting = false;              // 当前正在施放技能。
};

// 调用前由目标视图确认敌人有效且玩家可攻击。纵深尚未对齐时仍提供追击距离。
AutoFightSkill readAutoFightSkill(const World& world, Entity player, Entity target);
}  // namespace view
}  // namespace mugen::sim
