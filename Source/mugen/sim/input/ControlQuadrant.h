#pragma once

#include <cstdint>

namespace mugen::sim
{
// 象限决定两轴符号，角度决定哪些轴参与移动。
// 玩家纯上归左上、纯下归右下，连点判定也使用该象限的水平符号。
enum class ControlQuadrant : int32_t
{
    // 无方向。
    None = 0,
    // 右上。
    UpRight = 1,
    // 右下。
    DownRight = 2,
    // 左下。
    DownLeft = 3,
    // 左上。
    UpLeft = 4,
};

// 非纯垂直时需要写入水平向量。
constexpr bool hasHorizontal(int32_t angle)
{
    return angle != 90000;
}

// 非纯水平时需要写入纵深向量。
constexpr bool hasVertical(int32_t angle)
{
    return angle != 0;
}

// 象限在水平轴上的移动符号：右为正，左为负。
constexpr int32_t vectorX(ControlQuadrant quadrant)
{
    if (quadrant == ControlQuadrant::None)
        return 0;
    return quadrant == ControlQuadrant::UpRight || quadrant == ControlQuadrant::DownRight ? 1 : -1;
}

// 象限在纵深轴上的移动符号：上为正，下为负。
constexpr int32_t vectorZ(ControlQuadrant quadrant)
{
    if (quadrant == ControlQuadrant::None)
        return 0;
    return quadrant == ControlQuadrant::UpRight || quadrant == ControlQuadrant::UpLeft ? 1 : -1;
}

}  // namespace mugen::sim
