#pragma once

#include "mugen/sim/WorldSetup.h"

#include <cstdint>
#include <optional>
#include <string_view>

// 战斗服建房和客户端初始化共用玩家职业与装配栏校验。
namespace mugen::loadout
{
// 装配校验结果；Ok 之外的每个值对应一条被违反的规则。
enum class LoadoutError : uint8_t
{
    // 装配合法。
    Ok,
    // professionId 不在 profession 表中。
    UnknownProfession,
    // 角色没有启用的职业，或所选职业不属于该角色的基础职业。
    ProfessionClassMismatch,
    // hotbarLeafIds 长度不等于 hotbar_slot 表行数。
    HotbarLengthMismatch,
    // 装配栏条目不在该职业链已学会的条目中。
    LeafNotLearned,
    // 装配栏只能放主动技能。
    LeafNotActive,
    // 装配栏条目占用固定按键动作（basicAction != None），不进装配栏。
    LeafIsBasicAction,
    // 同一条目在装配栏中出现多次。
    DuplicateLeaf,
};

// 校验玩家装配；返回第一条被违反的规则，按装配栏顺序检查条目。
LoadoutError validate(const sim::PlayerSetup& setup);
// 校验结果的英文名，供日志与错误回报使用。
std::string_view toString(LoadoutError error);
// 使用角色基础职业的默认装配创建出生配置。未启用职业或缺少默认装配属于配置错误。
sim::PlayerSetup defaultSetup(int32_t roleId);
// 构造指定职业的默认装配：professionId 必须与 roleId 的创角职业一致，装配栏取 default_loadout 该行。
sim::PlayerSetup defaultSetup(int32_t roleId, conf::ProfessionId professionId);
// 战斗玩家按槽位取得已校验的建房装配，城镇和非玩家角色使用基础职业的默认装配。
sim::PlayerSetup classRoleLoadout(const sim::WorldSetup& world, int32_t roleId, std::optional<uint32_t> playerSlot);
}  // namespace mugen::loadout
