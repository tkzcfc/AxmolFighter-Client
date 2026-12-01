#pragma once

#include "mugen/conf/GameDef.h"
#include "mugen/core/MacroDefinition.h"
#include "mugen/core/StdC.h"

#include <cstdint>
#include <optional>
#include <vector>

NS_MG_BEGIN

namespace character_class
{
// 从职业编号查找启用的职业。
std::optional<CharacterClass> fromId(int32_t classId);
// 查找职业对应的默认角色配置 id。
std::optional<int32_t> defaultRoleId(CharacterClass characterClass);
// 从角色配置 id 查找其启用职业。
std::optional<CharacterClass> fromRoleId(int32_t roleConfigId);
// 按创角配置顺序返回全部启用职业。
std::vector<CharacterClass> selectableClasses();
}  // namespace character_class

NS_MG_END
