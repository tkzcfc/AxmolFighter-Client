#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/SkillClientConfig.h"

#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/tables/SkillTables.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/role/RoleSpawn.h"
#include "mugen/sim/view/HudView.h"
#include "mugen/sim/view/WorldView.h"
#include "ui/battle/LocalLoadout.h"
#include "ui/widgets/skill/SkillLocalLogic.h"

#include <string>
#include <limits>
#include <unordered_map>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using gameui::skill_local::Inventory;

namespace
{
void loadConfig()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
}

int32_t swordmanClass()
{
    return static_cast<int32_t>(CharacterClass::kSwordman);
}

int32_t rangerClass()
{
    return static_cast<int32_t>(CharacterClass::kRanger);
}

int32_t firstActiveLeaf(const Inventory& inv)
{
    const auto leaves = gameui::skill_local::listLeaves(inv);
    REQUIRE(!leaves.empty());
    return leaves.front().leafId;
}

Entity bootWithPlayer(World& world, const PlayerSetup& player)
{
    loadConfig();
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.seed      = 31;
    setup.mode      = WorldMode::Battle;
    setup.roomId    = 2071501;
    setup.aiEnabled = false;
    setup.players.push_back(player);
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    const Entity hero = view::playerEntity(world, 0);
    REQUIRE(hero.value != 0);
    return hero;
}
}  // namespace

TEST_CASE("SkillLocalLogic seeds learned leaves from the current profession not the base")
{
    loadConfig();
    Inventory base;
    Inventory first;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(base, 1, error));
    REQUIRE(gameui::skill_local::seedProfession(first, 11, error));
    CHECK(base.professionId == 1);
    CHECK(first.professionId == 11);
    const auto baseLeaves  = gameui::skill_local::listLeaves(base);
    const auto firstLeaves = gameui::skill_local::listLeaves(first);
    CHECK(firstLeaves.size() > baseLeaves.size());
    for (const auto& st : baseLeaves)
        CHECK(gameui::skill_local::findLeaf(first, st.leafId) != nullptr);
}

TEST_CASE("SkillLocalLogic switch profession replaces previous learned leaves")
{
    loadConfig();
    Inventory base;
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(base, 1, error));
    REQUIRE(gameui::skill_local::seedProfession(inv, 11, error));
    REQUIRE(inv.professionId == 11);
    REQUIRE(gameui::skill_local::seedProfession(inv, 1, error));
    CHECK(inv.professionId == 1);
    const auto actual   = gameui::skill_local::listLeaves(inv);
    const auto expected = gameui::skill_local::listLeaves(base);
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < actual.size(); ++i)
        CHECK(actual[i].leafId == expected[i].leafId);
}

TEST_CASE("SkillLocalLogic confirmed profession applies complete server slots and rejects unknown leaves")
{
    loadConfig();
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 1, error));
    const int32_t leafId = firstActiveLeaf(inv);
    const auto& slots    = conf::Config::instance().table<conf::HotbarSlotConfig>();
    REQUIRE(!slots.empty());
    const int32_t slotId = static_cast<int32_t>(slots.front().id);

    Inventory overlay;
    REQUIRE(gameui::skill_local::seedProfession(overlay, 1, error));
    REQUIRE(gameui::skill_local::assignSlot(overlay, slots.front().id, leafId));
    const auto serverSlots = gameui::skill_local::snapshotSlots(overlay);
    REQUIRE(serverSlots.size() == slots.size());
    REQUIRE(gameui::skill_local::applyConfirmedProfession(inv, 1, serverSlots, error));
    CHECK(gameui::skill_local::leafInSlot(inv, slots.front().id) == leafId);

    Inventory kept = inv;
    auto bad       = serverSlots;
    for (auto& s : bad)
    {
        if (s.slot == slotId)
            s.leafId = 999999;
    }
    CHECK_FALSE(gameui::skill_local::applyConfirmedProfession(inv, 1, bad, error));
    CHECK(error == "unknown leaf in skill slot");
    CHECK(gameui::skill_local::leafInSlot(inv, slots.front().id) == leafId);
    CHECK(inv.professionId == kept.professionId);
    CHECK(inv.slotToLeaf == kept.slotToLeaf);
}

