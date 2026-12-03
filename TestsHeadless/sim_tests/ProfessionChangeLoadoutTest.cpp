#include "InputTestSupport.h"
#include "doctest.h"
#include "../support/ContentVfs.h"

#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/tables/ProfessionTables.h"
#include "mugen/conf/tables/SkillTables.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/view/HudView.h"

#include <algorithm>
#include <string>
#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 校验结果的名字；doctest 会经 ADL 找到 loadout::toString，因此比较名字而不是枚举值。
std::string validateName(const PlayerSetup& setup)
{
    return std::string(loadout::toString(loadout::validate(setup)));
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
    setup.seed      = 31;
    setup.mode      = WorldMode::Battle;
    setup.roomId    = 2071501;
    setup.aiEnabled = false;
    setup.players.push_back(player);
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world.ecs().singleton<PlayerSlots>().entities.at(0);
}

// 本分支技能树上可装配的主动非固定动作条目（空指令进栏；非空指令留栏外）。
struct BranchLeaves
{
    std::vector<conf::SkillLeafId> hotbar;
    std::vector<conf::SkillLeafId> command;
};

BranchLeaves branchLeaves(conf::ProfessionId professionId)
{
    const auto* tree = profession::findSkillTree(professionId, conf::EnumTreeCategory::FirstProfession);
    REQUIRE(tree != nullptr);
    BranchLeaves out;
    for (const auto leafId : profession::treeLeafIds(*tree))
    {
        const auto& leaf = conf::Config::instance().getById<conf::SkillLeafConfig>(leafId);
        if (leaf.activation != conf::EnumSkillActivation::Active)
            continue;
        if (leaf.basicAction != conf::EnumBasicAction::None)
            continue;
        if (leaf.command.empty())
            out.hotbar.push_back(leafId);
        else
            out.command.push_back(leafId);
    }
    return out;
}

bool containsLeaf(const std::vector<conf::SkillLeafId>& ids, conf::SkillLeafId leafId)
{
    return std::find(ids.begin(), ids.end(), leafId) != ids.end();
}
}  // namespace

TEST_CASE("advanced profession default loadout validates and casts branch skills")
{
    loadAssets();
    int advancedCount = 0;
    for (const auto& profession : conf::Config::instance().table<conf::ProfessionConfig>())
    {
        if (profession.parentProfessionId == conf::ProfessionId::None)
            continue;
        ++advancedCount;
        CAPTURE(static_cast<int32_t>(profession.id));
        CHECK_FALSE(profession.name.empty());
        CHECK_FALSE(profession.description.empty());

        const auto roleId = *character_class::defaultRoleId(profession.baseClassId);
        PlayerSetup player = loadout::defaultSetup(roleId, profession.id);
        // 覆盖最高 unlockRoleLevel（60）与 EP 消耗；sim 不读解锁字段，资源由出生组件补满。
        player.level = 60;
        player.camp  = 2;
        CHECK(validateName(player) == "Ok");

        const auto branch = branchLeaves(profession.id);
        REQUIRE_FALSE(branch.hotbar.empty());
        for (const auto leafId : branch.hotbar)
            CHECK(containsLeaf(player.hotbarLeafIds, leafId));
        for (const auto leafId : branch.command)
            CHECK_FALSE(containsLeaf(player.hotbarLeafIds, leafId));

        for (const auto& sibling : conf::Config::instance().table<conf::ProfessionConfig>())
        {
            if (sibling.id == profession.id || sibling.parentProfessionId != profession.parentProfessionId)
                continue;
            const auto siblingSetup = loadout::defaultSetup(roleId, sibling.id);
            CHECK(validateName(siblingSetup) == "Ok");
            for (const auto leafId : profession::treeLeafIds(
                     *profession::findSkillTree(profession.id, conf::EnumTreeCategory::FirstProfession)))
                CHECK_FALSE(containsLeaf(siblingSetup.hotbarLeafIds, leafId));
        }

        World world;
        const Entity hero = bootWithLoadout(world, player);
        auto& health      = world.ecs().get<HealthComponent>(hero);
        health.mp         = health.maxMp;
        health.ep         = health.maxEp;

        const auto rows = view::hotbarRows(world, hero);
        REQUIRE(rows.size() == player.hotbarLeafIds.size());
        const auto& book = world.ecs().get<SkillBookComponent>(hero);
        for (const auto leafId : branch.hotbar)
        {
            bool inHud  = false;
            bool inBook = false;
            for (const auto& row : rows)
                if (row.leafId == leafId)
                    inHud = true;
            for (const auto& skill : book.skills)
                if (skill.leafId == leafId)
                    inBook = true;
            CHECK(inHud);
            CHECK(inBook);
        }
        for (const auto leafId : branch.command)
        {
            bool found = false;
            for (const auto& candidate : book.commands)
                if (candidate.leafId == leafId)
                    found = true;
            CHECK(found);
            CHECK_FALSE(containsLeaf(player.hotbarLeafIds, leafId));
        }

        const auto representative = branch.hotbar.front();
        size_t slotIndex          = player.hotbarLeafIds.size();
        for (size_t i = 0; i < player.hotbarLeafIds.size(); ++i)
            if (player.hotbarLeafIds[i] == representative)
            {
                slotIndex = i;
                break;
            }
        REQUIRE(slotIndex < player.hotbarLeafIds.size());
        const auto entry      = SkillEntryKey{SkillEntryKind::Hotbar, static_cast<int32_t>(slotIndex + 1)};
        const int32_t skillIx = book.find(entry, 1);
        REQUIRE(skillIx != kNoSkill);
        REQUIRE(skill::rules::queryCastAvailability(world, hero, skillIx, CastSource::PlayerKey) ==
                skill::rules::CastAvailability::Ok);
        world.tick(inputtest::frameWith(world.frame() + 1, inputtest::tapInput(0, hotbarKey(slotIndex))));
        const auto& cast = world.ecs().get<SkillCastComponent>(hero);
        REQUIRE(cast.skill != kNoSkill);
        CHECK(world.ecs().get<SkillBookComponent>(hero).skills[static_cast<size_t>(cast.skill)].leafId ==
              representative);
    }
    CHECK(advancedCount == 6);
}
