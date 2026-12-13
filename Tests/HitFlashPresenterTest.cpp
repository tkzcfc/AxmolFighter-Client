#include "doctest/doctest.h"

#include "mugen/render/battle/AvatarPresenter.h"

#if defined(RUNTIME_IN_AXMOL) && MG_SPINE_USE_3_4

#    include "PresenterFixtureReady.h"

#    include "mugen/avatar/AvatarAccessoryRules.h"
#    include "mugen/avatar/AvatarPaths.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/CharacterClassRules.h"
#    include "mugen/conf/ReflectedConfig.h"

#    include <algorithm>
#    include <chrono>
#    include <cmath>
#    include <cstring>
#    include <thread>

namespace
{
using namespace mugen;

// 生产骨架与现有着色器的边界测试，不新增资源夹具。
bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("HitFlashPresenter", ax::Rect(0, 0, 1136, 640));
        if (!view)
            return false;
        director->setRenderView(view);
        view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    }
    auto& config = conf::Config::instance();
    auto& assets = *AvatarAssetCache::getInstance();
    return (config.loaded() || config.load("/mugen/config/config.bin")) &&
           (assets.isLoaded() || assets.load("/mugen/config/avatar.bin"));
}

// 实际材质 uniform 是断言来源，Presenter 不暴露仅供测试的内部状态。
float shownIntensity(const MgSkeletonAnimation& body)
{
    auto* material = body.getChildren().front()->getProgramState();
    const auto uniform = material->getUniformLocation("u_intensity");
    if (!uniform)
        return 1.0f;
    size_t size = 0;
#    ifdef AX_USE_METAL
    const auto location = uniform.fragStage;
    const char* bytes = material->getFragmentUniformBuffer(size);
#    else
    const auto location = uniform.vertStage;
    const char* bytes = material->getVertexUniformBuffer(size);
#    endif
#    if AX_GLES_PROFILE == 200 && !defined(AX_USE_METAL)
    const size_t offset = static_cast<size_t>(location.offset);
#    else
    const size_t offset = static_cast<size_t>(location.location) + static_cast<size_t>(location.offset);
#    endif
    REQUIRE_LE(offset + sizeof(float), size);
    float intensity = 0.0f;
    std::memcpy(&intensity, bytes + offset, sizeof(intensity));
    return intensity;
}

// 测试装配可视实体；渲染循环不 tick 世界，能发现错误使用模拟时钟的衰减。
class HitFlashFixture
{
public:
    HitFlashFixture()
    {
        sim::WorldSetup setup;
        setup.mode = sim::WorldMode::Battle;
        setup.roomId = 2010101;
        REQUIRE(m_world.init(setup));
        m_world.ecs().singleton<sim::RoomState>().roomId = setup.roomId;
        setFrame(10);
        m_presenter.setEntityLayer(m_root);
        m_root.onEnter();
    }

    ~HitFlashFixture()
    {
        m_presenter.clear();
        m_root.removeAllChildren();
        m_root.onExit();
        presenter_fixture::pumpCancelledCallbacks();
    }

    // raw 覆盖直接 Spine 路径，另一条覆盖异步换装 Avatar。
    Entity addRole(bool raw = true)
    {
        const int32_t roleId = *character_class::defaultRoleId(CharacterClass::kSwordman);
        const auto spine = AvatarPaths::resolveRoleSpine(roleId);
        REQUIRE(spine.valid);
        const Entity entity = m_world.ecs().create();
        sim::IdentityComponent identity;
        identity.kind = sim::SpawnKind::Role;
        identity.configId = roleId;
        identity.born.frame = sim::view::worldFrame(m_world);
        m_world.ecs().add(entity, identity);
        sim::TransformComponent transform;
        transform.position.x = Fixed::fromInt(m_nextX);
        transform.position.z = Fixed::fromInt(100);
        m_nextX += 300;
        m_world.ecs().add(entity, transform);
        sim::MotionStateComponent motion;
        motion.motionFile = raw ? "" : AvatarPaths::motionFileFromSpine(spine.skeleton);
        motion.motionName = "stand";
        motion.timeMs = Fixed::fromInt(100);
        m_world.ecs().add(entity, motion);
        m_world.ecs().add(entity, sim::PauseComponent{});
        return entity;
    }

