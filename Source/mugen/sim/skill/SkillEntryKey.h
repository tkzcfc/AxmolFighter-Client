#pragma once

#include "mugen/conf/tables/SkillTables.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/core/reflect/Reflect.h"
#include "mugen/sim/input/InputTypes.h"

#include <cstdint>
#include <optional>
#include <string>

namespace mugen::sim
{
// 技能簿条目的来源类别；数值进入快照，稀疏枚举没有上界成员。
enum class SkillEntryKind : uint8_t
{
    BasicAction = 1,     // 固定动作，值为 EnumBasicAction。
    Hotbar = 2,          // 装配栏位置，值为 HotbarSlotId。
    Command = 3,         // 未装配的已学指令条目，值为叶子 id。
    Monster = 4,         // 怪物普通技能，值为配置中的零基下标。
    MonsterSpecial = 5,  // 怪物特殊技能，值为 EnumMonsterSpecialSkill。
};

// 怪物特殊技能在配置中的明确含义。
enum class EnumMonsterSpecialSkill : int32_t
{
    Wake = 1,    // 警觉时使用。
    Backup = 2,  // 备用技能。
    Idle = 3,    // 待机时使用。
};

// 技能簿条目身份；运行时下标仍由 SkillRuntime::slot 单独保存。
struct SkillEntryKey
{
    // 条目的来源类别。
    SkillEntryKind kind = SkillEntryKind::BasicAction;
    // 类别内的标识；默认值为无固定动作。
    int32_t value = 0;

    constexpr bool operator==(const SkillEntryKey&) const = default;
    MG_REFLECT(SkillEntryKey, kind, value)
};

// 目标中的 Command 值 0 表示任意未装配指令条目，其余目标精确匹配。
constexpr bool matchesSkillEntry(SkillEntryKey target, SkillEntryKey entry)
{
    return target == entry || (target.kind == SkillEntryKind::Command && target.value == 0 &&
                               entry.kind == SkillEntryKind::Command);
}

// 固定动作的条目键。
constexpr SkillEntryKey basicActionKey(conf::EnumBasicAction action)
{
    return {SkillEntryKind::BasicAction, static_cast<int32_t>(action)};
}

// 装配栏位置的条目键。
constexpr SkillEntryKey hotbarEntryKey(conf::HotbarSlotId slot)
{
    return {SkillEntryKind::Hotbar, static_cast<int32_t>(slot)};
}

// 怪物特殊技能的条目键。
constexpr SkillEntryKey monsterSpecialKey(EnumMonsterSpecialSkill special)
{
    return {SkillEntryKind::MonsterSpecial, static_cast<int32_t>(special)};
}

// 按键本义对应的条目；Skill 和 Awaken 没有直接条目。
inline std::optional<SkillEntryKey> inputEntryKey(InputKey key)
{
    if (const auto index = hotbarIndex(key))
        return hotbarEntryKey(static_cast<conf::HotbarSlotId>(*index + 1));
    if (key == InputKey::Attack)
        return basicActionKey(conf::EnumBasicAction::Attack);
    if (key == InputKey::Jump)
        return basicActionKey(conf::EnumBasicAction::Sprint);
    if (key == InputKey::Dodge)
        return basicActionKey(conf::EnumBasicAction::Dodge);
    if (key == InputKey::Crazy)
        return basicActionKey(conf::EnumBasicAction::Crazy);
    return std::nullopt;
}

// 供摘要与调试界面使用的条目名称，不参与模拟规则。
inline std::string skillEntryName(SkillEntryKey key)
{
    switch (key.kind)
    {
    case SkillEntryKind::BasicAction:
        switch (static_cast<conf::EnumBasicAction>(key.value))
        {
        case conf::EnumBasicAction::None:
            return "-";
        case conf::EnumBasicAction::Attack:
            return "basic:attack";
        case conf::EnumBasicAction::Sprint:
            return "basic:sprint";
        case conf::EnumBasicAction::Dodge:
            return "basic:dodge";
        case conf::EnumBasicAction::Crazy:
            return "basic:crazy";
        }
        break;
    case SkillEntryKind::Hotbar:
        return "hotbar:" + std::to_string(key.value);
    case SkillEntryKind::Command:
        return "command:" + std::to_string(key.value);
    case SkillEntryKind::Monster:
        return "monster:" + std::to_string(key.value);
    case SkillEntryKind::MonsterSpecial:
        switch (static_cast<EnumMonsterSpecialSkill>(key.value))
        {
        case EnumMonsterSpecialSkill::Wake:
            return "monster:wake";
        case EnumMonsterSpecialSkill::Backup:
            return "monster:backup";
        case EnumMonsterSpecialSkill::Idle:
            return "monster:idle";
        }
        break;
    }
    return "?";
}
}  // namespace mugen::sim
