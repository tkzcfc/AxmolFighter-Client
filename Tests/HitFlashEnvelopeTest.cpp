#include "doctest/doctest.h"

#include "mugen/render/battle/HitFlashEnvelope.h"

using mugen::HitFlashEnvelope;

TEST_SUITE("HitFlashEnvelope")
{
    TEST_CASE("confirmed hit starts at its peak after the current render delta has already elapsed")
    {
        HitFlashEnvelope flash;
        CHECK_EQ(flash.intensity(1.0f), 1.0f);
        flash.advance(0.5f);
        flash.trigger(false);
        CHECK_EQ(flash.boost(), doctest::Approx(HitFlashEnvelope::kNormalBoost));
        flash.advance(HitFlashEnvelope::kNormalSeconds / 2.0f);
        CHECK_EQ(flash.boost(), doctest::Approx(HitFlashEnvelope::kNormalBoost / 2.0f));
        flash.advance(HitFlashEnvelope::kNormalSeconds);
        CHECK_EQ(flash.intensity(1.0f), 1.0f);
    }

    TEST_CASE("ordinary hits cannot lower or prolong the critical envelope")
    {
        HitFlashEnvelope flash;
        HitFlashEnvelope criticalOnly;
        flash.trigger(true);
        criticalOnly.trigger(true);
        flash.advance(0.02f);
        criticalOnly.advance(0.02f);
        flash.trigger(false);
        CHECK_EQ(flash.boost(), doctest::Approx(criticalOnly.boost()));
        flash.advance(0.03f);
        criticalOnly.advance(0.03f);
        CHECK_EQ(flash.boost(), doctest::Approx(criticalOnly.boost()));
        flash.advance(HitFlashEnvelope::kCriticalSeconds);
        CHECK_EQ(flash.boost(), 0.0f);
    }

    TEST_CASE("critical hit upgrades an ordinary hit immediately")
    {
        HitFlashEnvelope flash;
        flash.trigger(false);
        flash.advance(0.03f);
        flash.trigger(true);
        CHECK_EQ(flash.intensity(1.0f), doctest::Approx(1.0f + HitFlashEnvelope::kCriticalBoost));
        flash.trigger(false);
        CHECK_EQ(flash.intensity(1.0f), doctest::Approx(1.0f + HitFlashEnvelope::kCriticalBoost));
    }

    TEST_CASE("requests in one render batch are capped instead of adding strength or duration")
    {
        HitFlashEnvelope once;
        HitFlashEnvelope many;
        once.trigger(true);
        for (int request = 0; request < 500; ++request)
        {
            many.trigger(false);
            many.trigger(true);
        }
        CHECK_EQ(many.boost(), doctest::Approx(once.boost()));
        for (int frame = 0; frame < 20; ++frame)
        {
            once.advance(1.0f / 120.0f);
            many.advance(1.0f / 120.0f);
            CHECK_EQ(many.boost(), doctest::Approx(once.boost()));
        }
    }

    TEST_CASE("separate combo hits can restart a decaying ordinary flash")
    {
        HitFlashEnvelope flash;
        flash.trigger(false);
        flash.advance(0.03f);
        REQUIRE_LT(flash.boost(), HitFlashEnvelope::kNormalBoost);
        flash.trigger(false);
        CHECK_EQ(flash.boost(), doctest::Approx(HitFlashEnvelope::kNormalBoost));
        flash.advance(0.1f);
        CHECK_EQ(flash.boost(), 0.0f);
        flash.trigger(false);
        CHECK_EQ(flash.boost(), doctest::Approx(HitFlashEnvelope::kNormalBoost));
    }

    TEST_CASE("a long render delta after an isolated hit does not suppress a newly consumed hit")
    {
        HitFlashEnvelope flash;
        flash.trigger(false);
        flash.advance(HitFlashEnvelope::kMaxContinuousSeconds + 0.01f);
        flash.trigger(true);
        CHECK_EQ(flash.boost(), doctest::Approx(HitFlashEnvelope::kCriticalBoost));
    }

    TEST_CASE("dense hits leave visible neutral gaps and do not lock out later combo hits")
    {
        float delta = 1.0f / 120.0f;
        SUBCASE("high render rate") {}
        SUBCASE("thirty render frames per second") { delta = 1.0f / 30.0f; }
        HitFlashEnvelope flash;
        float litSeconds = 0.0f;
        float longestLitSeconds = 0.0f;
        int neutralFrames = 0;
        for (int frame = 0; frame < 300; ++frame)
        {
            flash.advance(delta);
            for (int request = 0; request < 8; ++request)
                flash.trigger(request % 2 == 0);
            CHECK_LE(flash.boost(), HitFlashEnvelope::kCriticalBoost);
            if (flash.boost() > 0.0f)
            {
                litSeconds += delta;
                longestLitSeconds = std::max(longestLitSeconds, litSeconds);
            }
            else
            {
                litSeconds = 0.0f;
                ++neutralFrames;
            }
        }
        CHECK_GT(neutralFrames, 0);
        CHECK_LE(longestLitSeconds, HitFlashEnvelope::kMaxContinuousSeconds + 2.0f * delta);
        flash.advance(1.0f);
        CHECK_EQ(flash.boost(), 0.0f);
        flash.trigger(true);
        CHECK_EQ(flash.boost(), doctest::Approx(HitFlashEnvelope::kCriticalBoost));
    }

    TEST_CASE("state material intensity remains independent and is restored to its latest value")
    {
        HitFlashEnvelope flash;
        CHECK_EQ(flash.intensity(0.7f), 0.7f);
        flash.trigger(false);
        CHECK_EQ(flash.intensity(1.2f), doctest::Approx(1.0f + HitFlashEnvelope::kNormalBoost));
        CHECK_EQ(flash.intensity(1.9f), 1.9f);
        flash.advance(1.0f);
        CHECK_EQ(flash.intensity(1.2f), 1.2f);
        CHECK_EQ(flash.intensity(0.7f), 0.7f);
    }

    TEST_CASE("natural expiry at the continuous deadline cannot bypass the recovery interval")
    {
        float finalDelta = HitFlashEnvelope::kNormalSeconds;
        SUBCASE("expiry exactly at deadline") {}
        SUBCASE("large delta also consumes half the recovery interval")
        {
            finalDelta += HitFlashEnvelope::kRecoverySeconds / 2.0f;
        }
        HitFlashEnvelope flash;
        flash.trigger(true);
        flash.advance(HitFlashEnvelope::kNormalSeconds);
        flash.trigger(true);
        flash.advance(HitFlashEnvelope::kNormalSeconds);
        flash.trigger(false);
        flash.advance(finalDelta);
        flash.trigger(true);
        CHECK_EQ(flash.boost(), 0.0f);
        flash.advance(HitFlashEnvelope::kRecoverySeconds / 4.0f);
        flash.trigger(false);
        CHECK_EQ(flash.boost(), 0.0f);
        flash.advance(HitFlashEnvelope::kRecoverySeconds);
        flash.trigger(true);
        CHECK_EQ(flash.boost(), doctest::Approx(HitFlashEnvelope::kCriticalBoost));
    }

    TEST_CASE("reset clears flash and dense hit recovery while nonpositive deltas do not age it")
    {
        HitFlashEnvelope flash;
        flash.trigger(true);
        flash.advance(0.0f);
        flash.advance(-0.5f);
        CHECK_EQ(flash.boost(), doctest::Approx(HitFlashEnvelope::kCriticalBoost));
        for (int frame = 0; frame < 27; ++frame)
        {
            flash.advance(0.01f);
            flash.trigger(true);
        }
        REQUIRE_EQ(flash.boost(), 0.0f);
        flash.reset();
        CHECK_EQ(flash.boost(), 0.0f);
        flash.trigger(true);
        CHECK_EQ(flash.boost(), doctest::Approx(HitFlashEnvelope::kCriticalBoost));
    }
}