    // 只通过公开视图定位实体对应的真实身体节点。
    ax::Node& node(Entity entity)
    {
        std::vector<sim::VisualEntityView> views;
        sim::view::collectVisualEntities(m_world, views);
        const auto found = std::find_if(views.begin(), views.end(), [entity](const auto& view) {
            return view.entity == entity;
        });
        REQUIRE(found != views.end());
        const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(found->configId);
        const float x = found->position.x.toFloatForRender() +
                        (role.spineRelativePosition.empty() ? 0.0f : role.spineRelativePosition[0]);
        for (auto* child : m_presenter.sharedTierLayer(role.tier).getChildren())
            if (std::abs(child->getPositionX() - x) < 0.001f &&
                (dynamic_cast<Avatar*>(child) || dynamic_cast<MgSkeletonAnimation*>(child)))
                return *child;
        FAIL("Entity body was not created");
        return m_root;
    }

    // 身体层与独立挂件按生产 Avatar 的正式层级契约区分。
    MgSkeletonAnimation& body(Entity entity)
    {
        auto& display = node(entity);
        if (auto* skeleton = dynamic_cast<MgSkeletonAnimation*>(&display))
            return *skeleton;
        MgSkeletonAnimation* result = nullptr;
        for (auto* child : display.getChildren())
            if (child->getLocalZOrder() == AvatarAccessoryRules::kBodyZOrder)
                if (auto* skeleton = dynamic_cast<MgSkeletonAnimation*>(child))
                {
                    result = skeleton;
                    break;
                }
        REQUIRE(result);
        return *result;
    }

    // 从两层真实阴影节点按身体横坐标查找独立 groundAura，不能用空层数量替代验证。
    MgSkeletonAnimation& groundAura(Entity entity)
    {
        const float x = node(entity).getPositionX();
        MgSkeletonAnimation* result = nullptr;
        for (const char* name : {"ground_shadow_1", "ground_shadow_2"})
        {
            auto* layer = m_root.getChildByName(name);
            REQUIRE(layer);
            for (auto* child : layer->getChildren())
                if (std::abs(child->getPositionX() - x) < 0.001f)
                    if (auto* skeleton = dynamic_cast<MgSkeletonAnimation*>(child))
                    {
                        REQUIRE(result == nullptr);
                        result = skeleton;
                    }
        }
        REQUIRE(result);
        return *result;
    }

    // 等待只排空异步资源回调，零 delta 不消耗命中包络。
    void ready(Entity entity)
    {
        REQUIRE_MESSAGE(presenter_fixture::waitForAppearances(m_root, [this] { present(0.0f); }),
                        "Current fixture appearances did not become ready");
        (void)node(entity);
    }

    // 模拟 WorldPresenter 的先 present、后消费事件的正式顺序。
    void present(float delta) { m_presenter.present(m_world, 1.0f, delta); }
    void hit(Entity entity, bool critical = false) { consume(entity, sim::HitImpact{critical}); }
    void consume(Entity entity, sim::PresentationPayload payload)
    {
        sim::PresentationEvent event;
        event.frame = sim::view::worldFrame(m_world);
        event.entity = entity;
        event.payload = std::move(payload);
        m_presenter.consumeVisualEffect(event);
    }
    // 生命周期夹具显式改变帧或身份，渲染代码不写入这些值。
    void setFrame(uint64_t frame) { m_world.ecs().singleton<sim::WorldClock>().frame = frame; }
    sim::World& world() { return m_world; }
    AvatarPresenter& presenter() { return m_presenter; }
    ax::Node& root() { return m_root; }

private:
    // 世界由夹具装配与恢复，present 循环只读取其公开视图。
    sim::World m_world;
    // 正式角色层级，覆盖节点摘除与池复用。
    ax::Node m_root;
    // 被测的生产事件消费者。
    AvatarPresenter m_presenter;
    // 分离实体坐标，以便从显示树而非私有映射中定位节点。
    int m_nextX = 200;
};
}  // namespace