TEST_CASE("loadForCharacter drops previous custom slots even when profession matches and server slots are empty")
{
    loadConfig();
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 1, error));
    const int32_t leafId = firstActiveLeaf(inv);
    const auto& slots    = conf::Config::instance().table<conf::HotbarSlotConfig>();
    REQUIRE(!slots.empty());
    REQUIRE(gameui::skill_local::assignSlot(inv, slots.front().id, leafId));

    Inventory defaults;
    REQUIRE(gameui::skill_local::seedProfession(defaults, 1, error));
    if (inv.slotToLeaf == defaults.slotToLeaf)
        gameui::skill_local::clearSlot(inv, slots.front().id);
    REQUIRE(inv.slotToLeaf != defaults.slotToLeaf);

    REQUIRE(gameui::skill_local::loadForCharacter(inv, 2002, 1, {}, error));
    CHECK(inv.characterId == 2002);
    CHECK(inv.professionId == 1);
    CHECK(inv.slotToLeaf == defaults.slotToLeaf);
}

TEST_CASE("loadForCharacter failure leaves inventory empty")
{
    loadConfig();
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 1, error));
    CHECK_FALSE(gameui::skill_local::loadForCharacter(inv, 2002, 0, {}, error));
    CHECK(error == "unknown profession");
    CHECK(inv.characterId == 0);
    CHECK(inv.professionId == 0);
    CHECK(inv.leaves.empty());
    CHECK(inv.slotToLeaf.empty());
}

TEST_CASE("applyConfirmedProfession preserves character id")
{
    loadConfig();
    Inventory inv;
    inv.characterId = 2001;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 1, error));
    Inventory target;
    REQUIRE(gameui::skill_local::seedProfession(target, 11, error));
    REQUIRE(gameui::skill_local::applyConfirmedProfession(
        inv, 11, gameui::skill_local::snapshotSlots(target), error));
    CHECK(inv.characterId == 2001);
    CHECK(inv.professionId == 11);
}

TEST_CASE("applyConfirmedProfession rejects empty and partial slots without mutating inventory")
{
    loadConfig();
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 1, error));
    const int32_t leafId = firstActiveLeaf(inv);
    const auto& slots    = conf::Config::instance().table<conf::HotbarSlotConfig>();
    REQUIRE(!slots.empty());
    REQUIRE(gameui::skill_local::assignSlot(inv, slots.front().id, leafId));
    Inventory kept = inv;

    CHECK_FALSE(gameui::skill_local::applyConfirmedProfession(inv, 11, {}, error));
    CHECK(error == "incomplete skill slot coverage");
    CHECK(inv.characterId == kept.characterId);
    CHECK(inv.professionId == kept.professionId);
    CHECK(inv.slotToLeaf == kept.slotToLeaf);
    CHECK(inv.leaves.size() == kept.leaves.size());

    const std::vector<game::model::SkillSlotModel> partial{
        {static_cast<int32_t>(slots.front().id), leafId}};
    CHECK_FALSE(gameui::skill_local::applyConfirmedProfession(inv, 11, partial, error));
    CHECK(error == "incomplete skill slot coverage");
    CHECK(inv.professionId == kept.professionId);
    CHECK(inv.slotToLeaf == kept.slotToLeaf);

    Inventory target;
    REQUIRE(gameui::skill_local::seedProfession(target, 11, error));
    const auto complete = gameui::skill_local::snapshotSlots(target);
    REQUIRE(complete.size() == slots.size());
    REQUIRE(complete.size() >= 2);

    auto duplicate = complete;
    duplicate[1].slot = duplicate[0].slot;
    CHECK_FALSE(gameui::skill_local::applyConfirmedProfession(inv, 11, duplicate, error));
    CHECK(error == "duplicate skill slot");
    CHECK(inv.professionId == kept.professionId);
    CHECK(inv.slotToLeaf == kept.slotToLeaf);

    auto unknownSlot = complete;
    unknownSlot[0].slot = 999999;
    CHECK_FALSE(gameui::skill_local::applyConfirmedProfession(inv, 11, unknownSlot, error));
    CHECK(error == "unknown skill slot");
    CHECK(inv.professionId == kept.professionId);
    CHECK(inv.slotToLeaf == kept.slotToLeaf);

    REQUIRE(gameui::skill_local::applyConfirmedProfession(inv, 11, complete, error));
    CHECK(inv.professionId == 11);
    CHECK(inv.slotToLeaf == target.slotToLeaf);
}

