#include "doctest.h"
#include "../support/ContentVfs.h"

#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "ui/battle/LocalLoadout.h"
#include "ui/widgets/skill/SkillLocalLogic.h"

#include <string>
#include <unordered_map>
#include <vector>

using namespace mugen;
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

    auto setup = gameui::makeSessionPlayerSetup(swordmanClass(), 11, inv.slotToLeaf);
    REQUIRE(setup);
    CHECK(setup->professionId == conf::ProfessionId{11});
    CHECK(setup->hotbarLeafIds.front() == static_cast<conf::SkillLeafId>(leafId));
}

TEST_CASE("explicit offline start keeps the base default loadout")
{
    loadConfig();
    const auto roleId = character_class::defaultRoleId(CharacterClass::kSwordman);
    REQUIRE(roleId);
    auto setup = gameui::makeExplicitOfflinePlayerSetup(*roleId);
    REQUIRE(setup);
    CHECK(setup->professionId == conf::ProfessionId{1});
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

    auto other = gameui::makeClassPlayerSetup(rangerClass(), swordmanClass(), 11, &sessionSlots);
    REQUIRE(other);
    CHECK(other->professionId == profession::baseProfession(CharacterClass::kRanger).id);
    CHECK(other->hotbarLeafIds ==
          conf::Config::instance()
              .getById<conf::DefaultLoadoutConfig>(profession::baseProfession(CharacterClass::kRanger).id)
              .hotbarLeafIds);
}
