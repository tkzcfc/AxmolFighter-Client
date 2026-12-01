#include "mugen/conf/CharacterClassRules.h"

#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/CreateRoleTables.h"

NS_MG_BEGIN

namespace character_class
{
namespace
{
const auto& createRoles()
{
    return conf::Config::instance().table<conf::CreateRoleConfig>();
}
}  // namespace

std::optional<CharacterClass> fromId(int32_t classId)
{
    for (const auto& row : createRoles())
    {
        if (row.enabled && row.id == classId)
            return static_cast<CharacterClass>(row.id);
    }
    return std::nullopt;
}

std::optional<int32_t> defaultRoleId(CharacterClass characterClass)
{
    const int32_t classId = static_cast<int32_t>(characterClass);
    for (const auto& row : createRoles())
    {
        if (row.enabled && row.id == classId)
            return row.roleId;
    }
    return std::nullopt;
}

std::optional<CharacterClass> fromRoleId(int32_t roleConfigId)
{
    for (const auto& row : createRoles())
    {
        if (row.enabled && row.roleId == roleConfigId)
            return static_cast<CharacterClass>(row.id);
    }
    return std::nullopt;
}

std::vector<CharacterClass> selectableClasses()
{
    std::vector<CharacterClass> result;
    for (const auto& row : createRoles())
    {
        if (row.enabled)
            result.push_back(static_cast<CharacterClass>(row.id));
    }
    return result;
}
}  // namespace character_class

NS_MG_END