TEST_CASE("applyServerSlots empty keeps current slots and nonempty partial is rejected")
{
    loadConfig();
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 1, error));
    const int32_t leafId = firstActiveLeaf(inv);
    const auto& slots    = conf::Config::instance().table<conf::HotbarSlotConfig>();
    REQUIRE(slots.size() > 1);
    REQUIRE(gameui::skill_local::assignSlot(inv, slots.front().id, leafId));
    Inventory kept = inv;

    REQUIRE(gameui::skill_local::applyServerSlots(inv, {}, error));
    CHECK(inv.slotToLeaf == kept.slotToLeaf);

    const std::vector<game::model::SkillSlotModel> partial{
        {static_cast<int32_t>(slots.front().id), leafId}};
    CHECK_FALSE(gameui::skill_local::applyServerSlots(inv, partial, error));
    CHECK(error == "incomplete skill slot coverage");
    CHECK(inv.slotToLeaf == kept.slotToLeaf);
    CHECK(inv.professionId == kept.professionId);
}

TEST_CASE("loadForCharacter nonempty partial slots leave inventory empty")
{
    loadConfig();
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 1, error));
    const int32_t leafId = firstActiveLeaf(inv);
    const auto& slots    = conf::Config::instance().table<conf::HotbarSlotConfig>();
    REQUIRE(slots.size() > 1);
    const std::vector<game::model::SkillSlotModel> partial{
        {static_cast<int32_t>(slots.front().id), leafId}};
    CHECK_FALSE(gameui::skill_local::loadForCharacter(inv, 2003, 1, partial, error));
    CHECK(error == "incomplete skill slot coverage");
    CHECK(inv.characterId == 0);
    CHECK(inv.professionId == 0);
    CHECK(inv.leaves.empty());
    CHECK(inv.slotToLeaf.empty());
}

TEST_CASE("session dungeon loadout uses current profession and overlay slots")
{
    loadConfig();
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 11, error));
    const int32_t leafId = firstActiveLeaf(inv);
    const auto& slots    = conf::Config::instance().table<conf::HotbarSlotConfig>();
    REQUIRE(!slots.empty());
    REQUIRE(gameui::skill_local::assignSlot(inv, slots.front().id, leafId));

    auto setup = gameui::makeSessionPlayerSetup(swordmanClass(), 11, inv.slotToLeaf, 42);
    REQUIRE(setup);
    CHECK(setup->professionId == conf::ProfessionId{11});
    CHECK(setup->hotbarLeafIds.front() == static_cast<conf::SkillLeafId>(leafId));
    CHECK(setup->level == 42);
}

TEST_CASE("explicit offline start keeps the base default loadout")
{
    loadConfig();
    const auto roleId = character_class::defaultRoleId(CharacterClass::kSwordman);
    REQUIRE(roleId);
    auto setup = gameui::makeExplicitOfflinePlayerSetup(*roleId);
    REQUIRE(setup);
    CHECK(setup->professionId == conf::ProfessionId{1});
    CHECK(setup->level == 1);
    CHECK(setup->hotbarLeafIds ==
          conf::Config::instance().getById<conf::DefaultLoadoutConfig>(conf::ProfessionId{1}).hotbarLeafIds);
}