TEST_SUITE("HitFlashPresenter")
{
    TEST_CASE("hit applies immediately after catchup and decays without any simulation tick")
    {
        bool raw = false;
        SUBCASE("real Avatar body") {}
        SUBCASE("raw Spine body") { raw = true; }
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        HitFlashFixture fixture;
        const Entity role = fixture.addRole(raw);
        fixture.ready(role);
        if (raw)
            REQUIRE(dynamic_cast<MgSkeletonAnimation*>(&fixture.node(role)));
        else
            REQUIRE(dynamic_cast<Avatar*>(&fixture.node(role)));
        auto& body = fixture.body(role);
        body.setColor(ax::Color3B(100, 130, 170));
        const auto position = fixture.node(role).getPosition();
        auto* original = body.getChildren().front()->getProgramState();
        const auto hash = fixture.world().hash();
        const auto frame = sim::view::worldFrame(fixture.world());
        fixture.present(0.5f);
        fixture.hit(role);
        CHECK_EQ(shownIntensity(body), doctest::Approx(1.0f + HitFlashEnvelope::kNormalBoost));
        fixture.present(1.0f / 60.0f);
        CHECK_GT(shownIntensity(body), 1.0f);
        CHECK_LT(shownIntensity(body), 1.0f + HitFlashEnvelope::kNormalBoost);
        fixture.present(0.2f);
        CHECK_EQ(shownIntensity(body), 1.0f);
        CHECK(body.getChildren().front()->getProgramState() == original);
        CHECK(body.getColor() == ax::Color3B(100, 130, 170));
        CHECK(fixture.node(role).getPosition() == position);
        CHECK_EQ(sim::view::worldFrame(fixture.world()), frame);
        CHECK_EQ(fixture.world().hash(), hash);
    }

    TEST_CASE("critical priority and state intensity compose regardless of event order")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        HitFlashFixture fixture;
        const Entity role = fixture.addRole();
        fixture.ready(role);
        auto& body = fixture.body(role);
        fixture.hit(role, true);
        fixture.hit(role, false);
        REQUIRE(fixture.presenter().setEntityIntensity(role.value, 1.2f));
        CHECK_EQ(shownIntensity(body), doctest::Approx(1.0f + HitFlashEnvelope::kCriticalBoost));
        for (int request = 0; request < 100; ++request)
            fixture.hit(role, false);
        CHECK_EQ(shownIntensity(body), doctest::Approx(1.0f + HitFlashEnvelope::kCriticalBoost));
        REQUIRE(fixture.presenter().setEntityIntensity(role.value, 1.9f));
        CHECK_EQ(shownIntensity(body), doctest::Approx(1.9f));
        fixture.present(0.2f);
        CHECK_EQ(shownIntensity(body), doctest::Approx(1.9f));
        REQUIRE(fixture.presenter().setEntityIntensity(role.value, 1.0f));
        CHECK_EQ(shownIntensity(body), 1.0f);
        fixture.hit(role);
        fixture.hit(role, true);
        CHECK_EQ(shownIntensity(body), doctest::Approx(1.0f + HitFlashEnvelope::kCriticalBoost));
    }

    TEST_CASE("dense confirmed hits periodically restore the actual body material")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        HitFlashFixture fixture;
        const Entity role = fixture.addRole();
        fixture.ready(role);
        auto& body = fixture.body(role);
        auto* original = body.getChildren().front()->getProgramState();
        int neutralFrames = 0;
        for (int frame = 0; frame < 120; ++frame)
        {
            fixture.present(1.0f / 60.0f);
            for (int request = 0; request < 4; ++request)
                fixture.hit(role, request % 2 == 0);
            if (shownIntensity(body) == 1.0f)
            {
                ++neutralFrames;
                CHECK(body.getChildren().front()->getProgramState() == original);
            }
        }
        CHECK_GT(neutralFrames, 0);
        fixture.present(0.2f);
        CHECK_EQ(shownIntensity(body), 1.0f);
    }

    TEST_CASE("continuous deadline restores the Avatar material before accepting another hit")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        HitFlashFixture fixture;
        const Entity role = fixture.addRole(false);
        fixture.ready(role);
        REQUIRE(dynamic_cast<Avatar*>(&fixture.node(role)));
        auto& body = fixture.body(role);
        auto* original = body.getChildren().front()->getProgramState();
        const auto hash = fixture.world().hash();
        fixture.hit(role, true);
        fixture.present(HitFlashEnvelope::kNormalSeconds);
        fixture.hit(role, true);
        fixture.present(HitFlashEnvelope::kNormalSeconds);
        fixture.hit(role, false);
        fixture.present(HitFlashEnvelope::kNormalSeconds);
        fixture.hit(role, true);
        CHECK_EQ(shownIntensity(body), 1.0f);
        CHECK(body.getChildren().front()->getProgramState() == original);
        fixture.present(HitFlashEnvelope::kRecoverySeconds / 2.0f);
        fixture.hit(role, false);
        CHECK_EQ(shownIntensity(body), 1.0f);
        CHECK(body.getChildren().front()->getProgramState() == original);
        fixture.present(HitFlashEnvelope::kRecoverySeconds);
        fixture.hit(role, true);
        CHECK_EQ(shownIntensity(body), doctest::Approx(1.0f + HitFlashEnvelope::kCriticalBoost));
        CHECK_EQ(fixture.world().hash(), hash);
    }

    TEST_CASE("body flash leaves independent accessories ground shadows anchors and transforms unchanged")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        HitFlashFixture fixture;
        const Entity role = fixture.addRole(false);
        fixture.ready(role);
        auto& avatar = fixture.node(role);
        auto& body = fixture.body(role);
        auto& groundAura = fixture.groundAura(role);
        auto* groundMaterial = groundAura.getChildren().front()->getProgramState();
        const auto groundPosition = groundAura.getPosition();
        const auto groundColor = groundAura.getColor();
        const auto groundOpacity = groundAura.getOpacity();
        auto* decoration = MgSkeletonAnimation::createWithData(body.skeletonDataPtr());
        REQUIRE(decoration);
        auto* decorationLayer = ax::Node::create();
        avatar.addChild(decorationLayer, 200);
        decorationLayer->addChild(decoration);
        decoration->setColor(ax::Color3B(50, 100, 150));
        const auto position = avatar.getPosition();
        const auto scaleX = avatar.getScaleX();
        auto* decorationMaterial = decoration->getChildren().front()->getProgramState();
        const auto& shadowLayer = fixture.presenter().ordinaryShadowLayer();
        const auto shadowCount = shadowLayer.getChildrenCount();
        std::vector<std::pair<ax::Node*, ax::Vec2>> attachmentPositions;
        for (auto* child : avatar.getParent()->getChildren())
            if (child->getName() == "buff_front" || child->getName() == "buff_back")
                attachmentPositions.emplace_back(child, child->getPosition());
        REQUIRE_EQ(attachmentPositions.size(), 2U);
        for (auto* child : shadowLayer.getChildren())
            attachmentPositions.emplace_back(child, child->getPosition());
        fixture.hit(role, true);
        CHECK_GT(shownIntensity(body), 1.0f);
        CHECK_EQ(shownIntensity(groundAura), 1.0f);
        CHECK(groundAura.getChildren().front()->getProgramState() == groundMaterial);
        CHECK(groundAura.getPosition() == groundPosition);
        CHECK(groundAura.getColor() == groundColor);
        CHECK_EQ(groundAura.getOpacity(), groundOpacity);
        CHECK(decoration->getChildren().front()->getProgramState() == decorationMaterial);
        CHECK_EQ(shownIntensity(*decoration), 1.0f);
        CHECK(decoration->getColor() == ax::Color3B(50, 100, 150));
        CHECK(avatar.getPosition() == position);
        CHECK_EQ(avatar.getScaleX(), scaleX);
        CHECK_EQ(shadowLayer.getChildrenCount(), shadowCount);
        for (const auto& [attachment, before] : attachmentPositions)
            CHECK(attachment->getPosition() == before);
        for (auto* child : shadowLayer.getChildren())
            if (auto* shadow = dynamic_cast<MgSkeletonAnimation*>(child))
                CHECK_EQ(shownIntensity(*shadow), 1.0f);
        for (auto* child : avatar.getChildren())
            if (auto* accessory = dynamic_cast<MgSkeletonAnimation*>(child); accessory && accessory != &body)
                CHECK_EQ(shownIntensity(*accessory), 1.0f);
        fixture.present(0.2f);
        CHECK_EQ(shownIntensity(body), 1.0f);
        CHECK_EQ(shownIntensity(groundAura), 1.0f);
        CHECK(groundAura.getChildren().front()->getProgramState() == groundMaterial);
        CHECK(groundAura.getPosition() == groundPosition);
    }

    TEST_CASE("pending bodies receive only the remaining flash and remember state brightness before creation")
    {
        float waitDelta = 0.02f;
        SUBCASE("body arrives during flash") {}
        SUBCASE("body arrives after flash has expired") { waitDelta = 0.2f; }
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        HitFlashFixture fixture;
        const Entity first = fixture.addRole(false);
        const Entity pending = fixture.addRole(false);
        fixture.presenter().setTownRemotePresentation(first, {TownRemoteDetail::Full, false});
        fixture.presenter().setTownRemotePresentation(pending, {TownRemoteDetail::Full, false});
        fixture.present(0.0f);
        // 每渲染帧最多启动一个远端请求，因此第二个实体此刻已解析而尚无节点。
        REQUIRE(fixture.presenter().setEntityIntensity(pending.value, 1.1f));
        fixture.hit(pending, true);
        fixture.present(waitDelta);
        fixture.ready(pending);
        const float remaining = std::max(0.0f, 1.0f - waitDelta / HitFlashEnvelope::kCriticalSeconds);
        CHECK_EQ(shownIntensity(fixture.body(pending)),
                 doctest::Approx(std::max(1.1f, 1.0f + HitFlashEnvelope::kCriticalBoost * remaining)));
        fixture.present(0.2f);
        CHECK_EQ(shownIntensity(fixture.body(pending)), doctest::Approx(1.1f));
    }

    TEST_CASE("despawn pooling and a reused entity slot cannot inherit a previous hit")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        HitFlashFixture fixture;
        const Entity oldRole = fixture.addRole();
        fixture.ready(oldRole);
        auto* pooledBody = &fixture.body(oldRole);
        fixture.hit(oldRole, true);
        fixture.world().ecs().destroy(oldRole);
        fixture.world().ecs().flushDestroyed();
        fixture.present(0.0f);
        CHECK_EQ(shownIntensity(*pooledBody), 1.0f);
        const Entity newRole = fixture.addRole();
        REQUIRE(newRole != oldRole);
        fixture.ready(newRole);
        CHECK(&fixture.body(newRole) == pooledBody);
        CHECK_EQ(shownIntensity(fixture.body(newRole)), 1.0f);
        fixture.hit(oldRole, true);
        CHECK_EQ(shownIntensity(fixture.body(newRole)), 1.0f);
    }

    TEST_CASE("same handle spawn despawn and display identity changes clear transient brightness")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        HitFlashFixture fixture;
        const Entity role = fixture.addRole();
        fixture.ready(role);
        auto& oldBody = fixture.body(role);
        ax::RefPtr<MgSkeletonAnimation> keepAlive(&oldBody);
        auto* original = oldBody.getChildren().front()->getProgramState();
        REQUIRE(oldBody.getParent());
        fixture.hit(role, true);
        REQUIRE_GT(shownIntensity(oldBody), 1.0f);
        REQUIRE(oldBody.getChildren().front()->getProgramState() != original);
        fixture.consume(role, sim::EntityDespawned{});
        CHECK(oldBody.getParent() == nullptr);
        CHECK_EQ(shownIntensity(oldBody), 1.0f);
        CHECK(oldBody.getChildren().front()->getProgramState() == original);
        size_t retiredBodies = 0;
        presenter_fixture::appearancesReady(fixture.presenter().sharedTierLayer(
            conf::Config::instance().get<conf::battle::RoleDef>(
                fixture.world().ecs().get<sim::IdentityComponent>(role).configId).tier), retiredBodies);
        CHECK_EQ(retiredBodies, 0U);
        fixture.hit(role, true);
        fixture.consume(role, sim::EntitySpawned{});
        size_t spawnedBodies = 0;
        presenter_fixture::appearancesReady(fixture.root(), spawnedBodies);
        CHECK_EQ(spawnedBodies, 0U);
        fixture.ready(role);
        auto& liveBody = fixture.body(role);
        CHECK_EQ(shownIntensity(liveBody), 1.0f);
        auto* liveMaterial = liveBody.getChildren().front()->getProgramState();
        fixture.hit(role, true);
        REQUIRE_GT(shownIntensity(liveBody), 1.0f);
        REQUIRE(liveBody.getChildren().front()->getProgramState() != liveMaterial);
        fixture.consume(role, sim::EntitySpawned{});
        REQUIRE(&fixture.body(role) == &liveBody);
        CHECK_EQ(shownIntensity(liveBody), 1.0f);
        CHECK(liveBody.getChildren().front()->getProgramState() == liveMaterial);
        fixture.hit(role, true);
        REQUIRE_GT(shownIntensity(liveBody), 1.0f);
        auto& motion = fixture.world().ecs().get<sim::MotionStateComponent>(role);
        const auto spine = AvatarPaths::resolveRoleSpine(
            fixture.world().ecs().get<sim::IdentityComponent>(role).configId);
        motion.motionFile = AvatarPaths::motionFileFromSpine(spine.skeleton);
        fixture.ready(role);
        CHECK_EQ(shownIntensity(fixture.body(role)), 1.0f);
    }

    TEST_CASE("map release explicit invalidation snapshot rewind and hidden budget reset transient brightness")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        HitFlashFixture fixture;
        const Entity role = fixture.addRole();
        fixture.ready(role);
        fixture.hit(role, true);
        fixture.presenter().invalidateContinuousEffects();
        CHECK_EQ(shownIntensity(fixture.body(role)), 1.0f);
        ByteBuffer snapshot;
        fixture.world().serialize(snapshot);
        fixture.setFrame(11);
        fixture.present(0.0f);
        fixture.hit(role, true);
        snapshot.resetPosition();
        REQUIRE(fixture.world().deserialize(snapshot));
        fixture.present(0.0f);
        CHECK_EQ(shownIntensity(fixture.body(role)), 1.0f);
        fixture.hit(role, true);
        fixture.presenter().setTownRemotePresentation(role, {TownRemoteDetail::Hidden, false});
        CHECK_EQ(shownIntensity(fixture.body(role)), 1.0f);
        fixture.presenter().setTownRemotePresentation(role, {TownRemoteDetail::Full, false});
        fixture.ready(role);
        CHECK_EQ(shownIntensity(fixture.body(role)), 1.0f);
        fixture.hit(role, true);
        fixture.presenter().releaseMapNodes(true);
        fixture.presenter().setEntityLayer(fixture.root());
        fixture.ready(role);
        CHECK_EQ(shownIntensity(fixture.body(role)), 1.0f);
    }

    TEST_CASE("appearance updates keep the remaining envelope on the same entity")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        HitFlashFixture fixture;
        const Entity role = fixture.addRole(false);
        fixture.ready(role);
        fixture.hit(role, true);
        fixture.present(0.02f);
        const float before = shownIntensity(fixture.body(role));
        REQUIRE_GT(before, 1.0f);
        FashionAppearance appearance;
        appearance.roleId = *character_class::defaultRoleId(CharacterClass::kSwordman);
        REQUIRE(fixture.presenter().setEntityAppearance(role.value, appearance));
        fixture.ready(role);
        CHECK_EQ(shownIntensity(fixture.body(role)), doctest::Approx(before));
        fixture.present(0.2f);
        CHECK_EQ(shownIntensity(fixture.body(role)), 1.0f);
    }
}

#endif
