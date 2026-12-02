#pragma once

#include <cstdint>

namespace mugen::conf
{
// 技能树叶子配置的身份；与技能配置 id、条目键和运行时下标分开。
enum class SkillLeafId : int32_t
{
    None = 0,  // 没有来源叶子或空装配栏。
};
}  // namespace mugen::conf