TEST_CASE("class prewarm overlays session profession only for the local class")
{
    loadConfig();
    std::unordered_map<int32_t, int32_t> sessionSlots;
    const auto& slots = conf::Config::instance().table<conf::HotbarSlotConfig>();
    REQUIRE(!slots.empty());
    sessionSlots[static_cast<int32_t>(slots.front().id)] = 1;

    auto local = gameui::makeClassPlayerSetup(swordmanClass(), swordmanClass(), 11, &sessionSlots);
    REQUIRE(local);
    CHECK(local->professionId == conf::ProfessionId{11});
    CHECK(local->level == 1);

    auto other = gameui::makeClassPlayerSetup(rangerClass(), swordmanClass(), 11, &sessionSlots);
    REQUIRE(other);
    CHECK(other->professionId == profession::baseProfession(CharacterClass::kRanger).id);
    CHECK(other->level == 1);
    CHECK(other->hotbarLeafIds ==
          conf::Config::instance()
              .getById<conf::DefaultLoadoutConfig>(profession::baseProfession(CharacterClass::kRanger).id)
              .hotbarLeafIds);
}

TEST_CASE("session player setup rejects nonpositive saved levels")
{
    loadConfig();
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 11, error));
    CHECK_FALSE(gameui::makeSessionPlayerSetup(swordmanClass(), 11, inv.slotToLeaf, 0));
    CHECK_FALSE(gameui::makeSessionPlayerSetup(swordmanClass(), 11, inv.slotToLeaf, -1));
    auto setup = gameui::makeSessionPlayerSetup(swordmanClass(), 11, inv.slotToLeaf, 42);
    REQUIRE(setup);
    CHECK(setup->professionId == conf::ProfessionId{11});
    CHECK(setup->level == 42);
}

TEST_CASE("saved session level survives world bootstrap into identity and HUD")
{
    loadConfig();
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 11, error));
    const int32_t leafId = firstActiveLeaf(inv);
    const auto& slots    = conf::Config::instance().table<conf::HotbarSlotConfig>();
    REQUIRE(!slots.empty());
    REQUIRE(gameui::skill_local::assignSlot(inv, slots.front().id, leafId));

    auto player = gameui::makeSessionPlayerSetup(swordmanClass(), 11, inv.slotToLeaf, 42);
    REQUIRE(player);
    CHECK(player->professionId == conf::ProfessionId{11});
    CHECK(player->hotbarLeafIds.front() == static_cast<conf::SkillLeafId>(leafId));
    CHECK(player->level == 42);

    const auto* roleDef = conf::Config::instance().find<conf::battle::RoleDef>(player->roleId);
    REQUIRE(roleDef);
    REQUIRE(role::rules::heroLevelSupported(*roleDef, 42));

    World world;
    const Entity hero = bootWithPlayer(world, *player);
    CHECK(world.ecs().get<IdentityComponent>(hero).level == 42);
    const auto hud = view::readPlayerHud(world, hero);
    REQUIRE(hud.valid);
    CHECK(hud.level == 42);
    CHECK(hud.maxHp > Fixed::fromInt(0));
    CHECK(hud.roleId == player->roleId);
    const auto rows = view::hotbarRows(world, hero);
    REQUIRE(!rows.empty());
    CHECK(rows.front().leafId == static_cast<conf::SkillLeafId>(leafId));
}

