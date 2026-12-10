#include "doctest.h"
#include "ui/input/ClickRunModeData.h"

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

using namespace gameui;
using mugen::sim::ClickRunMode;

TEST_CASE("ClickRunModeData: canonical 0 1 2 decode to Run/WalkThenRun/Run")
{
    std::string error;
    const auto zero = decodeClickRunModeText("0", error);
    REQUIRE(zero.has_value());
    CHECK(*zero == ClickRunMode::Run);
    CHECK(error.empty());

    const auto walk = decodeClickRunModeText("1", error);
    REQUIRE(walk.has_value());
    CHECK(*walk == ClickRunMode::WalkThenRun);
    CHECK(error.empty());

    const auto two = decodeClickRunModeText("2", error);
    REQUIRE(two.has_value());
    CHECK(*two == ClickRunMode::Run);
    CHECK(error.empty());
}

TEST_CASE("ClickRunModeData: invalid stored text is rejected and not rewritten")
{
    for (const std::string_view text : {"", " ", "00", "01", "+0", "-1", "3", "2.0", "10", "255", "Run",
                                        "0\n", "1 ", " 1", "0x1"})
    {
        std::string error;
        CHECK_FALSE(decodeClickRunModeText(text, error).has_value());
        CHECK(error == "Invalid click run mode storage text");
    }
}

TEST_CASE("ClickRunModeData: non-positive identity is rejected")
{
    std::string error;
    CHECK_FALSE(clickRunModeStorageKey(0, error).has_value());
    CHECK(error == "Click run mode character ID must be positive");
    CHECK_FALSE(clickRunModeStorageKey(-1, error).has_value());
    CHECK(error == "Click run mode character ID must be positive");
    CHECK_FALSE(clickRunModeStorageKey(std::numeric_limits<int64_t>::min(), error).has_value());
    CHECK(error == "Click run mode character ID must be positive");
}

TEST_CASE("ClickRunModeData: encode emits canonical 0 1 and rejects other codes")
{
    std::string error;
    const auto run = encodeClickRunMode(ClickRunMode::Run, error);
    REQUIRE(run.has_value());
    CHECK(*run == "0");
    CHECK(error.empty());

    const auto walk = encodeClickRunMode(ClickRunMode::WalkThenRun, error);
    REQUIRE(walk.has_value());
    CHECK(*walk == "1");
    CHECK(error.empty());

    CHECK_FALSE(encodeClickRunMode(static_cast<ClickRunMode>(2), error).has_value());
    CHECK(error == "Invalid click run mode");
    CHECK_FALSE(encodeClickRunMode(static_cast<ClickRunMode>(255), error).has_value());
    CHECK(error == "Invalid click run mode");
}

TEST_CASE("ClickRunModeData: distinct keys for real-shape ids including beyond 2^53")
{
    constexpr int64_t kBeyondJsSafe = 9007199254740993LL;  // 2^53 + 1
    constexpr int64_t kOther        = 123456789012345LL;
    std::string error;
    const auto keyA = clickRunModeStorageKey(kBeyondJsSafe, error);
    const auto keyB = clickRunModeStorageKey(kOther, error);
    const auto keyMax = clickRunModeStorageKey(std::numeric_limits<int64_t>::max(), error);
    REQUIRE(keyA.has_value());
    REQUIRE(keyB.has_value());
    REQUIRE(keyMax.has_value());
    CHECK(*keyA == "input.clickRunMode.9007199254740993");
    CHECK(*keyB == "input.clickRunMode.123456789012345");
    CHECK(*keyMax == "input.clickRunMode.9223372036854775807");
    CHECK(*keyA != *keyB);
    CHECK(*keyA != *keyMax);
}
