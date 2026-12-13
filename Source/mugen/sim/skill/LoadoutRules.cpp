#include "mugen/sim/skill/LoadoutRules.h"

#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/tables/SkillTables.h"

#include <algorithm>
#include <cstdlib>

namespace mugen::loadout
{
// 先核对职业与栏位数量，再按栏位顺序报告首个不合法的技能条目。
LoadoutError validate(const sim::PlayerSetup& setup)
{
    const auto& config     = conf::Config::instance();
    const auto* profession = config.find<conf::ProfessionConfig>(static_cast<int32_t>(setup.professionId));
    if (!profession)
        return LoadoutError::UnknownProfession;
    const auto characterClass = character_class::fromRoleId(setup.roleId);
    if (!characterClass || *characterClass != profession->baseClassId)
        return LoadoutError::ProfessionClassMismatch;
    if (setup.hotbarLeafIds.size() != config.table<conf::HotbarSlotConfig>().size())
        return LoadoutError::HotbarLengthMismatch;

    const auto learned = profession::learnedLeafIds(setup.professionId);
    for (size_t i = 0; i < setup.hotbarLeafIds.size(); ++i)
    {
        const conf::SkillLeafId leafId = setup.hotbarLeafIds[i];
        if (leafId == conf::SkillLeafId::None)
            continue;
        if (std::find(learned.begin(), learned.end(), leafId) == learned.end())
            return LoadoutError::LeafNotLearned;
        // 已学会的条目来自技能树，转换器保证其在 skill_leaf 表中存在。
        const auto& leaf = config.getById<conf::SkillLeafConfig>(leafId);
        if (leaf.activation != conf::EnumSkillActivation::Active)
            return LoadoutError::LeafNotActive;
        if (leaf.basicAction != conf::EnumBasicAction::None)
            return LoadoutError::LeafIsBasicAction;
        if (std::find(setup.hotbarLeafIds.begin(), setup.hotbarLeafIds.begin() + static_cast<std::ptrdiff_t>(i), leafId) !=
            setup.hotbarLeafIds.begin() + static_cast<std::ptrdiff_t>(i))
            return LoadoutError::DuplicateLeaf;
    }
    return LoadoutError::Ok;
}

// 返回供客户端和战斗服记录的装配错误名。
std::string_view toString(LoadoutError error)
{
    switch (error)
    {
    case LoadoutError::Ok:
        return "Ok";
    case LoadoutError::UnknownProfession:
        return "UnknownProfession";
    case LoadoutError::ProfessionClassMismatch:
        return "ProfessionClassMismatch";
    case LoadoutError::HotbarLengthMismatch:
        return "HotbarLengthMismatch";
    case LoadoutError::LeafNotLearned:
        return "LeafNotLearned";
    case LoadoutError::LeafNotActive:
        return "LeafNotActive";
    case LoadoutError::LeafIsBasicAction:
        return "LeafIsBasicAction";
    case LoadoutError::DuplicateLeaf:
        return "DuplicateLeaf";
    }
    return "Unknown";
}

// 指定职业必须与角色的基础职业一致，否则无法构造默认装配。
sim::PlayerSetup defaultSetup(int32_t roleId, conf::ProfessionId professionId)
{
    sim::PlayerSetup setup;
    setup.roleId              = roleId;
    const auto characterClass = character_class::fromRoleId(roleId);
    if (!characterClass)
    {
        MG_LOG_E("Default loadout requires a class role: roleId={}", roleId);
        MG_ASSERT(false && "Role has no enabled character class");
        std::abort();
    }
    const auto* profession = conf::Config::instance().find<conf::ProfessionConfig>(static_cast<int32_t>(professionId));
    if (!profession || profession->baseClassId != *characterClass)
    {
        MG_LOG_E("Default loadout profession {} does not match role {}", static_cast<int32_t>(professionId), roleId);
        MG_ASSERT(false && "Profession does not match role class");
        std::abort();
    }
    setup.professionId = professionId;
    const auto& loadout =
        conf::Config::instance().getById<conf::DefaultLoadoutConfig>(professionId);
    setup.hotbarLeafIds = loadout.hotbarLeafIds;
    return setup;
}

// 未指定转职时使用基础职业的默认装配。
sim::PlayerSetup defaultSetup(int32_t roleId)
{
    const auto characterClass = character_class::fromRoleId(roleId);
    if (!characterClass)
    {
        MG_LOG_E("Default loadout requires a class role: roleId={}", roleId);
        MG_ASSERT(false && "Role has no enabled character class");
        std::abort();
    }
    return defaultSetup(roleId, profession::baseProfession(*characterClass).id);
}

// 战斗玩家必须有对应的建房装配，城镇和非玩家角色取默认装配。
sim::PlayerSetup classRoleLoadout(const sim::WorldSetup& world, int32_t roleId, std::optional<uint32_t> playerSlot)
{
    if (playerSlot && world.mode == sim::WorldMode::Battle)
    {
        for (const auto& player : world.players)
            if (player.slot == *playerSlot)
                return player;
        MG_LOG_E("Battle player slot {} has no PlayerSetup", *playerSlot);
        MG_ASSERT(false && "Battle player slot has no PlayerSetup");
        std::abort();
    }
    return defaultSetup(roleId);
}
}  // namespace mugen::loadout