TEST_CASE("SkillLocalLogic allLeaves includes learned fixed actions and passive leaves at saved levels")
{
    test::ScopedSkillClientConfig config;
    Inventory inv;
    inv.characterId = 2001;
    inv.roleLevel = 80;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 11, error));
    const auto all = gameui::skill_local::allLeaves(inv);
    const auto equipped = gameui::skill_local::listLeaves(inv);
    const auto learned = profession::learnedLeafIds(conf::ProfessionId{11});
    CHECK(all.size() == learned.size());
    CHECK(all.size() > equipped.size());
    bool sawFixed = false;
    bool sawPassive = false;
    for (const auto& leaf : all)
    {
        const auto* found = gameui::skill_local::findLeaf(inv, leaf.leafId);
        REQUIRE(found != nullptr);
        CHECK(found->level == leaf.level);
        CHECK(found->equippable == leaf.equippable);
        const auto& row = conf::Config::instance().getById<conf::SkillLeafConfig>(conf::SkillLeafId{leaf.leafId});
        CHECK(leaf.unlocked);
        CHECK(leaf.level == 1);
        CHECK(leaf.equippable == (row.activation == conf::EnumSkillActivation::Active &&
                                 row.basicAction == conf::EnumBasicAction::None));
        sawFixed |= row.basicAction != conf::EnumBasicAction::None;
        sawPassive |= row.activation == conf::EnumSkillActivation::Passive;
    }
    CHECK(sawFixed);
    CHECK(sawPassive);
    for (const auto& leaf : equipped)
        CHECK(leaf.equippable);

    const auto savedLeaf = equipped.front().leafId;
    REQUIRE(gameui::skill_local::loadForCharacter(inv, 2002, 11, {}, error, {{savedLeaf, 7}}, 50));
    REQUIRE(gameui::skill_local::findLeaf(inv, savedLeaf));
    CHECK(gameui::skill_local::findLeaf(inv, savedLeaf)->level == 7);
    CHECK(inv.roleLevel == 50);
    REQUIRE(gameui::skill_local::seedProfession(inv, 1, error));
    REQUIRE(gameui::skill_local::seedProfession(inv, 11, error));
    CHECK(gameui::skill_local::findLeaf(inv, savedLeaf)->level == 7);
    CHECK(inv.skillLevels.at(savedLeaf) == 7);
    REQUIRE(gameui::skill_local::loadForCharacter(inv, 2003, 11, {}, error));
    CHECK(gameui::skill_local::findLeaf(inv, savedLeaf)->level == 1);
    CHECK(inv.skillLevels.empty());
}

TEST_CASE("SkillLocalLogic upgrade rules use current level times role step and ordinary cap")
{
    conf::SkillLeafConfig row;
    row.unlockRoleLevel = 10;
    row.upgradeLevelStep = 3;
    row.upgradeLevelLimit = 5;
    row.overflowLevelLimit = 100;
    auto state = gameui::skill_local::queryUpgradeState(row, 2, 15);
    CHECK(state.level == 2);
    CHECK(state.maxLevel == 5);
    CHECK(state.requiredRoleLevel == 16);
    CHECK_FALSE(state.canUpgrade);
    CHECK_FALSE(state.reason.empty());
    state = gameui::skill_local::queryUpgradeState(row, 2, 16);
    CHECK(state.canUpgrade);
    CHECK_FALSE(state.pending);
    state = gameui::skill_local::queryUpgradeState(row, 2, 100, true);
    CHECK_FALSE(state.canUpgrade);
    CHECK(state.pending);
    CHECK(state.requiredRoleLevel == 16);
    state = gameui::skill_local::queryUpgradeState(row, 5, 100);
    CHECK_FALSE(state.canUpgrade);
    CHECK(state.maxLevel == 5);
    state = gameui::skill_local::queryUpgradeState(row, 7, 100);
    CHECK_FALSE(state.canUpgrade);
    CHECK(state.level == 7);
    row.upgradeLevelStep = 0;
    state = gameui::skill_local::queryUpgradeState(row, 1, 10);
    CHECK(state.canUpgrade);
    CHECK(state.requiredRoleLevel == 10);
}

