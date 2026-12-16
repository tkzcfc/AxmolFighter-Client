#include "doctest.h"
#include "../support/ContentVfs.h"

#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/tables/SkillTables.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Components.h"
#include "mugen/sim/World.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/skill/SkillComponents.h"

#include <algorithm>
#include <string>
#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 校验结果的名字；doctest 会经 ADL 找到 loadout::toString，因此比较名字而不是枚举值。
std::string validateName(const mugen::sim::PlayerSetup& setup)
{
    return std::string(mugen::loadout::toString(mugen::loadout::validate(setup)));
}
// 加载配置与动画资源。
void loadAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
}

// 用给定玩家装配启动单人战斗，返回玩家角色。
Entity bootWithLoadout(World& world, const PlayerSetup& player)
{
    loadAssets();
    WorldSetup setup;
    setup.seed       = 31;
    setup.mode       = WorldMode::Battle;
    setup.roomId     = 2071501;
    setup.aiEnabled  = false;
    setup.players.push_back(player);
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    Entity found;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.configId == player.roleId)
            found = entity;
    });
    REQUIRE(world.ecs().alive(found));
    return found;
}
}  // namespace

TEST_CASE("skill book follows an edited hotbar")
{
    loadAssets();
    PlayerSetup player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level       = 1;
    player.camp        = 2;
    const auto moved = player.hotbarLeafIds[0];
    REQUIRE(moved != mugen::conf::SkillLeafId::None);
    REQUIRE(player.hotbarLeafIds.size() == kHotbarKeyCount);
    REQUIRE(player.hotbarLeafIds[15] == mugen::conf::SkillLeafId{0});
    player.hotbarLeafIds[15] = moved;
    player.hotbarLeafIds[0] = mugen::conf::SkillLeafId{0};
    REQUIRE(validateName(player) == "Ok");

    World world;
    const Entity hero = bootWithLoadout(world, player);
    const auto& book  = world.ecs().get<SkillBookComponent>(hero);
    REQUIRE(book.hotbar.size() == player.hotbarLeafIds.size());
    CHECK(book.hotbar[0] == kNoSkill);
    REQUIRE(book.hotbar[15] != kNoSkill);
    CHECK(book.entries[static_cast<size_t>(book.hotbar[15])] == SkillEntryKey{SkillEntryKind::Hotbar, 16});
    // 同一条目换栏位后保留来源叶子和技能链。
    World reference;
    const Entity defaultHero = bootWithLoadout(
        reference, [] {
            PlayerSetup base = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
            base.level       = 1;
            base.camp        = 2;
            return base;
        }());
    const auto& defaultBook = reference.ecs().get<SkillBookComponent>(defaultHero);
    REQUIRE(defaultBook.hotbar[0] != kNoSkill);
    CHECK(defaultBook.entries[static_cast<size_t>(defaultBook.hotbar[0])] == SkillEntryKey{SkillEntryKind::Hotbar, 1});
    std::vector<int32_t> movedChain;
    std::vector<int32_t> defaultChain;
    for (const auto& skill : book.skills)
        if (skill.slot == book.hotbar[15])
        {
            CHECK(skill.leafId == moved);
            movedChain.push_back(skill.configId);
        }
    for (const auto& skill : defaultBook.skills)
        if (skill.slot == defaultBook.hotbar[0])
            defaultChain.push_back(skill.configId);
    REQUIRE_FALSE(movedChain.empty());
    CHECK(movedChain == defaultChain);
}

TEST_CASE("skill book with an empty hotbar keeps only basic actions")
{
    loadAssets();
    PlayerSetup player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level       = 1;
    player.camp        = 2;
    std::fill(player.hotbarLeafIds.begin(), player.hotbarLeafIds.end(), mugen::conf::SkillLeafId::None);
    REQUIRE(validateName(player) == "Ok");

    World world;
    const Entity hero = bootWithLoadout(world, player);
    const auto& book  = world.ecs().get<SkillBookComponent>(hero);
    std::vector<conf::EnumBasicAction> actions;
    for (const auto& skill : book.skills)
    {
        const auto& leaf = conf::Config::instance().getById<conf::SkillLeafConfig>(skill.leafId);
        CHECK(leaf.basicAction != conf::EnumBasicAction::None);
        if (skill.step == 1 && skill.link == 1)
            actions.push_back(leaf.basicAction);
    }
    const std::vector<conf::EnumBasicAction> expected = {
        conf::EnumBasicAction::Attack, conf::EnumBasicAction::Attack, conf::EnumBasicAction::Sprint,
        conf::EnumBasicAction::Dodge, conf::EnumBasicAction::Crazy};
    CHECK(actions == expected);
    const std::vector<SkillEntryKey> expectedEntries = {
        basicActionKey(conf::EnumBasicAction::Attack), basicActionKey(conf::EnumBasicAction::Sprint),
        basicActionKey(conf::EnumBasicAction::Dodge), basicActionKey(conf::EnumBasicAction::Crazy)};
    CHECK(book.entries == expectedEntries);
    for (const int32_t index : book.hotbar)
        CHECK(index == kNoSkill);
}

TEST_CASE("first-advance profession loadout builds the skill book")
{
    loadAssets();
    PlayerSetup player =
        loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman), conf::ProfessionId{11});
    player.level = 1;
    player.camp  = 2;
    REQUIRE(validateName(player) == "Ok");
    REQUIRE(player.professionId == conf::ProfessionId{11});

    World world;
    const Entity hero = bootWithLoadout(world, player);
    const auto& book  = world.ecs().get<SkillBookComponent>(hero);
    const auto& row =
        conf::Config::instance().getById<conf::DefaultLoadoutConfig>(player.professionId);
    REQUIRE(book.hotbar.size() == row.hotbarLeafIds.size());
    for (size_t i = 0; i < row.hotbarLeafIds.size(); ++i)
    {
        if (row.hotbarLeafIds[i] == mugen::conf::SkillLeafId{0})
        {
            CHECK(book.hotbar[i] == kNoSkill);
            continue;
        }
        REQUIRE(book.hotbar[i] != kNoSkill);
        CHECK(book.entries[static_cast<size_t>(book.hotbar[i])] ==
              SkillEntryKey{SkillEntryKind::Hotbar, static_cast<int32_t>(i + 1)});
        bool found = false;
        for (const auto& skill : book.skills)
        {
            if (skill.slot != book.hotbar[i])
                continue;
            CHECK(skill.leafId == row.hotbarLeafIds[i]);
            found = true;
            break;
        }
        CHECK(found);
    }
}
