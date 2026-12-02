#include "doctest/doctest.h"

#include "mugen/avatar/AvatarDesc.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/avatar/data/MotionMap.h"
#include "mugen/avatar/render/Avatar.h"
#include "mugen/avatar/render/SpineBody.h"
#include "mugen/render/spine/MgSkeletonAnimation.h"

#include "axmol.h"

#include <array>
#include <string>

using namespace mugen;

namespace
{

constexpr const char* kSkeleton   = "/mugen/spine/effect/tx_lilimu_pugong.skel";
constexpr const char* kAtlas      = "/mugen/spine/effect/tx_lilimu_pugong.atlas";
constexpr const char* kMotionFile = "/mugen/motion/effect/tx_lilimu_pugong.motion";
constexpr float kScale            = 1.2f;
constexpr int kDonorMs            = 266;
constexpr int kTargetMs           = 200;
constexpr float kViewWidth        = 1136.0f;
constexpr float kViewHeight       = 640.0f;

// The console test entry has no RenderView; texture uploads need a Metal layer.
bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;

    auto* renderView = ax::RenderViewImpl::createWithRect(
        "SpinePlaybackRestart", ax::Rect(0.0f, 0.0f, kViewWidth, kViewHeight));
    if (!renderView)
        return false;

    director->setRenderView(renderView);
    renderView->setDesignResolutionSize(kViewWidth, kViewHeight, ResolutionPolicy::SHOW_ALL);
    return director->getRenderView() != nullptr;
}

AvatarDesc makeDesc()
{
    AvatarDesc desc;
    desc.skeleton   = kSkeleton;
    desc.atlases    = {kAtlas};
    desc.scale      = kScale;
    desc.motionFile = kMotionFile;
    return desc;
}

bool ensureMotionMap()
{
    auto* cache = AvatarAssetCache::getInstance();
    return (cache->isLoaded() || cache->load("/mugen/config/avatar.bin")) && cache->getMotionMap(kMotionFile);
}

Avatar* createFx()
{
    if (!ensureGraphics())
        return nullptr;

    Avatar* avatar = Avatar::create(makeDesc(), AvatarLoadMode::kSyncShared);
    if (avatar)
        avatar->retain();
    return avatar;
}

void destroyFx(Avatar* avatar)
{
    if (avatar)
        avatar->release();
}

MgSkeletonAnimation* bodyAnimation(ax::Node* host)
{
    if (host->getChildren().empty())
        return nullptr;
    return static_cast<MgSkeletonAnimation*>(host->getChildren().at(0));
}

void checkBoundsMatch(const ax::Rect& reused, const ax::Rect& fresh)
{
    REQUIRE(fresh.size.width > 0.0f);
    REQUIRE(fresh.size.height > 0.0f);
    CHECK_EQ(reused.origin.x, doctest::Approx(fresh.origin.x));
    CHECK_EQ(reused.origin.y, doctest::Approx(fresh.origin.y));
    CHECK_EQ(reused.size.width, doctest::Approx(fresh.size.width));
    CHECK_EQ(reused.size.height, doctest::Approx(fresh.size.height));
}

}  // namespace

TEST_SUITE("SpinePlaybackRestart")
{
    TEST_CASE("donor 4 then basic slash matches a fresh avatar")
    {
        REQUIRE(ensureMotionMap());

        const std::array<const char*, 4> targets = {"0", "8", "16", "24"};
        for (const char* target : targets)
        {
            Avatar* reused = createFx();
            Avatar* fresh  = createFx();
            REQUIRE(reused);
            REQUIRE(fresh);
            REQUIRE(reused->isReady());
            REQUIRE(fresh->isReady());

            reused->setMotion("4", "", false);
            reused->seek(kDonorMs);
            reused->setMotion(target, "", false);
            reused->seek(kTargetMs);

            fresh->setMotion(target, "", false);
            fresh->seek(kTargetMs);

            checkBoundsMatch(reused->localSkeletonBounds(), fresh->localSkeletonBounds());

            destroyFx(reused);
            destroyFx(fresh);
        }
    }

    TEST_CASE("same-clip seek keeps an extra track, restart clears it")
    {
        REQUIRE(ensureMotionMap());

        Avatar* avatar = createFx();
        REQUIRE(avatar);
        REQUIRE(avatar->isReady());

        avatar->setMotion("8", "", false);
        avatar->seek(kTargetMs);

        auto* animation = bodyAnimation(avatar);
        REQUIRE(animation);
        REQUIRE(static_cast<bool>(animation->setAnimation(1, "0", false)));
        REQUIRE(static_cast<bool>(animation->getCurrent(1)));

        avatar->seek(kTargetMs);
        CHECK(static_cast<bool>(animation->getCurrent(1)));

        avatar->setMotion("8", "", false);
        avatar->seek(kTargetMs);
        CHECK_FALSE(static_cast<bool>(animation->getCurrent(1)));

        destroyFx(avatar);
    }

    TEST_CASE("reset requested before load is consumed on the first clip")
    {
        REQUIRE(ensureMotionMap());
        REQUIRE(ensureGraphics());

        auto* parent = ax::Node::create();
        REQUIRE(parent);
        parent->retain();

        SpineBody body(parent, makeDesc(), AvatarLoadMode::kSyncShared);
        body.resetClip();

        bool loaded = false;
        body.load([&loaded]() { loaded = true; });
        REQUIRE(loaded);
        REQUIRE(body.isReady());

        MgSkeletonAnimation* animation = body.node();
        REQUIRE(animation);
        REQUIRE(static_cast<bool>(animation->setAnimation(1, "0", false)));
        REQUIRE(static_cast<bool>(animation->getCurrent(1)));

        MotionClip clip;
        clip.id         = "8";
        clip.type       = MotionEntryType::kSpine;
        clip.source     = "8";
        clip.durationMs = 400;
        body.applyClip(0, clip, kTargetMs);

        CHECK_FALSE(static_cast<bool>(animation->getCurrent(1)));

        parent->release();
    }
}