TEST_CASE("SkillLocalLogic upgrade rules preserve sentinel values and reject invalid or overflowing requirements")
{
    conf::SkillLeafConfig row;
    row.unlockRoleLevel = 1;
    row.upgradeLevelStep = -1;
    row.upgradeLevelLimit = 1;
    auto state = gameui::skill_local::queryUpgradeState(row, 1, 100);
    CHECK_FALSE(state.canUpgrade);
    CHECK(state.maxLevel == 1);
    row.upgradeLevelLimit = -1;
    state = gameui::skill_local::queryUpgradeState(row, 1, 100);
    CHECK_FALSE(state.canUpgrade);
    CHECK(state.maxLevel == -1);
    row.upgradeLevelLimit = 10;
    CHECK(gameui::skill_local::queryUpgradeState(row, 1, 100).canUpgrade);
    row.upgradeLevelStep = 2;
    row.unlockRoleLevel = -1;
    CHECK(gameui::skill_local::queryUpgradeState(row, 1, 100).canUpgrade);
    row.upgradeLevelStep = -1;
    CHECK(gameui::skill_local::queryUpgradeState(row, 1, 0).canUpgrade);
    row.unlockRoleLevel = std::numeric_limits<int32_t>::min();
    row.upgradeLevelStep = std::numeric_limits<int32_t>::min();
    state = gameui::skill_local::queryUpgradeState(row, 2, 0);
    CHECK(state.canUpgrade);
    CHECK(state.requiredRoleLevel == std::numeric_limits<int32_t>::min());
    row.unlockRoleLevel = 1;
    CHECK_FALSE(gameui::skill_local::queryUpgradeState(row, 0, 100).canUpgrade);
    row.upgradeLevelLimit = std::numeric_limits<int32_t>::max();
    row.upgradeLevelStep = std::numeric_limits<int32_t>::max();
    CHECK_FALSE(gameui::skill_local::queryUpgradeState(row, 2, std::numeric_limits<int32_t>::max()).canUpgrade);
}

TEST_CASE("SkillLocalLogic upgrade query is pure and only matching plus one confirmation changes levels")
{
    test::ScopedSkillClientConfig config;
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::loadForCharacter(inv, 2001, 11, {}, error, {}, 100));
    int32_t leafId = 0;
    for (const auto& leaf : gameui::skill_local::allLeaves(inv))
        if (gameui::skill_local::upgradeState(inv, leaf.leafId, 100).canUpgrade)
        {
            leafId = leaf.leafId;
            break;
        }
    REQUIRE(leafId != 0);
    const auto kept = inv;
    CHECK(gameui::skill_local::upgradeState(inv, leafId, 100).canUpgrade);
    CHECK_FALSE(gameui::skill_local::upgradeState(inv, 999999, 100).canUpgrade);
    CHECK(inv.skillLevels == kept.skillLevels);
    CHECK(inv.slotToLeaf == kept.slotToLeaf);
    CHECK_FALSE(gameui::skill_local::applyConfirmedUpgrade(inv, 2002, 11, leafId, 1, 2, error));
    CHECK_FALSE(gameui::skill_local::applyConfirmedUpgrade(inv, 2001, 1, leafId, 1, 2, error));
    CHECK_FALSE(gameui::skill_local::applyConfirmedUpgrade(inv, 2001, 11, 999999, 1, 2, error));
    CHECK_FALSE(gameui::skill_local::applyConfirmedUpgrade(inv, 2001, 11, leafId, 1, 3, error));
    CHECK_FALSE(gameui::skill_local::applyConfirmedUpgrade(inv, 2001, 11, leafId, 2, 3, error));
    CHECK(inv.skillLevels == kept.skillLevels);
    CHECK(gameui::skill_local::findLeaf(inv, leafId)->level == 1);
    REQUIRE(gameui::skill_local::applyConfirmedUpgrade(inv, 2001, 11, leafId, 1, 2, error));
    CHECK(gameui::skill_local::findLeaf(inv, leafId)->level == 2);
    CHECK(inv.skillLevels.at(leafId) == 2);
    CHECK(inv.slotToLeaf == kept.slotToLeaf);
    CHECK_FALSE(gameui::skill_local::applyConfirmedUpgrade(inv, 2001, 11, leafId, 1, 2, error));
    CHECK(inv.skillLevels.at(leafId) == 2);
    REQUIRE(gameui::skill_local::applyConfirmedProfession(inv, 11, gameui::skill_local::snapshotSlots(inv), error));
    CHECK(gameui::skill_local::findLeaf(inv, leafId)->level == 2);
}

