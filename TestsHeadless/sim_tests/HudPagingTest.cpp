#include "doctest.h"
#include "mugen/sim/town/TownCommands.h"
#include "../support/ContentVfs.h"
#include "ui/battle/HotbarPaging.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/SkillTables.h"
#include "mugen/sim/World.h"
#include "mugen/sim/view/HudView.h"
#include "mugen/sim/view/WorldView.h"

using gameui::HotbarPager;
using mugen::conf::HotbarSlotId;
using mugen::conf::SkillLeafId;
using mugen::sim::hotbarKey;
using mugen::sim::SkillEntryKey;
using mugen::sim::SkillEntryKind;
using mugen::sim::view::HotbarRow;

namespace
{
auto slot = [](int32_t id) { return static_cast<HotbarSlotId>(id); };

HotbarRow filledRow(int32_t id, int32_t page)
{
    return {slot(id), page, SkillLeafId{100 + id}, 1000 + id, SkillEntryKey{SkillEntryKind::Hotbar, id}};
}

HotbarRow emptyRow(int32_t id, int32_t page)
{
    return {slot(id), page, SkillLeafId::None, -1, std::nullopt};
}

void loadConfig()
{
    REQUIRE(mugen::test::ensureContentVfs());
    auto& config = mugen::conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
}
}  // namespace

TEST_CASE("HudPaging groups rows by config page and maps keys")
{
    std::vector<HotbarRow> rows = {
        filledRow(1, 1),
        filledRow(2, 1),
        filledRow(3, 2),
        emptyRow(4, 2),
        filledRow(5, 2),
        filledRow(6, 3),
    };

    HotbarPager pager;
    pager.reset(rows);

    REQUIRE(pager.pageCount() == 3);
    CHECK(pager.currentPageIndex() == 0);
    CHECK(pager.currentPageNumber() == 1);
    REQUIRE(pager.currentEntries().size() == 2);
    CHECK(pager.currentEntries()[0].hotbarIndex == 0);
    CHECK(pager.currentEntries()[0].key == hotbarKey(0));
    CHECK(pager.currentEntries()[1].hotbarIndex == 1);
    CHECK(pager.currentEntries()[1].key == hotbarKey(1));

    CHECK(pager.switchToNextPage().empty());
    CHECK(pager.currentPageIndex() == 1);
    CHECK(pager.currentPageNumber() == 2);
    REQUIRE(pager.currentEntries().size() == 3);
    CHECK(pager.currentEntries()[0].hotbarIndex == 2);
    CHECK(pager.currentEntries()[0].key == hotbarKey(2));
    CHECK(!pager.currentEntries()[1].row.entry.has_value());
    CHECK(pager.currentEntries()[2].hotbarIndex == 4);
    CHECK(pager.currentEntries()[2].key == hotbarKey(4));

    CHECK(pager.switchToNextPage().empty());
    CHECK(pager.currentPageIndex() == 2);
    CHECK(pager.currentPageNumber() == 3);
    REQUIRE(pager.currentEntries().size() == 1);
    CHECK(pager.currentEntries()[0].hotbarIndex == 5);
    CHECK(pager.currentEntries()[0].key == hotbarKey(5));

    CHECK(pager.switchToNextPage().empty());
    CHECK(pager.currentPageIndex() == 0);
}

TEST_CASE("HudPaging maps all sixteen global keys on one page including empty slots")
{
    std::vector<HotbarRow> rows;
    rows.reserve(mugen::sim::kHotbarKeyCount);
    for (int32_t id = 1; id <= static_cast<int32_t>(mugen::sim::kHotbarKeyCount); ++id)
        rows.push_back((id == 8 || id == 9 || id == 11 || id >= 12) ? emptyRow(id, 1) : filledRow(id, 1));

    HotbarPager pager;
    pager.reset(rows);

    REQUIRE(pager.pageCount() == 1);
    REQUIRE(pager.currentEntries().size() == mugen::sim::kHotbarKeyCount);
    CHECK(static_cast<int32_t>(pager.currentEntries().size()) <= mugen::conf::kHotbarPageNodeCount);
    for (size_t i = 0; i < pager.currentEntries().size(); ++i)
    {
        CHECK(pager.currentEntries()[i].hotbarIndex == i);
        CHECK(pager.currentEntries()[i].key == hotbarKey(i));
        CHECK(pager.currentEntries()[i].row.page == 1);
    }
    CHECK(!pager.currentEntries()[7].row.entry.has_value());
    CHECK(!pager.currentEntries()[8].row.entry.has_value());
    CHECK(pager.currentEntries()[9].row.entry.has_value());
    CHECK(!pager.currentEntries()[10].row.entry.has_value());
    CHECK(!pager.currentEntries()[11].row.entry.has_value());
    for (size_t i = 12; i < mugen::sim::kHotbarKeyCount; ++i)
        CHECK_FALSE(pager.currentEntries()[i].row.entry.has_value());
    CHECK(pager.currentEntries()[15].key == mugen::sim::InputKey::Hotbar16);
    CHECK(pager.switchToNextPage().empty());
    CHECK(pager.currentPageIndex() == 0);
}

