#pragma once

#include <cstdint>
#include <string>

namespace mugen::avatar
{
// 由资源行解析动作文件；缺失行保留空路径语义。
std::string motionFile(int32_t resSpineId);
}  // namespace mugen::avatar
