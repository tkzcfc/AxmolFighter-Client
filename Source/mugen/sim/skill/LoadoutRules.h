#pragma once

#include "mugen/sim/WorldSetup.h"

#include <cstdint>
#include <optional>
#include <string_view>

// 玩家装配（职业 + 装配栏条目）的唯一校验入口。放在 sim 层是因为它校验的是 sim::PlayerSetup，
// 而规则只读配置（职业链、技能条目、栏位表），战斗服建房、BattleBootstrap 与测试共用同一实现。
namespace mugen::loadout
{
// 装配校验结果；Ok 之外的每个值对应一条被违反的规则。
enum class LoadoutError : uint8_t
{
    // 装配合法。
    Ok,
    // professionId 不在 profession 表中。
    UnknownProfession,
    // roleId 没有启用职业，或其职业与职业的 baseClassId 不一致。
    ProfessionClassMismatch,
    // hotbarLeafIds 长度不等于 hotbar_slot 表行数。
    HotbarLengthMismatch,
    // 装配栏条目不在该职业链已学会的条目中。
    LeafNotLearned,
    // 装配栏条目是被动条目，被动条目不可装配。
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
// 构造使用默认装配的玩家出生配置：roleId 所属职业的基础职业 + default_loadout 中该职业的装配栏，其余字段取默认值。
// 角色没有启用职业或职业没有默认装配属于配置错误，记录并断言。
sim::PlayerSetup defaultSetup(int32_t roleId);
// 构造指定职业的默认装配：professionId 必须与 roleId 的创角职业一致，装配栏取 default_loadout 该行。
sim::PlayerSetup defaultSetup(int32_t roleId, conf::ProfessionId professionId);
// 职业角色出生时使用的装配：战斗世界的玩家取 WorldSetup 中同槽位的 PlayerSetup（已由 BattleBootstrap 校验）；
// 城镇角色与非玩家职业角色没有装配输入，按规则使用其创角职业的默认装配（defaultSetup）。
sim::PlayerSetup classRoleLoadout(const sim::WorldSetup& world, int32_t roleId, std::optional<uint32_t> playerSlot);
}  // namespace mugen::loadout
