#include "doctest.h"
#include "ui/town/TownCrowdSelection.h"

#include <algorithm>
#include <vector>

using namespace gameui;

namespace
{
constexpr TownCrowdViewport kViewport{-1000.0f, -500.0f, 1000.0f, 500.0f};
constexpr TownCrowdPoint kFocus{0.0f, 0.0f};

std::vector<TownCrowdCandidate> crowd(size_t count, float firstDistance = 100.0f, float spacing = 10.0f)
{
    std::vector<TownCrowdCandidate> candidates;
    for (size_t index = 0; index < count; ++index)
        candidates.push_back({static_cast<int64_t>(index + 1),
                              {firstDistance + static_cast<float>(index) * spacing, 0.0f}, false});
    return candidates;
}

TownCrowdPresentation player(const std::vector<TownCrowdPresentation>& result, int64_t playerId)
{
    const auto found = std::find_if(result.begin(), result.end(),
                                    [playerId](const auto& entry) { return entry.playerId == playerId; });
    REQUIRE(found != result.end());
    return *found;
}

void checkBudgets(const std::vector<TownCrowdPresentation>& result, TownCrowdQuality quality, bool expectFull = true)
{
    const auto budgets = townCrowdBudgets(quality);
    size_t visible = 0;
    size_t full = 0;
    size_t decorations = 0;
    for (const auto& entry : result)
    {
        visible += entry.visible;
        full += entry.fullAnimation;
        decorations += entry.decorations;
        CHECK_FALSE((entry.fullAnimation && !entry.visible));
        CHECK_FALSE((entry.decorations && !entry.fullAnimation));
    }
    CHECK(visible <= budgets.visible);
    CHECK(full <= budgets.fullAnimation);
    CHECK(decorations <= budgets.decorations);
    if (expectFull)
    {
        CHECK(visible == budgets.visible);
        CHECK(full == budgets.fullAnimation);
        CHECK(decorations == budgets.decorations);
    }
}

std::vector<int64_t> visibleIds(const std::vector<TownCrowdPresentation>& result)
{
    std::vector<int64_t> ids;
    for (const auto& entry : result)
    {
        if (entry.visible)
            ids.push_back(entry.playerId);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}
}  // namespace

TEST_CASE("TownCrowdSelection: approved preset caps are 6 2 0, 12 4 2 and 20 8 4")
{
    const auto low = townCrowdBudgets(TownCrowdQuality::Low);
    CHECK(low.visible == 6);
    CHECK(low.fullAnimation == 2);
    CHECK(low.decorations == 0);
    const auto normal = townCrowdBudgets(TownCrowdQuality::Default);
    CHECK(normal.visible == 12);
    CHECK(normal.fullAnimation == 4);
    CHECK(normal.decorations == 2);
    const auto high = townCrowdBudgets(TownCrowdQuality::High);
    CHECK(high.visible == 20);
    CHECK(high.fullAnimation == 8);
    CHECK(high.decorations == 4);
}

TEST_CASE("TownCrowdSelection: low default and high enforce all three budgets")
{
    for (const auto quality : {TownCrowdQuality::Low, TownCrowdQuality::Default, TownCrowdQuality::High})
    {
        CAPTURE(static_cast<int>(quality));
        TownCrowdSelection selection;
        selection.setQuality(quality);
        const auto candidates = crowd(64);
        const auto result = selection.update(0, kViewport, kFocus, candidates);
        REQUIRE(result.size() == candidates.size());
        checkBudgets(result, quality);
        const auto budgets = townCrowdBudgets(quality);
        for (size_t index = 0; index < candidates.size(); ++index)
        {
            const auto entry = player(result, static_cast<int64_t>(index + 1));
            CHECK(entry.visible == (index < budgets.visible));
            CHECK(entry.fullAnimation == (index < budgets.fullAnimation));
            CHECK(entry.decorations == (index < budgets.decorations));
        }
    }
}

TEST_CASE("TownCrowdSelection: quality changes enforce new caps before the next ordinary reevaluation")
{
    TownCrowdSelection selection;
    const auto candidates = crowd(40);
    selection.setQuality(TownCrowdQuality::High);
    checkBudgets(selection.update(0, kViewport, kFocus, candidates), TownCrowdQuality::High);
    selection.setQuality(TownCrowdQuality::Low);
    checkBudgets(selection.update(1, kViewport, kFocus, candidates), TownCrowdQuality::Low);
    selection.setQuality(TownCrowdQuality::Default);
    checkBudgets(selection.update(2, kViewport, kFocus, candidates), TownCrowdQuality::Default);
}

TEST_CASE("TownCrowdSelection: selected and interacting players immediately displace ordinary players")
{
    TownCrowdSelection selection;
    auto candidates = crowd(40);
    const auto before = selection.update(0, kViewport, kFocus, candidates);
    CHECK_FALSE(player(before, 39).visible);
    CHECK_FALSE(player(before, 40).visible);
    candidates[38].important = true;
    candidates[39].important = true;
    const auto after = selection.update(1, kViewport, kFocus, candidates);
    checkBudgets(after, TownCrowdQuality::Default);
    for (const int64_t playerId : {39, 40})
    {
        const auto entry = player(after, playerId);
        CHECK(entry.visible);
        CHECK(entry.fullAnimation);
        CHECK(entry.decorations);
    }
    CHECK_FALSE(player(after, 12).visible);
    CHECK_FALSE(player(after, 11).visible);
}

TEST_CASE("TownCrowdSelection: even an excess of important players cannot exceed a budget")
{
    for (const auto quality : {TownCrowdQuality::Low, TownCrowdQuality::Default, TownCrowdQuality::High})
    {
        TownCrowdSelection selection;
        selection.setQuality(quality);
        auto candidates = crowd(64);
        for (auto& candidate : candidates)
            candidate.important = true;
        checkBudgets(selection.update(0, kViewport, kFocus, candidates), quality);
    }
}

TEST_CASE("TownCrowdSelection: ordinary candidates wait 200ms even when significantly closer")
{
    TownCrowdSelection selection;
    auto candidates = crowd(12, 200.0f);
    selection.update(0, kViewport, kFocus, candidates);
    candidates.push_back({13, {0.0f, 0.0f}, false});
    CHECK_FALSE(player(selection.update(199, kViewport, kFocus, candidates), 13).visible);
    const auto after = selection.update(200, kViewport, kFocus, candidates);
    checkBudgets(after, TownCrowdQuality::Default);
    CHECK(player(after, 13).decorations);
    CHECK_FALSE(player(after, 12).visible);
}

TEST_CASE("TownCrowdSelection: minor distance changes respect a 2.5 second residence")
{
    TownCrowdSelection selection;
    selection.setQuality(TownCrowdQuality::Low);
    auto candidates = crowd(7);
    selection.update(0, kViewport, kFocus, candidates);
    candidates[6].position.x = 149.0f;
    for (const uint64_t nowMs : {200, 1000, 2400, 2499})
    {
        const auto result = selection.update(nowMs, kViewport, kFocus, candidates);
        CHECK(player(result, 6).visible);
        CHECK_FALSE(player(result, 7).visible);
    }
    const auto after = selection.update(2600, kViewport, kFocus, candidates);
    CHECK(player(after, 7).visible);
    CHECK_FALSE(player(after, 6).visible);
}

TEST_CASE("TownCrowdSelection: a significantly closer neighbor can replace a resident early")
{
    TownCrowdSelection selection;
    selection.setQuality(TownCrowdQuality::Low);
    auto candidates = crowd(7, 300.0f);
    selection.update(0, kViewport, kFocus, candidates);
    candidates[6].position.x = 10.0f;
    const auto result = selection.update(200, kViewport, kFocus, candidates);
    checkBudgets(result, TownCrowdQuality::Low);
    CHECK(player(result, 7).fullAnimation);
    CHECK_FALSE(player(result, 6).visible);
}

TEST_CASE("TownCrowdSelection: early replacement needs both relative and absolute distance improvement")
{
    TownCrowdSelection selection;
    selection.setQuality(TownCrowdQuality::Low);
    std::vector<TownCrowdCandidate> candidates;
    float challengerDistance = 0.0f;
    SUBCASE("large relative improvement over nearby residents still keeps the residence")
    {
        candidates = crowd(7, 10.0f);
        challengerDistance = 0.0f;
    }
    SUBCASE("a large absolute improvement that is proportionally small still keeps the residence")
    {
        candidates = crowd(7, 700.0f);
        challengerDistance = 660.0f;
    }
    selection.update(0, kViewport, kFocus, candidates);
    candidates[6].position.x = challengerDistance;
    const auto result = selection.update(200, kViewport, kFocus, candidates);
    CHECK_FALSE(player(result, 7).visible);
    CHECK(player(result, 6).visible);
}

TEST_CASE("TownCrowdSelection: normal animation and decoration slots have their own residence")
{
    TownCrowdSelection selection;
    auto candidates = crowd(6);
    selection.update(0, kViewport, kFocus, candidates);
    candidates[2].position.x = 109.0f;
    candidates[4].position.x = 129.0f;
    const auto stable = selection.update(200, kViewport, kFocus, candidates);
    CHECK(player(stable, 2).decorations);
    CHECK_FALSE(player(stable, 3).decorations);
    CHECK(player(stable, 4).fullAnimation);
    CHECK_FALSE(player(stable, 5).fullAnimation);
    const auto after = selection.update(2600, kViewport, kFocus, candidates);
    CHECK_FALSE(player(after, 2).decorations);
    CHECK(player(after, 3).decorations);
    CHECK_FALSE(player(after, 4).fullAnimation);
    CHECK(player(after, 5).fullAnimation);
    checkBudgets(after, TownCrowdQuality::Default, false);
}

TEST_CASE("TownCrowdSelection: visible movers get Full at reevaluation and retain same priority hysteresis")
{
    TownCrowdSelection selection;
    auto candidates = crowd(20);
    for (size_t index = 0; index < 3; ++index)
        candidates[index].moving = true;
    const auto before = selection.update(0, kViewport, kFocus, candidates);
    REQUIRE(player(before, 10).visible);
    CHECK_FALSE(player(before, 10).fullAnimation);
    candidates[9].moving = true;
    candidates[19].moving = true;
    CHECK_FALSE(player(selection.update(199, kViewport, kFocus, candidates), 10).fullAnimation);
    const auto moving = selection.update(200, kViewport, kFocus, candidates);
    checkBudgets(moving, TownCrowdQuality::Default);
    CHECK(visibleIds(moving) == visibleIds(before));
    CHECK(player(moving, 10).fullAnimation);
    CHECK_FALSE(player(moving, 4).fullAnimation);
    CHECK_FALSE(player(moving, 20).visible);
    CHECK(player(moving, 1).decorations);
    CHECK(player(moving, 2).decorations);

    candidates[10].moving = true;
    candidates[10].position.x = 189.0f;
    const auto stable = selection.update(400, kViewport, kFocus, candidates);
    CHECK(player(stable, 10).fullAnimation);
    CHECK_FALSE(player(stable, 11).fullAnimation);
    candidates[10].position.x = 0.0f;
    const auto closer = selection.update(600, kViewport, kFocus, candidates);
    CHECK(player(closer, 11).fullAnimation);
    CHECK_FALSE(player(closer, 10).fullAnimation);
    checkBudgets(closer, TownCrowdQuality::Default);
}

TEST_CASE("TownCrowdSelection: important stationary players immediately outrank ordinary movers")
{
    TownCrowdSelection selection;
    auto candidates = crowd(20);
    for (auto& candidate : candidates)
        candidate.moving = true;
    const auto before = selection.update(0, kViewport, kFocus, candidates);
    REQUIRE(player(before, 4).fullAnimation);
    CHECK_FALSE(player(before, 20).visible);
    candidates[19].important = true;
    candidates[19].moving = false;
    const auto important = selection.update(1, kViewport, kFocus, candidates);
    CHECK(player(important, 20).fullAnimation);
    CHECK(player(important, 20).decorations);
    CHECK_FALSE(player(important, 4).fullAnimation);
    checkBudgets(important, TownCrowdQuality::Default);
    CHECK(player(selection.update(200, kViewport, kFocus, candidates), 20).fullAnimation);
}

TEST_CASE("TownCrowdSelection: alternating movement preserves all budgets and the visible roster in every preset")
{
    for (const auto quality : {TownCrowdQuality::Low, TownCrowdQuality::Default, TownCrowdQuality::High})
    {
        TownCrowdSelection selection;
        selection.setQuality(quality);
        auto candidates = crowd(40);
        candidates.back().important = true;
        const auto visible = visibleIds(selection.update(0, kViewport, kFocus, candidates));
        for (uint64_t round = 1; round <= 6; ++round)
        {
            for (size_t index = 0; index < candidates.size(); ++index)
                candidates[index].moving = (index + round) % 2 == 0;
            for (const auto nowMs : {round * 200 - 1, round * 200})
            {
                const auto result = selection.update(nowMs, kViewport, kFocus, candidates);
                checkBudgets(result, quality);
                CHECK(visibleIds(result) == visible);
                CHECK(player(result, 40).fullAnimation);
            }
        }
    }
}

TEST_CASE("TownCrowdSelection: offscreen residents and important players hide immediately and remember their slots")
{
    TownCrowdSelection selection;
    auto candidates = crowd(1);
    candidates[0].important = true;
    CHECK(player(selection.update(0, kViewport, kFocus, candidates), 1).decorations);
    candidates[0].position.x = 4000.0f;
    const auto hidden = player(selection.update(1, kViewport, kFocus, candidates), 1);
    CHECK_FALSE(hidden.visible);
    CHECK_FALSE(hidden.fullAnimation);
    CHECK_FALSE(hidden.decorations);
    candidates[0].important = false;
    candidates[0].position.x = 100.0f;
    CHECK(player(selection.update(2, kViewport, kFocus, candidates), 1).decorations);
}

TEST_CASE("TownCrowdSelection: a returning remembered resident never overflows occupied slots")
{
    TownCrowdSelection selection;
    auto candidates = crowd(40);
    selection.update(0, kViewport, kFocus, candidates);
    candidates[0].position.x = 4000.0f;
    const auto away = selection.update(200, kViewport, kFocus, candidates);
    checkBudgets(away, TownCrowdQuality::Default);
    CHECK(player(away, 13).visible);
    candidates[0].position.x = 100.0f;
    const auto returned = selection.update(201, kViewport, kFocus, candidates);
    checkBudgets(returned, TownCrowdQuality::Default);
    CHECK(player(returned, 1).decorations);
    CHECK_FALSE(player(returned, 13).visible);
}

TEST_CASE("TownCrowdSelection: conservative role bounds and separate entry exit margins prevent edge flicker")
{
    TownCrowdSelection selection;
    const TownCrowdViewport viewport{0.0f, 0.0f, 1000.0f, 500.0f};
    std::vector<TownCrowdCandidate> candidates{{1, {1144.0f, 0.0f}, false}};
    CHECK(player(selection.update(0, viewport, kFocus, candidates), 1).visible);
    candidates[0].position.x = 1200.0f;
    candidates.push_back({2, {1200.0f, 0.0f}, true});
    auto result = selection.update(1, viewport, kFocus, candidates);
    CHECK(player(result, 1).visible);
    CHECK_FALSE(player(result, 2).visible);
    candidates[0].position.x = 1225.0f;
    CHECK_FALSE(player(selection.update(2, viewport, kFocus, candidates), 1).visible);
    candidates[0].position.x = 1200.0f;
    CHECK_FALSE(player(selection.update(3, viewport, kFocus, candidates), 1).visible);
    candidates[0].position.x = 1144.0f;
    CHECK(player(selection.update(4, viewport, kFocus, candidates), 1).visible);
}

TEST_CASE("TownCrowdSelection: vertical culling uses the projected foot and the character height")
{
    TownCrowdSelection selection;
    const TownCrowdViewport viewport{0.0f, 0.0f, 1000.0f, 500.0f};
    const std::vector<TownCrowdCandidate> candidates{
        {1, {100.0f, -250.0f}, false}, {2, {100.0f, -300.0f}, true},
        {3, {100.0f, 572.0f}, false}, {4, {100.0f, 573.0f}, true}};
    const auto result = selection.update(0, viewport, kFocus, candidates);
    CHECK(player(result, 1).visible);
    CHECK_FALSE(player(result, 2).visible);
    CHECK(player(result, 3).visible);
    CHECK_FALSE(player(result, 4).visible);
    const auto emptyViewport = selection.update(1, {0.0f, 0.0f, 0.0f, 0.0f}, kFocus, candidates);
    CHECK(visibleIds(emptyViewport).empty());
}

TEST_CASE("TownCrowdSelection: leaving and explicit removal clear residence without waiting for reevaluation")
{
    TownCrowdSelection selection;
    auto candidates = crowd(1);
    CHECK(player(selection.update(0, kViewport, kFocus, candidates), 1).visible);
    CHECK(selection.trackedPlayerCount() == 1);
    CHECK(selection.update(1, kViewport, kFocus, {}).empty());
    CHECK(selection.trackedPlayerCount() == 0);
    CHECK_FALSE(player(selection.update(2, kViewport, kFocus, candidates), 1).visible);
    CHECK(player(selection.update(200, kViewport, kFocus, candidates), 1).visible);
    selection.forget(1);
    CHECK(selection.trackedPlayerCount() == 0);
    CHECK_FALSE(player(selection.update(201, kViewport, kFocus, candidates), 1).visible);
    selection.clear();
    CHECK(selection.trackedPlayerCount() == 0);
    CHECK(player(selection.update(202, kViewport, kFocus, candidates), 1).visible);
}

TEST_CASE("TownCrowdSelection: equal distance ties are deterministic across input order")
{
    auto candidates = crowd(40, 100.0f, 0.0f);
    TownCrowdSelection first;
    TownCrowdSelection second;
    const auto forward = first.update(0, kViewport, kFocus, candidates);
    std::reverse(candidates.begin(), candidates.end());
    const auto reverse = second.update(0, kViewport, kFocus, candidates);
    CHECK(visibleIds(forward) == visibleIds(reverse));
    for (int64_t playerId = 1; playerId <= 40; ++playerId)
    {
        CHECK(player(forward, playerId).fullAnimation == player(reverse, playerId).fullAnimation);
        CHECK(player(forward, playerId).decorations == player(reverse, playerId).decorations);
    }
}
