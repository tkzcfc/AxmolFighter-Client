#pragma once

#include "mugen/core/reflect/Reflect.h"

#include <cstdint>

namespace mugen::conf
{
// 转换器已校验范围的八位 RGB 颜色，不携带职业或角色身份。
struct RGB8
{
    // 红色通道，范围 0..255。
    uint8_t r = 0;
    // 绿色通道，范围 0..255。
    uint8_t g = 0;
    // 蓝色通道，范围 0..255。
    uint8_t b = 0;

    MG_REFLECT(RGB8, r, g, b)
};

// 角色残影的显式颜色绑定，不随当前动作是否启用残影而改变。
struct GhostColor
{
    // 残影采样使用的颜色。
    RGB8 rgb;

    MG_REFLECT(GhostColor, rgb)
};
}  // namespace mugen::conf
