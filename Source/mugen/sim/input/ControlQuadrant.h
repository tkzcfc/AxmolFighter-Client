#pragma once

#include <cstdint>

namespace mugen::sim
{
// 方向象限编码，与移动叶子的向量符号一致。
// 四个象限是 90 度扇区，每块占住一条坐标轴；纯方向靠 angle 与斜向区分
// （0 水平、45000 斜向、90000 垂直）。
//
//               上  ← 归 UpLeft(4)
//                |
//         4      |      1
//                |
// 左 ← 归 3 -----+----- 右  ← 归 UpRight(1)
//                |
//         3      |      2
//                |
//               下  ← 归 DownRight(2)
//
// InputDirection 换算出的组合（见 aimOf）（DownRight 不会配 angle=0）：
// 方向  | quadrant  | angle           | 走向
// 右    | UpRight   | 0（水平）       | 右
// 左    | DownLeft  | 0（水平）       | 左
// 上    | UpLeft    | 90000（垂直）   | 上
// 下    | DownRight | 90000（垂直）   | 下
// 右+上 | UpRight   | 45000（斜向）   | 右上 45 度
// 右+下 | DownRight | 45000（斜向）   | 右下 45 度
// 左+下 | DownLeft  | 45000（斜向）   | 左下 45 度
// 左+上 | UpLeft    | 45000（斜向）   | 左上 45 度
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
