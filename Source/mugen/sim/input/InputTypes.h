#pragma once

#include "mugen/conf/GameDef.h"
#include "mugen/conf/HotbarLimits.h"
#include "mugen/sim/input/ControlQuadrant.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace mugen::sim
{
// 屏幕绝对方向（8 向 + 无方向），不含朝向信息。
enum class InputDirection : uint8_t
{
    Neutral = 0,  // 无方向。
    Up,           // 上（纵深远离镜头）。
    UpRight,      // 右上。
    Right,        // 右。
    DownRight,    // 右下。
    Down,         // 下（纵深靠近镜头）。
    DownLeft,     // 左下。
    Left,         // 左。
    UpLeft,       // 左上。
};
// 方向枚举的最大合法值，供边界校验使用。
inline constexpr InputDirection kLastInputDirection = InputDirection::UpLeft;

// 逻辑按键位集；物理键/触屏按钮在客户端映射到这里。单个成员是一个键，组合是键集合。
enum class InputKey : uint32_t
{
    None      = 0,          // 空集。
    Attack    = 1u << 0,    // 普攻。
    Jump      = 1u << 1,    // 跳跃键，当前绑定基础动作 Sprint。
    Skill     = 1u << 2,    // 指令键，单独按下无动作。
    Dodge     = 1u << 3,    // 闪避。
    Crazy     = 1u << 4,    // 爆气。
    Awaken    = 1u << 5,    // 觉醒，预留，sim 暂不处理。
    Artifact1 = 1u << 6,    // 神器活动槽 1。
    Artifact2 = 1u << 7,    // 神器活动槽 2。
    Hotbar1   = 1u << 8,    // 装配栏 1。
    Hotbar2   = 1u << 9,    // 装配栏 2。
    Hotbar3   = 1u << 10,   // 装配栏 3。
    Hotbar4   = 1u << 11,   // 装配栏 4。
    Hotbar5   = 1u << 12,   // 装配栏 5。
    Hotbar6   = 1u << 13,   // 装配栏 6。
    Hotbar7   = 1u << 14,   // 装配栏 7。
    Hotbar8   = 1u << 15,   // 装配栏 8。
    Hotbar9   = 1u << 16,   // 装配栏 9。
    Hotbar10  = 1u << 17,   // 装配栏 10。
    Hotbar11  = 1u << 18,   // 装配栏 11。
    Hotbar12  = 1u << 19,   // 装配栏 12。
    Hotbar13  = 1u << 20,   // 装配栏 13。
    Hotbar14  = 1u << 21,   // 装配栏 14。
    Hotbar15  = 1u << 22,   // 装配栏 15。
    Hotbar16  = 1u << 23,   // 装配栏 16。
    HotbarAll = 0x00FFFF00u,  // 全部装配栏键。
    Any       = 0x00FFFFFFu,  // 全部合法键（位 0–23）；其余位一律非法。
};
MG_ENUM_FLAGS(InputKey)
// 按键位集；与单个 InputKey 同一类型，命名上区分“集合”。
using InputKeyMask = InputKey;

// 装配栏键位固定 16 个；实际栏位数以 hotbar_slot 配置为准。
inline constexpr size_t kHotbarKeyCount = conf::kHotbarSlotCapacity;
// 装配栏第一个键所在的位。
inline constexpr uint32_t kHotbarFirstBit = 8;

// 装配栏下标（hotbar_slot 表顺序，0 起）→ 键；栏位 id 的映射由 inputEntryKey 读取配置。
constexpr InputKey hotbarKey(size_t index)
{
    return static_cast<InputKey>(1u << (kHotbarFirstBit + static_cast<uint32_t>(index)));
}
// 键 → 装配栏下标；非装配栏键返回空。
constexpr std::optional<size_t> hotbarIndex(InputKey key)
{
    for (size_t index = 0; index < kHotbarKeyCount; ++index)
        if (hotbarKey(index) == key)
            return index;
    return std::nullopt;
}

// 绝对输入方向对应的移动象限和角度，单位为千分之一度。
struct DirectionAim
{
    // 方向象限。
    ControlQuadrant quadrant = ControlQuadrant::None;
    // 角度：0 水平、45000 斜向、90000 垂直。
    int32_t angle = 0;
};
// 方向 → 象限/角度的唯一换算。
constexpr DirectionAim aimOf(InputDirection direction)
{
    switch (direction)
    {
    case InputDirection::Neutral:
        return {ControlQuadrant::None, 0};
    case InputDirection::Up:
        return {ControlQuadrant::UpLeft, 90000};
    case InputDirection::UpRight:
        return {ControlQuadrant::UpRight, 45000};
    case InputDirection::Right:
        return {ControlQuadrant::UpRight, 0};
    case InputDirection::DownRight:
        return {ControlQuadrant::DownRight, 45000};
    case InputDirection::Down:
        return {ControlQuadrant::DownRight, 90000};
    case InputDirection::DownLeft:
        return {ControlQuadrant::DownLeft, 45000};
    case InputDirection::Left:
        return {ControlQuadrant::DownLeft, 0};
    case InputDirection::UpLeft:
        return {ControlQuadrant::UpLeft, 45000};
    }
    return {};
}
}  // namespace mugen::sim
