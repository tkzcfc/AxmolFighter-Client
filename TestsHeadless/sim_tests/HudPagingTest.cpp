#include "doctest.h"
#include "ui/battle/HotbarPaging.h"

using gameui::HotbarPager;
using mugen::conf::HotbarSlotId;
using mugen::conf::SkillLeafId;
using mugen::sim::hotbarKey;
using mugen::sim::InputKey;
using mugen::sim::SkillEntryKey;
using mugen::sim::SkillEntryKind;
using mugen::sim::view::HotbarRow;

TEST_CASE("HudPaging groups rows by config page and maps keys")
{
    auto slot = [](int32_t id) { return static_cast<HotbarSlotId>(id); };
    std::vector<HotbarRow> rows = {
        {slot(1), 1, SkillLeafId{101}, 1001, SkillEntryKey{SkillEntryKind::Hotbar, 1}},
        {slot(2), 1, SkillLeafId{102}, 1002, SkillEntryKey{SkillEntryKind::Hotbar, 2}},
        {slot(3), 2, SkillLeafId{103}, 1003, SkillEntryKey{SkillEntryKind::Hotbar, 3}},
        {slot(4), 2, SkillLeafId::None, -1, std::nullopt},
        {slot(5), 2, SkillLeafId{105}, 1005, SkillEntryKey{SkillEntryKind::Hotbar, 5}},
        {slot(6), 3, SkillLeafId{106}, 1006, SkillEntryKey{SkillEntryKind::Hotbar, 6}},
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

TEST_CASE("HudPaging releases held keys when switching pages")
{
    auto slot = [](int32_t id) { return static_cast<HotbarSlotId>(id); };
    std::vector<HotbarRow> rows = {
        {slot(1), 1, SkillLeafId{101}, 1001, SkillEntryKey{SkillEntryKind::Hotbar, 1}},
        {slot(2), 1, SkillLeafId{102}, 1002, SkillEntryKey{SkillEntryKind::Hotbar, 2}},
        {slot(3), 2, SkillLeafId{103}, 1003, SkillEntryKey{SkillEntryKind::Hotbar, 3}},
    };

    HotbarPager pager;
    pager.reset(rows);

    CHECK(pager.setHeld(hotbarKey(0), true));
    CHECK_FALSE(pager.setHeld(hotbarKey(0), true));
    CHECK(pager.setHeld(hotbarKey(1), true));
    CHECK(pager.isHeld(hotbarKey(0)));
    CHECK(pager.isHeld(hotbarKey(1)));

    const auto released = pager.switchToNextPage();
    REQUIRE(released.size() == 2);
    CHECK(released[0] == hotbarKey(0));
    CHECK(released[1] == hotbarKey(1));
    CHECK(pager.currentPageIndex() == 1);
    CHECK_FALSE(pager.isHeld(hotbarKey(0)));
    CHECK_FALSE(pager.isHeld(hotbarKey(1)));

    // 已经因切页释放的键再次松开时不重复触发。
    CHECK_FALSE(pager.setHeld(hotbarKey(0), false));

    // 新页按住后在销毁时统一释放。
    CHECK(pager.setHeld(hotbarKey(2), true));
    const auto destroyed = pager.releaseAllHeld();
    REQUIRE(destroyed.size() == 1);
    CHECK(destroyed[0] == hotbarKey(2));
    CHECK_FALSE(pager.isHeld(hotbarKey(2)));
}

TEST_CASE("HudPaging single page does not switch or release")
{
    std::vector<HotbarRow> rows = {
        {static_cast<HotbarSlotId>(1), 1, SkillLeafId{101}, 1001, SkillEntryKey{SkillEntryKind::Hotbar, 1}},
    };

    HotbarPager pager;
    pager.reset(rows);

    REQUIRE(pager.pageCount() == 1);
    CHECK(pager.setHeld(hotbarKey(0), true));
    CHECK(pager.switchToNextPage().empty());
    CHECK(pager.currentPageIndex() == 0);
    CHECK(pager.isHeld(hotbarKey(0)));
}