TEST_CASE("SkillLocalLogic assignSlot keeps same slot replaces target and moves without swapping")
{
    test::ScopedSkillClientConfig config;
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 11, error));
    const auto leaves = gameui::skill_local::listLeaves(inv);
    const auto& slots = conf::Config::instance().table<conf::HotbarSlotConfig>();
    REQUIRE(leaves.size() >= 2);
    REQUIRE(slots.size() >= 2);
    inv.slotToLeaf.clear();
    REQUIRE(gameui::skill_local::assignSlot(inv, slots[0].id, leaves[0].leafId));
    const auto same = inv.slotToLeaf;
    REQUIRE(gameui::skill_local::assignSlot(inv, slots[0].id, leaves[0].leafId));
    CHECK(inv.slotToLeaf == same);
    REQUIRE(gameui::skill_local::assignSlot(inv, slots[0].id, leaves[1].leafId));
    CHECK(gameui::skill_local::leafInSlot(inv, slots[0].id) == leaves[1].leafId);
    REQUIRE(gameui::skill_local::assignSlot(inv, slots[1].id, leaves[0].leafId));
    REQUIRE(gameui::skill_local::assignSlot(inv, slots[0].id, leaves[0].leafId));
    CHECK(gameui::skill_local::leafInSlot(inv, slots[0].id) == leaves[0].leafId);
    CHECK(gameui::skill_local::leafInSlot(inv, slots[1].id) == 0);
    CHECK(inv.slotToLeaf.size() == 1);
}

TEST_CASE("SkillLocalLogic assignSlot rejects invalid slots and non-equippable leaves without mutation")
{
    test::ScopedSkillClientConfig config;
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, 11, error));
    const auto leaves = gameui::skill_local::allLeaves(inv);
    const auto& slots = conf::Config::instance().table<conf::HotbarSlotConfig>();
    REQUIRE(!slots.empty());
    const int32_t active = firstActiveLeaf(inv);
    const auto kept = inv.slotToLeaf;
    CHECK_FALSE(gameui::skill_local::assignSlot(inv, conf::HotbarSlotId::None, active));
    CHECK_FALSE(gameui::skill_local::assignSlot(inv, conf::HotbarSlotId{999999}, active));
    CHECK_FALSE(gameui::skill_local::assignSlot(inv, conf::HotbarSlotId{-1}, active));
    for (const int32_t invalid : {-1, 0, 999999})
        CHECK_FALSE(gameui::skill_local::assignSlot(inv, slots.front().id, invalid));
    for (const auto& leaf : leaves)
        if (!leaf.equippable)
        {
            CHECK_FALSE(gameui::skill_local::assignSlot(inv, slots.front().id, leaf.leafId));
            auto saved = gameui::skill_local::snapshotSlots(inv);
            saved.front().leafId = leaf.leafId;
            CHECK_FALSE(gameui::skill_local::applyServerSlots(inv, saved, error));
            CHECK(inv.slotToLeaf == kept);
        }
    CHECK(inv.slotToLeaf == kept);
}

TEST_CASE("SkillLocalLogic all empty snapshot roundtrips distinctly from no saved slots and restores confirmation")
{
    test::ScopedSkillClientConfig config;
    Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::loadForCharacter(inv, 2001, 11, {}, error));
    const auto confirmed = gameui::skill_local::snapshotSlots(inv);
    const auto& slots = conf::Config::instance().table<conf::HotbarSlotConfig>();
    for (const auto& slot : slots)
        gameui::skill_local::clearSlot(inv, slot.id);
    const auto allEmpty = gameui::skill_local::snapshotSlots(inv);
    REQUIRE(allEmpty.size() == slots.size());
    REQUIRE(!allEmpty.empty());
    for (const auto& slot : allEmpty)
        CHECK(slot.leafId == 0);
    Inventory reloaded;
    REQUIRE(gameui::skill_local::loadForCharacter(reloaded, 2001, 11, allEmpty, error));
    CHECK(reloaded.slotToLeaf.empty());
    REQUIRE(gameui::skill_local::applyConfirmedProfession(reloaded, 11, allEmpty, error));
    CHECK(reloaded.slotToLeaf.empty());
    REQUIRE(gameui::skill_local::applyServerSlots(inv, confirmed, error));
    CHECK_FALSE(inv.slotToLeaf.empty());
    REQUIRE(gameui::skill_local::loadForCharacter(reloaded, 2001, 11, {}, error));
    CHECK(reloaded.slotToLeaf == inv.slotToLeaf);
}
