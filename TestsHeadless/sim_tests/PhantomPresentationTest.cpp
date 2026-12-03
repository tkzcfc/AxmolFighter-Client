#include "doctest.h"
#include "mugen/avatar/PhantomPlayback.h"

using namespace mugen;
using mugen::sim::VisualRoleActivity;

TEST_CASE("phantom presentation emits at the configured interval boundary")
{
    PhantomPlayback playback;
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 0.0, 500, true));
    CHECK(playback.followAnimation() == PhantomFollowAnimation::Hidden);
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, -100.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 499.5, 500, true));
    CHECK(playback.advance(VisualRoleActivity::Moving, 0.5, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 499.0, 500, true));
    CHECK(playback.advance(VisualRoleActivity::Moving, 1.0, 500, true));
    playback.reset();
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 0.0, 1250, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 1249.0, 1250, true));
    CHECK(playback.advance(VisualRoleActivity::Moving, 1.0, 1250, true));
}

TEST_CASE("phantom presentation long frames emit once and discard the remainder")
{
    PhantomPlayback playback;
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 0.0, 500, true));
    CHECK(playback.advance(VisualRoleActivity::Moving, 2749.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 0.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 499.0, 500, true));
    CHECK(playback.advance(VisualRoleActivity::Moving, 1.0, 500, true));
}

TEST_CASE("phantom presentation entering and reentering moving starts a fresh clock")
{
    PhantomPlayback playback;
    CHECK_FALSE(playback.advance(VisualRoleActivity::Idle, 5000.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 5000.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 499.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Idle, 10.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 5000.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 499.0, 500, true));
    CHECK(playback.advance(VisualRoleActivity::Moving, 1.0, 500, true));
}

TEST_CASE("phantom presentation other activity hides follow and stops emission")
{
    PhantomPlayback playback;
    CHECK(sim::VisualEntityView{}.roleActivity == VisualRoleActivity::Other);
    CHECK_FALSE(playback.advance(VisualRoleActivity::Idle, 0.0, 500, true));
    CHECK(playback.followAnimation() == PhantomFollowAnimation::Idle);
    CHECK_FALSE(playback.advance(VisualRoleActivity::Other, 10000.0, 500, true));
    CHECK(playback.followAnimation() == PhantomFollowAnimation::Hidden);
    CHECK_FALSE(playback.advance(VisualRoleActivity::Other, 10000.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Idle, 0.0, 500, true));
    CHECK(playback.followAnimation() == PhantomFollowAnimation::Idle);
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 0.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 499.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Other, 0.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 0.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 499.0, 500, true));
    CHECK(playback.advance(VisualRoleActivity::Moving, 1.0, 500, true));
}

TEST_CASE("phantom presentation moving to idle plays fade once before looping idle")
{
    PhantomPlayback playback;
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 0.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Idle, 0.0, 500, true));
    CHECK(playback.followAnimation() == PhantomFollowAnimation::Fade);
    CHECK_FALSE(playback.advance(VisualRoleActivity::Idle, 10000.0, 500, true));
    CHECK(playback.followAnimation() == PhantomFollowAnimation::Fade);
    playback.completeFade();
    CHECK(playback.followAnimation() == PhantomFollowAnimation::Idle);
    CHECK_FALSE(playback.advance(VisualRoleActivity::Idle, 10000.0, 500, true));
    CHECK(playback.followAnimation() == PhantomFollowAnimation::Idle);
}

TEST_CASE("phantom presentation interrupted fades cannot reveal a hidden follow")
{
    for (const auto activity : {VisualRoleActivity::Moving, VisualRoleActivity::Other})
    {
        PhantomPlayback playback;
        playback.advance(VisualRoleActivity::Moving, 0.0, 500, true);
        playback.advance(VisualRoleActivity::Idle, 0.0, 500, true);
        REQUIRE(playback.followAnimation() == PhantomFollowAnimation::Fade);
        CHECK_FALSE(playback.advance(activity, 0.0, 500, true));
        playback.completeFade();
        CHECK(playback.followAnimation() == PhantomFollowAnimation::Hidden);
    }
}

TEST_CASE("phantom presentation loading cannot accumulate a trail backlog")
{
    PhantomPlayback playback;
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 0.0, 500, false));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 10000.0, 500, false));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 0.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 499.0, 500, true));
    CHECK(playback.advance(VisualRoleActivity::Moving, 1.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 499.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 10000.0, 500, false));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 1.0, 500, true));
    CHECK_FALSE(playback.advance(VisualRoleActivity::Other, 10000.0, 500, false));
    CHECK(playback.followAnimation() == PhantomFollowAnimation::Hidden);
    CHECK_FALSE(playback.advance(VisualRoleActivity::Idle, 0.0, 500, true));
    CHECK(playback.followAnimation() == PhantomFollowAnimation::Idle);
}

TEST_CASE("phantom presentation unequip and replacement reset all activity history")
{
    PhantomPlayback playback;
    playback.advance(VisualRoleActivity::Moving, 0.0, 500, true);
    playback.advance(VisualRoleActivity::Moving, 499.0, 500, true);
    SUBCASE("unequip does not resume the old moving clock")
    {
        playback.reset();
        CHECK(playback.followAnimation() == PhantomFollowAnimation::Hidden);
        CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 0.0, 500, true));
        CHECK_FALSE(playback.advance(VisualRoleActivity::Moving, 1.0, 500, true));
        CHECK(playback.advance(VisualRoleActivity::Moving, 499.0, 500, true));
    }
    SUBCASE("replacement starts idle without the old moving fade")
    {
        playback.advance(VisualRoleActivity::Idle, 0.0, 500, true);
        REQUIRE(playback.followAnimation() == PhantomFollowAnimation::Fade);
        playback.reset();
        playback.completeFade();
        CHECK(playback.followAnimation() == PhantomFollowAnimation::Hidden);
        CHECK_FALSE(playback.advance(VisualRoleActivity::Idle, 0.0, 500, true));
        CHECK(playback.followAnimation() == PhantomFollowAnimation::Idle);
    }
}