TEST_CASE("HudPaging releases held keys when switching an 8+8 page split")
{
    std::vector<HotbarRow> rows;
    rows.reserve(mugen::sim::kHotbarKeyCount);
    for (int32_t id = 1; id <= static_cast<int32_t>(mugen::sim::kHotbarKeyCount); ++id)
    {
        const int32_t page = id <= 8 ? 1 : 2;
        rows.push_back((id == 7 || id == 11) ? emptyRow(id, page) : filledRow(id, page));
    }

    HotbarPager pager;
    pager.reset(rows);

    REQUIRE(pager.pageCount() == 2);
    REQUIRE(pager.currentEntries().size() == 8);
    CHECK(pager.currentEntries()[0].key == hotbarKey(0));
    CHECK(pager.currentEntries()[7].key == hotbarKey(7));
    CHECK(!pager.currentEntries()[6].row.entry.has_value());

    CHECK(pager.setHeld(hotbarKey(0), true));
    CHECK_FALSE(pager.setHeld(hotbarKey(0), true));
    CHECK(pager.setHeld(hotbarKey(7), true));
    CHECK(pager.isHeld(hotbarKey(0)));
    CHECK(pager.isHeld(hotbarKey(7)));

    const auto released = pager.switchToNextPage();
    REQUIRE(released.size() == 2);
    CHECK(released[0] == hotbarKey(0));
    CHECK(released[1] == hotbarKey(7));
    CHECK(pager.currentPageIndex() == 1);
    CHECK(pager.currentPageNumber() == 2);
    REQUIRE(pager.currentEntries().size() == 8);
    CHECK(pager.currentEntries()[0].hotbarIndex == 8);
    CHECK(pager.currentEntries()[0].key == hotbarKey(8));
    CHECK(!pager.currentEntries()[2].row.entry.has_value());
    CHECK_FALSE(pager.isHeld(hotbarKey(0)));
    CHECK_FALSE(pager.isHeld(hotbarKey(7)));

    // 已经因切页释放的键再次松开时不重复触发。
    CHECK_FALSE(pager.setHeld(hotbarKey(0), false));

    // 新页按住后在销毁时统一释放。
    CHECK(pager.setHeld(hotbarKey(15), true));
    const auto destroyed = pager.releaseAllHeld();
    REQUIRE(destroyed.size() == 1);
    CHECK(destroyed[0] == mugen::sim::InputKey::Hotbar16);
    CHECK_FALSE(pager.isHeld(hotbarKey(15)));
}

TEST_CASE("HudPaging single page does not switch or release")
{
    std::vector<HotbarRow> rows = {filledRow(1, 1)};

    HotbarPager pager;
    pager.reset(rows);

    REQUIRE(pager.pageCount() == 1);
    CHECK(pager.setHeld(hotbarKey(0), true));
    CHECK(pager.switchToNextPage().empty());
    CHECK(pager.currentPageIndex() == 0);
    CHECK(pager.isHeld(hotbarKey(0)));
}

TEST_CASE("HudPaging mage default loadout keeps all sixteen slots on one page")
{
    loadConfig();
    mugen::sim::World world;
    mugen::sim::WorldSetup setup;
    setup.seed = 4;
    setup.mode = mugen::sim::WorldMode::Town;
    const int32_t roleId = *mugen::character_class::defaultRoleId(mugen::CharacterClass::kMage);
    mugen::sim::PlayerSetup playerSetup;
    playerSetup.slot         = 0;
    playerSetup.roleId       = roleId;
    playerSetup.level        = 1;
    playerSetup.clickRunMode = mugen::sim::ClickRunMode::Run;
    setup.players.push_back(playerSetup);
    REQUIRE(world.init(setup));
    const mugen::Entity player = mugen::sim::town::spawnTownRole(world, roleId, 1, {}, 1, 0);
    REQUIRE(world.ecs().alive(player));

    const auto rows = mugen::sim::view::hotbarRows(world, player);
    REQUIRE(rows.size() == mugen::sim::kHotbarKeyCount);
    HotbarPager pager;
    pager.reset(rows);
    REQUIRE(pager.pageCount() == 1);
    REQUIRE(pager.currentEntries().size() == mugen::sim::kHotbarKeyCount);
    CHECK(static_cast<int32_t>(pager.currentEntries().size()) <= mugen::conf::kHotbarPageNodeCount);
    for (size_t i = 0; i < rows.size(); ++i)
    {
        CHECK(rows[i].page == 1);
        CHECK(pager.currentEntries()[i].hotbarIndex == i);
        CHECK(pager.currentEntries()[i].key == hotbarKey(i));
        CHECK(pager.currentEntries()[i].row.slotId == static_cast<HotbarSlotId>(static_cast<int32_t>(i) + 1));
    }
    CHECK(pager.currentEntries()[6].row.entry.has_value());
    CHECK(!pager.currentEntries()[7].row.entry.has_value());
    CHECK(!pager.currentEntries()[8].row.entry.has_value());
    CHECK(pager.currentEntries()[9].row.entry.has_value());
    CHECK(!pager.currentEntries()[10].row.entry.has_value());
    CHECK(!pager.currentEntries()[11].row.entry.has_value());
    for (size_t i = 12; i < mugen::sim::kHotbarKeyCount; ++i)
    {
        CHECK(rows[i].leafId == SkillLeafId::None);
        CHECK_FALSE(rows[i].entry.has_value());
        CHECK(rows[i].skillId == -1);
    }
    CHECK(pager.switchToNextPage().empty());
}
