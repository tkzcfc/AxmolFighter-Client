#include "doctest.h"
#include "ui/input/ArtifactLoadoutData.h"

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using namespace gameui;
using mugen::sim::ArtifactSlotSetup;

namespace
{
// 逐字段比较槽位；结构体未生成比较运算符。
bool sameSlot(const ArtifactSlotSetup& a, const ArtifactSlotSetup& b)
{
    return a.armamentId == b.armamentId && a.occupation == b.occupation && a.star == b.star;
}
}  // namespace

TEST_CASE("ArtifactLoadoutData: storage keys for positive ids including beyond 2^53")
{
    constexpr int64_t kBeyondJsSafe = 9007199254740993LL;  // 2^53 + 1
    constexpr int64_t kOther = 123456789012345LL;
    std::string error;
    const auto keyA = artifactSlotsStorageKey(kBeyondJsSafe, error);
    const auto keyB = artifactSlotsStorageKey(kOther, error);
    const auto keyMax = artifactSlotsStorageKey(std::numeric_limits<int64_t>::max(), error);
    REQUIRE(keyA.has_value());
    REQUIRE(keyB.has_value());
    REQUIRE(keyMax.has_value());
    CHECK(*keyA == "input.artifactSlots.9007199254740993");
    CHECK(*keyB == "input.artifactSlots.123456789012345");
    CHECK(*keyMax == "input.artifactSlots.9223372036854775807");
    CHECK(*keyA != *keyB);
    CHECK(*keyA != *keyMax);
    CHECK(error.empty());
}

TEST_CASE("ArtifactLoadoutData: non-positive identity is rejected")
{
    std::string error;
    CHECK_FALSE(artifactSlotsStorageKey(0, error).has_value());
    CHECK(error == "Artifact slots character ID must be positive");
    CHECK_FALSE(artifactSlotsStorageKey(-1, error).has_value());
    CHECK(error == "Artifact slots character ID must be positive");
    CHECK_FALSE(artifactSlotsStorageKey(std::numeric_limits<int64_t>::min(), error).has_value());
    CHECK(error == "Artifact slots character ID must be positive");
}

TEST_CASE("ArtifactLoadoutData: empty text decodes to an empty slot vector")
{
    std::string error;
    const auto slots = decodeArtifactSlotsText("", error);
    REQUIRE(slots.has_value());
    CHECK(slots->empty());
    CHECK(error.empty());
}

TEST_CASE("ArtifactLoadoutData: one occupied slot decodes with matching fields")
{
    std::string error;
    const auto slots = decodeArtifactSlotsText("141002:1:1", error);
    REQUIRE(slots.has_value());
    REQUIRE(slots->size() == 1);
    CHECK((*slots)[0].armamentId == 141002);
    CHECK((*slots)[0].occupation == 1);
    CHECK((*slots)[0].star == 1);
    CHECK(error.empty());
}

TEST_CASE("ArtifactLoadoutData: two occupied slots keep different occupations")
{
    std::string error;
    const auto slots = decodeArtifactSlotsText("141002:1:1,141003:2:2", error);
    REQUIRE(slots.has_value());
    REQUIRE(slots->size() == 2);
    CHECK((*slots)[0].armamentId == 141002);
    CHECK((*slots)[0].occupation == 1);
    CHECK((*slots)[0].star == 1);
    CHECK((*slots)[1].armamentId == 141003);
    CHECK((*slots)[1].occupation == 2);
    CHECK((*slots)[1].star == 2);
    CHECK((*slots)[0].occupation != (*slots)[1].occupation);
    CHECK(error.empty());
}

TEST_CASE("ArtifactLoadoutData: empty slot then occupied slot decodes in order")
{
    std::string error;
    const auto slots = decodeArtifactSlotsText("0:0:0,141003:2:5", error);
    REQUIRE(slots.has_value());
    REQUIRE(slots->size() == 2);
    CHECK((*slots)[0].armamentId == 0);
    CHECK((*slots)[0].occupation == 0);
    CHECK((*slots)[0].star == 0);
    CHECK((*slots)[1].armamentId == 141003);
    CHECK((*slots)[1].occupation == 2);
    CHECK((*slots)[1].star == 5);
    CHECK(error.empty());
}

