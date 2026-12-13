#pragma once

#include <cstdint>

namespace mugen::fixed_detail
{

// 无溢出地取得有符号整数的无符号幅值，包括最小负数。
inline constexpr uint64_t magnitude(int64_t value)
{
    const uint64_t bits = static_cast<uint64_t>(value);
    return value < 0 ? (~bits + 1) : bits;
}

}  // namespace mugen::fixed_detail
