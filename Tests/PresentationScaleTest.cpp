#include "doctest/doctest.h"
#include "mugen/avatar/AvatarPaths.h"
#include "mugen/avatar/render/Avatar.h"

#ifdef RUNTIME_IN_AXMOL

#include "../TestsHeadless/support/SyntheticPresentationWorld.h"
#include "support/SyntheticPresentationFixture.h"

#include <limits>
#include <memory>
#include <utility>

namespace
{
using namespace mugen;

// 身体和帧池先于缓存、单例和内存挂载释放。
class ScaleFixture
{
public:
    ScaleFixture()
    {
        REQUIRE(test::ensurePresentationGraphics());
        m_resources.arm();
        test::installPresentationResources(m_vfs);
        REQUIRE(test::loadSyntheticConfigArchive());
        const auto bytes = test::serializeAvatarArchive(test::syntheticPresentationAvatarArchive());
        REQUIRE_FALSE(bytes.empty());
        m_vfs.putBytes("/mugen/config/q16_scale_avatar.bin", bytes);
        REQUIRE(AvatarAssetCache::getInstance()->load("/mugen/config/q16_scale_avatar.bin"));
    }

    // 仅修改本测试持有的可写合成归档，在完成合法装载后单独探测渲染入口。
    void setScale(Fixed scale)
    {
        const auto& row = conf::Config::instance().get<conf::ResSpineConfig>(test::kDeliverySpineId);
        const_cast<conf::ResSpineConfig&>(row).scale = scale;
    }

private:
    test::IsolatedPresentationVfs m_vfs;
    test::ScopedPresentationSingletons m_singletons;
    test::ScopedPresentationResources m_resources;
    ax::AutoreleasePool m_pool;
};

// 省略缩放字段以覆盖直接描述的默认值。
AvatarDesc bodyDesc()
{
    AvatarDesc desc;
    desc.skeleton = test::kDeliverySkeleton;
    desc.atlases = {test::kDeliveryAtlas};
    desc.motionFile = test::kDeliveryMotion;
    return desc;
}

// 缓存命中和参数拒绝都应在返回前完成一次回调。
struct CacheResult
{
    int calls = 0;
    MgSkeletonDataPtr data;
};

template <class Load>
void expectImmediateResult(Load load, const MgSkeletonDataPtr& expected)
{
    auto result = std::make_shared<CacheResult>();
    load([result](MgSkeletonDataPtr data) {
        ++result->calls;
        result->data = std::move(data);
    });
    REQUIRE(result->calls == 1);
    CHECK(result->data == expected);
}
TEST_SUITE("PresentationScale")
{
TEST_CASE("omitted scale stays at one and fractional scale reaches the shared body unchanged")
{
    ScaleFixture fixture;
    auto* cache = SpineSkeletonCache::getInstance();
    const auto unit = cache->getOrCreate(test::kDeliverySkeleton);
    REQUIRE(unit != nullptr);
    CHECK(cache->getOrCreate(test::kDeliverySpineId) == unit);
    const auto defaults = bodyDesc();
    CHECK(defaults.scale == 1.0f);
    REQUIRE(Avatar::create(defaults, AvatarLoadMode::kSyncShared) != nullptr);

    fixture.setScale(Fixed::fromInt(3) / Fixed::fromInt(8));
    const auto info = AvatarPaths::resolveRoleSpine(test::kDeliveryRoleId);
    REQUIRE(info.valid);
    CHECK(info.scale == 0.375f);
    FashionAppearance appearance;
    appearance.roleId = test::kDeliveryRoleId;
    AvatarDesc desc;
    REQUIRE(FashionResolver::resolve(appearance, desc));
    REQUIRE(desc.scale == 0.375f);
    const auto fractional = cache->getOrCreate(test::kDeliverySpineId);
    REQUIRE(fractional != nullptr);
    CHECK(fractional != unit);
    CHECK(cache->getOrCreate(desc.skeleton, desc.atlases, desc.scale) == fractional);
    expectImmediateResult([&](auto done) { cache->loadAsync(test::kDeliverySpineId, done); }, fractional);
    SpineBody body(ax::Node::create(), desc, AvatarLoadMode::kSyncShared);
    body.load([] {});
    REQUIRE(body.currentLookReady());
    CHECK(body.node()->skeletonData() == fractional.get());
    REQUIRE(Avatar::create(desc, AvatarLoadMode::kSyncShared) != nullptr);
}

TEST_CASE("present zero and negative resource scales cannot reuse a cached unit skeleton")
{
    ScaleFixture fixture;
    auto* cache = SpineSkeletonCache::getInstance();
    const auto unit = cache->getOrCreate(test::kDeliverySpineId);
    REQUIRE(unit != nullptr);
    FashionAppearance appearance;
    appearance.roleId = test::kDeliveryRoleId;
    for (const auto scale : {Fixed{}, Fixed::fromInt(-1)})
    {
        fixture.setScale(scale);
        CHECK_FALSE(AvatarPaths::resolveSpine(test::kDeliverySpineId).valid);
        CHECK_FALSE(AvatarPaths::resolveRoleSpine(test::kDeliveryRoleId).valid);
        AvatarDesc desc;
        CHECK_FALSE(FashionResolver::resolve(appearance, desc));
        CHECK(Avatar::create(appearance) == nullptr);
        CHECK(cache->getOrCreate(test::kDeliverySpineId) == nullptr);
        expectImmediateResult([&](auto done) { cache->loadAsync(test::kDeliverySpineId, done); }, nullptr);
    }
    CHECK(cache->getOrCreate(test::kDeliverySkeleton) == unit);
}

TEST_CASE("invalid direct scales reject the avatar and settle either body mode without loading")
{
    ScaleFixture fixture;
    auto* cache = SpineSkeletonCache::getInstance();
    auto desc = bodyDesc();
    for (const float scale : {0.0f, -0.5f, std::numeric_limits<float>::infinity(),
                              std::numeric_limits<float>::quiet_NaN()})
    {
        desc.scale = scale;
        CHECK(cache->getOrCreate(desc.skeleton, desc.atlases, scale) == nullptr);
        expectImmediateResult([&](auto done) { cache->loadAsync(desc.skeleton, desc.atlases, scale, done); }, nullptr);
        for (const auto mode : {AvatarLoadMode::kSyncShared, AvatarLoadMode::kAsyncExclusive})
        {
            CHECK(Avatar::create(desc, mode) == nullptr);
            int calls = 0;
            SpineBody body(ax::Node::create(), desc, mode);
            body.load([&] { ++calls; });
            CHECK(calls == 1);
            CHECK(body.hasSettledFailure());
            CHECK_FALSE(body.currentLookReady());
            CHECK(body.node() == nullptr);
            CHECK(SpineBody::pendingResourceRequests() == 0);
        }
    }
}
}  // TEST_SUITE
}  // namespace

#endif
