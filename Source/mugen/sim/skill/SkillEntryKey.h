#pragma once

#include "mugen/conf/SkillEntryKey.h"
#include "mugen/sim/input/InputTypes.h"

#include <optional>

namespace mugen::sim
{
// 装配栏表中的零基下标对应的条目；调用方须保证下标有效。
SkillEntryKey hotbarEntryKeyAtIndex(size_t index);

// 按键本义对应的条目；Skill、Awaken 与未配置的装配栏没有直接条目。
std::optional<SkillEntryKey> inputEntryKey(InputKey key);
}  // namespace mugen::sim