TEST_CASE("ArtifactLoadoutData: encode round-trips empty one two and mixed slots")
{
    std::string error;
    const auto emptyText = encodeArtifactSlots({}, error);
    REQUIRE(emptyText.has_value());
    CHECK(*emptyText == "");
    CHECK(error.empty());

    const std::vector<ArtifactSlotSetup> one{ArtifactSlotSetup{141002, 1, 1}};
    const auto oneText = encodeArtifactSlots(one, error);
    REQUIRE(oneText.has_value());
    CHECK(*oneText == "141002:1:1");
    CHECK(error.empty());

    const std::vector<ArtifactSlotSetup> two{ArtifactSlotSetup{141002, 1, 1}, ArtifactSlotSetup{141003, 2, 2}};
    const auto twoText = encodeArtifactSlots(two, error);
    REQUIRE(twoText.has_value());
    CHECK(*twoText == "141002:1:1,141003:2:2");
    CHECK(error.empty());

    const std::vector<ArtifactSlotSetup> mixed{ArtifactSlotSetup{0, 0, 0}, ArtifactSlotSetup{141003, 2, 5}};
    const auto mixedText = encodeArtifactSlots(mixed, error);
    REQUIRE(mixedText.has_value());
    CHECK(*mixedText == "0:0:0,141003:2:5");
    CHECK(error.empty());

    // 编码 → 解码必须逐槽还原，且空向量不补成两个空槽。
    const auto emptyBack = decodeArtifactSlotsText(*emptyText, error);
    REQUIRE(emptyBack.has_value());
    CHECK(emptyBack->empty());
    const auto oneBack = decodeArtifactSlotsText(*oneText, error);
    REQUIRE(oneBack.has_value());
    REQUIRE(oneBack->size() == one.size());
    CHECK(sameSlot((*oneBack)[0], one[0]));
    const auto twoBack = decodeArtifactSlotsText(*twoText, error);
    REQUIRE(twoBack.has_value());
    REQUIRE(twoBack->size() == two.size());
    CHECK(sameSlot((*twoBack)[0], two[0]));
    CHECK(sameSlot((*twoBack)[1], two[1]));
    const auto mixedBack = decodeArtifactSlotsText(*mixedText, error);
    REQUIRE(mixedBack.has_value());
    REQUIRE(mixedBack->size() == mixed.size());
    CHECK(sameSlot((*mixedBack)[0], mixed[0]));
    CHECK(sameSlot((*mixedBack)[1], mixed[1]));
}

TEST_CASE("ArtifactLoadoutData: invalid stored text is rejected and not rewritten")
{
    for (const std::string_view text :
         {" ", " 141002:1:1", "141002 :1:1", "141002: 1:1", "141002:1: 1", "141002:1:1 ", "00:1:1", "+1:1:1",
          "141002:0:1", "141002:1:0", "141002:5:1", "141002:1:26", "0:1:0", "141002:1", "141002:1:1:2",
          "141002:1:1,", ",141002:1:1", "141002:1:1,,141003:2:2", "141002:1:1,141003:2:2,", "1.0:1:1", "0x1:1:1",
          "-141002:1:1", "141002:-1:1", "-0:0:0", "0:-0:0", "0:0:-0", "-0:-0:-0", "-0:1:1"})
    {
        std::string error;
        CAPTURE(text);
        CHECK_FALSE(decodeArtifactSlotsText(text, error).has_value());
        CHECK(error == "Invalid artifact slots storage text");
    }
}

TEST_CASE("ArtifactLoadoutData: three slots are rejected with a size-specific error")
{
    std::string error;
    CHECK_FALSE(decodeArtifactSlotsText("1:1:1,2:2:2,3:3:3", error).has_value());
    CHECK(error == "Artifact slots text has more than two slots");
}

TEST_CASE("ArtifactLoadoutData: two occupied slots of the same occupation are rejected")
{
    std::string error;
    CHECK_FALSE(decodeArtifactSlotsText("141002:1:1,141003:1:2", error).has_value());
    CHECK(error == "Artifact slots equip two slots of the same occupation");
    CHECK_FALSE(decodeArtifactSlotsText("141002:4:25,141003:4:25", error).has_value());
    CHECK(error == "Artifact slots equip two slots of the same occupation");
}

TEST_CASE("ArtifactLoadoutData: encode rejects illegal shapes")
{
    std::string error;
    // 超过两个槽位。
    const std::vector<ArtifactSlotSetup> three{ArtifactSlotSetup{1, 1, 1}, ArtifactSlotSetup{2, 2, 2},
                                               ArtifactSlotSetup{3, 3, 3}};
    CHECK_FALSE(encodeArtifactSlots(three, error).has_value());
    CHECK(error == "Invalid artifact slots");

    // 两个占用槽职业重复。
    const std::vector<ArtifactSlotSetup> duplicateOccupation{ArtifactSlotSetup{141002, 1, 1},
                                                             ArtifactSlotSetup{141003, 1, 2}};
    CHECK_FALSE(encodeArtifactSlots(duplicateOccupation, error).has_value());
    CHECK(error == "Invalid artifact slots");

    // 空槽带非零职业或星级。
    const std::vector<ArtifactSlotSetup> emptyShape{ArtifactSlotSetup{0, 1, 0}};
    CHECK_FALSE(encodeArtifactSlots(emptyShape, error).has_value());
    CHECK(error == "Invalid artifact slots");
    const std::vector<ArtifactSlotSetup> emptyShapeStar{ArtifactSlotSetup{0, 0, 2}};
    CHECK_FALSE(encodeArtifactSlots(emptyShapeStar, error).has_value());
    CHECK(error == "Invalid artifact slots");

    // 占用槽区间越界（职业 0/5、星级 0/26、负武装）。
    for (const std::vector<ArtifactSlotSetup>& slots :
         {std::vector<ArtifactSlotSetup>{ArtifactSlotSetup{141002, 0, 1}},
          std::vector<ArtifactSlotSetup>{ArtifactSlotSetup{141002, 5, 1}},
          std::vector<ArtifactSlotSetup>{ArtifactSlotSetup{141002, 1, 0}},
          std::vector<ArtifactSlotSetup>{ArtifactSlotSetup{141002, 1, 26}},
          std::vector<ArtifactSlotSetup>{ArtifactSlotSetup{-141002, 1, 1}}})
    {
        CAPTURE(slots.front().armamentId);
        CHECK_FALSE(encodeArtifactSlots(slots, error).has_value());
        CHECK(error == "Invalid artifact slots");
    }
}
