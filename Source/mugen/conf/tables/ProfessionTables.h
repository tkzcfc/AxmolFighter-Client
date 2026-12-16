#pragma once

#include "mugen/core/reflect/Reflect.h"
#include "mugen/conf/GameDef.h"

#include <cstdint>
#include <string>

namespace mugen::conf
{
// 职业配置 id（profession 表 id）。与 CharacterClass、角色配置 id 是不同的概念，不能互相换算。
enum class ProfessionId : int32_t
{
    None = 0,  // 无职业；基础职业的 parentProfessionId 取该值。
};

// profession 表映射的职业层级配置。父子关系显式写在表里，不从 id 数位推断。
struct ProfessionConfig
{
    // 所属基础职业（创角职业），同一职业链上的各级职业取值相同。
    CharacterClass baseClassId = CharacterClass::kUnknown;
    // 职业基础衣服的 ResFashion id；0 保留创角选择。
    int32_t defaultClothes = 0;
    // 职业基础头发的 ResFashion id；0 保留创角选择。
    int32_t defaultHair = 0;
    // 职业基础皮肤的 ResFashion id；0 保留创角选择。
    int32_t defaultSkin = 0;
    // 界面展示用职业描述；不参与仿真。
    std::string description;
    // 职业 id。
    ProfessionId id = ProfessionId::None;
    // 界面展示用职业名称；不参与仿真。
    std::string name;
    // 上一级职业；基础职业为 None。
    ProfessionId parentProfessionId = ProfessionId::None;

    MG_REFLECT(ProfessionConfig, baseClassId, defaultClothes, defaultHair, defaultSkin, description, id, name,
               parentProfessionId)
};
}  // namespace mugen::conf
