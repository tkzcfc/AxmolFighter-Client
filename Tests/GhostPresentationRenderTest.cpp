#include "doctest/doctest.h"

#include "mugen/render/battle/AvatarPresenter.h"
#include "mugen/render/battle/WorldPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "../TestsHeadless/support/ScopedConfigOverride.h"
#    include "GhostRenderScene.h"
#    include "mugen/avatar/AvatarPaths.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/CharacterClassRules.h"
#    include "mugen/conf/ReflectedConfig.h"

#    include <algorithm>
#    include <array>
#    include <chrono>
#    include <cmath>
#    include <thread>
#    include <utility>
#    include <vector>

namespace
{
using namespace mugen;

// 使用正式设备、最终配置和真实骨架；新增配置字段必须已经重新打包。
bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("GhostPresentationRender", ax::Rect(0, 0, 1136, 640));
        if (!view)
            return false;
        director->setRenderView(view);
        view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    }
    auto& config = conf::Config::instance();
    auto* assets = AvatarAssetCache::getInstance();
    return (config.loaded() || config.load("/mugen/config/config.bin")) &&
           (assets->isLoaded() || assets->load("/mugen/config/avatar.bin"));
}

// 公共主循环在 GPU 提交前请求读回；嵌套池保留外层用例对待执行捕获的持有。
ax::RefPtr<ax::Image> renderFrame(ax::RenderTexture* readback = nullptr, bool requireDraw = false)
{
    auto* director = ax::Director::getInstance();
    REQUIRE(director->isValid());
    REQUIRE(director->getRunningScene());
    REQUIRE(director->getRunningScene()->getDefaultCamera());
    REQUIRE_EQ(director->getRunningScene()->getChildrenCount(), 1U);
    REQUIRE(director->getRunningScene()->getChildren().front() ==
            director->getRunningScene()->getDefaultCamera());
    REQUIRE(director->getNextScene() == nullptr);
    REQUIRE(director->getNotificationNode() == nullptr);
    const bool paused = director->isPaused();
    const bool stats = director->isStatsDisplay();
    const bool nextZero = director->isNextDeltaTimeZero();
    const auto before = director->getTotalFrames();
    ax::RefPtr<ax::Image> image;
    size_t vertices = 0;
    size_t batches = 0;
    ax::AutoreleasePool framePool("GhostPresentationRender.frame");
    auto* dispatcher = director->getEventDispatcher();
    auto* listener = dispatcher->addCustomEventListener(ax::Director::EVENT_AFTER_DRAW, [&](ax::EventCustom*) {
        vertices = director->getRenderer()->getDrawnVertices();
        batches = director->getRenderer()->getDrawnBatches();
        if (readback)
            readback->newImage([&image](ax::RefPtr<ax::Image> pixels) { image = std::move(pixels); });
    });
    if (!paused)
        director->pause();
    director->setStatsDisplay(false);
    director->getRenderer()->clearDrawStats();
    director->mainLoop(0.0f);
    dispatcher->removeEventListener(listener);
    if (!paused)
        director->resume();
    director->setStatsDisplay(stats);
    director->setNextDeltaTimeZero(nextZero);
    REQUIRE_EQ(director->getTotalFrames(), before + 1U);
    if (requireDraw)
    {
        REQUIRE_GT(vertices, 0U);
        REQUIRE_GT(batches, 0U);
    }
    if (readback)
        REQUIRE(image.get());
    return image;
}

// 只遍历公开显示树，独立影子、挂件及地图背景不能被当作捕获画布。
std::vector<ax::RenderTexture*> canvases(ax::Node& root)
{
    std::vector<ax::RenderTexture*> result;
    for (auto* child : root.getChildren())
        if (auto* canvas = dynamic_cast<ax::RenderTexture*>(child))
            result.push_back(canvas);
        else
        {
            const auto descendants = canvases(*child);
            result.insert(result.end(), descendants.begin(), descendants.end());
        }
    return result;
}

int32_t ghostClip()
{
    const auto& clips = conf::Config::instance().table<conf::battle::ClipDef>();
    const auto found = std::find_if(clips.begin(), clips.end(), [](const auto& clip) {
        return std::any_of(clip.cues.begin(), clip.cues.end(), [](const auto& cue) {
            return cue.kind == conf::battle::ClipCueKind::Ghost;
        });
    });
    REQUIRE(found != clips.end());
    return found->id;
}

int32_t crazyBuff()
{
    const auto& buffs = conf::Config::instance().table<conf::battle::BuffDef>();
    const auto found = std::find_if(buffs.begin(), buffs.end(), [](const auto& buff) {
        return buff.status == conf::battle::LowerStatus::Lowered &&
               std::any_of(buff.onEnter.begin(), buff.onEnter.end(), [](const auto& op) {
                   return op.kind == conf::battle::BuffOpKind::EnterCrazy &&
                          op.effect == conf::battle::OpEffect::Active;
               });
    });
    REQUIRE(found != buffs.end());
    return found->id;
}

// 夹具只组装视图输入，实际采样、身体、材质和 GPU 都走生产路径，不执行伪造的技能规则。
class PresentationFixture
{
public:
    explicit PresentationFixture(int32_t roleId = 101, bool raw = true)
    {
        sim::WorldSetup setup;
        setup.roomId = 2010101;
        REQUIRE(m_world.init(setup));
        m_world.ecs().singleton<sim::RoomState>().roomId = setup.roomId;
        m_root.setPosition(31, 19);
        m_root.setScale(1.1f, 0.9f);
        m_presenter.setEntityLayer(m_root);
        m_root.onEnter();
        m_entity = addRole(roleId, raw);
        m_presenter.setFollowEntity(m_entity);
        if (!raw)
        {
            FashionAppearance appearance;
            appearance.roleId = roleId;
            REQUIRE(m_presenter.setEntityAppearance(m_entity.value, appearance));
        }
    }

    ~PresentationFixture()
    {
        m_presenter.clear();
        renderFrame();
        m_root.onExit();
    }

    Entity addRole(int32_t roleId, bool raw = true)
    {
        const auto spine = AvatarPaths::resolveRoleSpine(roleId);
        REQUIRE(spine.valid);
        auto& ecs = m_world.ecs();
        const auto entity = ecs.create();
        sim::IdentityComponent identity;
        identity.kind = sim::SpawnKind::Role;
        identity.configId = roleId;
        ecs.add(entity, identity);
        sim::TransformComponent transform;
        transform.position = {Fixed::fromInt(460), {}, Fixed::fromInt(220)};
        ecs.add(entity, transform);
        sim::MotionStateComponent motion;
        motion.motionFile = raw ? "" : AvatarPaths::motionFileFromSpine(spine.skeleton);
        motion.motionName = "stand";
        motion.timeMs = Fixed::fromInt(100);
        ecs.add(entity, motion);
        ecs.add(entity, sim::RoleStateComponent{});
        ecs.add(entity, sim::PauseComponent{});
        ecs.add(entity, sim::ActionTimelineComponent{});
        ecs.add(entity, sim::BuffListComponent{});
        ecs.add(entity, sim::SkillCastComponent{});
        // Crazy 夹具的快照带有实际可用能量，不能以初始 EP=0 表示持续取得的来源。
        sim::HealthComponent health;
        health.maxEp = Fixed::fromInt(1000);
        health.ep = health.maxEp;
        ecs.add(entity, health);
        return entity;
    }

    void clip(bool enabled)
    {
        auto& timeline = m_world.ecs().get<sim::ActionTimelineComponent>(m_entity);
        timeline.clipId = enabled ? ghostClip() : 0;
        timeline.nextCue = 10000;  // 采样不依赖 cue 游标，也不依赖历史事件。
    }

    void crazy(bool acquired)
    {
        auto& list = m_world.ecs().get<sim::BuffListComponent>(m_entity);
        list.instances.clear();
        if (acquired)
        {
            const auto& health = m_world.ecs().get<sim::HealthComponent>(m_entity);
            const auto roleId = m_world.ecs().get<sim::IdentityComponent>(m_entity).configId;
            const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(roleId);
            REQUIRE_GT(health.ep, sim::view::logicDtMs() * role.crazyEpDecayPerMs);
            sim::BuffInstance buff;
            buff.id = crazyBuff();
            buff.serial = 1;
            buff.active = true;
            buff.latched = true;
            list.instances.push_back(buff);
        }
    }

    void present(float delta = 0.0f, float alpha = 1.0f)
    {
        m_presenter.present(m_world, alpha, delta);
        renderFrame();
    }

    void ready()
    {
        present();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (auto* avatar = dynamic_cast<Avatar*>(&body()))
        {
            if (avatar->isReady())
                return;
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            ax::Director::getInstance()->getScheduler()->update(0.0f);
            present();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    ax::Node& body()
    {
        const auto roleId = m_world.ecs().get<sim::IdentityComponent>(m_entity).configId;
        const auto tier = conf::Config::instance().get<conf::battle::RoleDef>(roleId).tier;
        ax::Node* body = nullptr;
        for (auto* child : m_presenter.sharedTierLayer(tier).getChildren())
            if (dynamic_cast<Avatar*>(child) || dynamic_cast<MgSkeletonAnimation*>(child))
            {
                REQUIRE(body == nullptr);
                body = child;
            }
        REQUIRE(body);
        return *body;
    }

    sim::VisualEntityView visual() const
    {
        std::vector<sim::VisualEntityView> views;
        sim::view::collectVisualEntities(m_world, views);
        const auto found = std::find_if(views.begin(), views.end(), [&](const auto& view) {
            return view.entity == m_entity;
        });
        REQUIRE(found != views.end());
        return *found;
    }

    ax::RenderTexture& lastCanvas()
    {
        const auto emitted = canvases(m_root);
        REQUIRE_FALSE(emitted.empty());
        return *emitted.back();
    }

    void nextFrame() { ++m_world.ecs().singleton<sim::WorldClock>().frame; }
    Entity entity() const { return m_entity; }
    sim::World& world() { return m_world; }
    ax::Node& root() { return m_root; }
    AvatarPresenter& presenter() { return m_presenter; }

private:
    ghost_render_test::SceneScope m_scene;  // 包围角色与 GPU 捕获的完整生命周期。
    sim::World m_world;           // 夹具输入在渲染循环中不得被改写。
    ax::Node m_root;              // 非单位祖先变换参与显示角点验证。
    AvatarPresenter m_presenter;  // 正式表现拥有者。
    Entity m_entity;             // 唯一主身体。
};

// 所有颜色比较均读回真实纹理 alpha 和正式残影材质的实际输出，不读取 uniform。
void checkTint(ax::RenderTexture& ghost, const ax::Color3B& color)
{
    const auto captured = renderFrame(&ghost);
    REQUIRE_EQ(captured->getBitPerPixel(), 32);
    const auto size = ghost.getSprite()->getContentSize();
    auto* output = ax::RenderTexture::create(static_cast<int>(std::lround(size.width)),
                                             static_cast<int>(std::lround(size.height)));
    REQUIRE(output);
    auto& sprite = *ghost.getSprite();
    sprite.getTexture()->setAliasTexParameters();
    const ax::Mat4 transform = sprite.getNodeToParentTransform();
    output->beginWithClear(0, 0, 0, 0);
    sprite.visit(ax::Director::getInstance()->getRenderer(), transform.getInversed(), ax::Node::FLAGS_TRANSFORM_DIRTY);
    output->end();
    sprite.setNodeToParentTransform(transform);
    const auto displayed = renderFrame(output, true);
    REQUIRE_EQ(displayed->getDataLen(), captured->getDataLen());
    const std::array<uint8_t, 3> rgb{color.r, color.g, color.b};
    size_t nonempty = 0;
    int maxError = 0;
    for (ssize_t i = 0; i < captured->getDataLen(); i += 4)
    {
        const float alpha = captured->getData()[i + 3] / 255.0f * (sprite.getOpacity() / 255.0f);
        nonempty += alpha > 0.125f ? 1 : 0;
        for (size_t channel = 0; channel < rgb.size(); ++channel)
        {
            const int expected = static_cast<int>(std::lround(rgb[channel] * alpha * alpha));
            maxError = std::max(maxError, std::abs(static_cast<int>(displayed->getData()[i + channel]) - expected));
        }
    }
    CHECK_GT(nonempty, 64U);
    INFO("Expected RGB: ", static_cast<int>(color.r), ",", static_cast<int>(color.g), ",", static_cast<int>(color.b));
    CHECK_LE(maxError, 2);
}

ax::Color3B authoredColor(int32_t roleId)
{
    const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(roleId);
    REQUIRE(role.ghostColor.has_value());
    const auto& rgb = role.ghostColor->rgb;
    return {rgb.r, rgb.g, rgb.b};
}
}  // namespace

TEST_SUITE("GhostPresentationRender")
{
    TEST_CASE("first eligible draw recovers a bound Ghost clip without a historical event")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PresentationFixture fixture;
        fixture.clip(true);
        REQUIRE(fixture.visual().ghostActive);
        REQUIRE(sim::view::worldEvents(fixture.world()).empty());
        fixture.present();
        REQUIRE_EQ(canvases(fixture.root()).size(), 1U);
        checkTint(fixture.lastCanvas(), ax::Color3B(0, 47, 127));
        sim::PresentationEvent event;
        event.entity = fixture.entity();
        event.payload = sim::Ghost{Fixed{}};
        fixture.presenter().consumeVisualEffect(event);
        fixture.present(0.121f);
        CHECK_EQ(canvases(fixture.root()).size(), 2U);
        fixture.clip(false);
        event.payload = sim::Ghost{Fixed::fromInt(-1)};
        fixture.presenter().consumeVisualEffect(event);
        fixture.present(0.121f);
        CHECK_EQ(canvases(fixture.root()).size(), 2U);
    }

    TEST_CASE("clip and actually acquired Crazy overlap without losing the surviving source")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PresentationFixture fixture;
        fixture.clip(true);
        fixture.crazy(true);
        fixture.present();
        fixture.clip(false);
        REQUIRE(fixture.visual().ghostActive);
        fixture.present(0.121f);
        CHECK_EQ(canvases(fixture.root()).size(), 2U);
        fixture.clip(true);
        fixture.crazy(false);
        REQUIRE(fixture.visual().ghostActive);
        fixture.present(0.121f);
        CHECK_EQ(canvases(fixture.root()).size(), 3U);
        fixture.clip(false);
        fixture.world().ecs().get<sim::SkillCastComponent>(fixture.entity()).crazy = true;
        REQUIRE_FALSE(fixture.visual().ghostActive);
        fixture.present(0.121f);
        CHECK_EQ(canvases(fixture.root()).size(), 3U);
        checkTint(fixture.lastCanvas(), ax::Color3B(0, 47, 127));
    }

    TEST_CASE("freeze and static pause both sampling and phase while emitted trails continue fading")
    {
        bool timeStop = false;
        SUBCASE("hit freeze") {}
        SUBCASE("static time stop") { timeStop = true; }
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PresentationFixture fixture;
        fixture.clip(true);
        auto& pause = fixture.world().ecs().get<sim::PauseComponent>(fixture.entity());
        pause.paused = true;
        fixture.present(0.5f);
        CHECK(canvases(fixture.root()).empty());
        pause = {};
        fixture.present();
        auto* first = &fixture.lastCanvas();
        pause.paused = true;
        (timeStop ? pause.staticMs : pause.freezeMs) = Fixed::fromInt(1000);
        REQUIRE(fixture.visual().ghostSamplingPaused);
        fixture.present(0.125f);
        REQUIRE_EQ(canvases(fixture.root()).size(), 1U);
        CHECK_EQ(first->getSprite()->getOpacity(), 191);
        fixture.present(0.125f);
        CHECK_EQ(first->getSprite()->getOpacity(), 127);
        pause = {};
        fixture.present(0.119f);
        CHECK_EQ(canvases(fixture.root()).size(), 1U);
        fixture.present(0.002f);
        REQUIRE_EQ(canvases(fixture.root()).size(), 2U);
        checkTint(fixture.lastCanvas(), ax::Color3B(0, 47, 127));
    }

    TEST_CASE("zero action rate and a blocking boss warning do not freeze Ghost cadence")
    {
        bool warning = false;
        SUBCASE("zero action rate") {}
        SUBCASE("blocking boss warning") { warning = true; }
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PresentationFixture fixture;
        fixture.clip(true);
        if (warning)
        {
            auto& state = fixture.world().ecs().singleton<sim::RoomState>().warning;
            state.phase = sim::BossWarningPhase::BossBlocking;
            state.startFrame = fixture.world().frame();
            state.durationFrames = 180;
            fixture.nextFrame();
            REQUIRE(sim::view::readBossWarning(fixture.world()).blocking);
        }
        else
            fixture.world().ecs().get<sim::MotionStateComponent>(fixture.entity()).rate = {};
        REQUIRE_FALSE(fixture.visual().ghostSamplingPaused);
        fixture.present();
        fixture.present(0.121f);
        REQUIRE_EQ(canvases(fixture.root()).size(), 2U);
        checkTint(fixture.lastCanvas(), ax::Color3B(0, 47, 127));
    }

    TEST_CASE("off and on reconciliation resumes the old interval and one update emits at most one capture")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PresentationFixture fixture;
        fixture.clip(true);
        fixture.present();
        fixture.present(0.05f);
        fixture.clip(false);
        fixture.present(0.2f);
        fixture.clip(true);
        fixture.present();
        REQUIRE_EQ(canvases(fixture.root()).size(), 1U);
        fixture.present(0.069f);
        CHECK_EQ(canvases(fixture.root()).size(), 1U);
        fixture.present(0.002f);
        CHECK_EQ(canvases(fixture.root()).size(), 2U);
        fixture.present(0.7f);
        REQUIRE_EQ(canvases(fixture.root()).size(), 1U);
        checkTint(fixture.lastCanvas(), ax::Color3B(0, 47, 127));
    }

    TEST_CASE("forecast placement ignores configured body offsets and rejection shake in both facings")
    {
        REQUIRE(ensureResources());
        const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(101);
        REQUIRE(role.ghostColor.has_value());
        test::ScopedConfigOverride<conf::battle::RoleDef> bodyOffset(role);
        bodyOffset.value().spineRelativePosition = {19, 23, -11};
        for (const int facing : {1, -1})
        {
            ax::AutoreleasePool pool;
            PresentationFixture fixture(role.id);
            fixture.ready();
            auto& transform = fixture.world().ecs().get<sim::TransformComponent>(fixture.entity());
            transform.position = {Fixed::fromInt(580), {}, Fixed::fromInt(260)};
            transform.towardX = facing;
            fixture.nextFrame();
            sim::PresentationEvent rejected;
            rejected.entity = fixture.entity();
            rejected.payload = sim::CastRejected{sim::InputKey::Attack};
            fixture.presenter().consumeVisualEffect(rejected);
            fixture.clip(true);
            fixture.present(0.02f, 0.25f);
            auto& canvas = fixture.lastCanvas();
            auto& sprite = *canvas.getSprite();
            CHECK(sprite.getAnchorPoint() == ax::Vec2(0.5f, 0));
            CHECK_EQ(sprite.getPositionX(), doctest::Approx(490.0f));
            CHECK_EQ(sprite.getPositionY(), doctest::Approx(230.0f));
            CHECK_EQ(canvas.getLocalZOrder(), -231);
            CHECK_EQ(sprite.getScaleX(), doctest::Approx(static_cast<float>(facing)));
            const auto offset = [&](size_t axis) {
                return axis < role.spineRelativePosition.size() ? role.spineRelativePosition[axis] : 0;
            };
            CHECK_EQ(fixture.body().getPositionX(), doctest::Approx(490.0f - 4.0f + facing * offset(0)));
            CHECK_EQ(fixture.body().getPositionY(), doctest::Approx(230.0f + offset(1) + offset(2)));
            const auto displayed = canvas.getNodeToWorldTransform() * sprite.getNodeToParentTransform();
            ax::Vec3 actual;
            displayed.transformPoint(ax::Vec3(sprite.getContentSize().width * 0.5f, 0, 0), &actual);
            const auto expected = canvas.getParent()->convertToWorldSpace({490, 230});
            CHECK_EQ(actual.x, doctest::Approx(expected.x));
            CHECK_EQ(actual.y, doctest::Approx(expected.y));
            checkTint(canvas, authoredColor(role.id));
        }
    }

    TEST_CASE("authored class and audited nonclass colors reach actual Ghost pixels")
    {
        REQUIRE(ensureResources());
        CharacterClass cls = CharacterClass::kSwordman;
        ax::Color3B expected(0, 47, 127);
        bool nonclass = false;
        SUBCASE("class one blue") {}
        SUBCASE("class two purple") { cls = CharacterClass::kRanger; expected = {102, 51, 204}; }
        SUBCASE("class four violet") { cls = CharacterClass::kMage; expected = {160, 20, 255}; }
        SUBCASE("audited nonclass white") { nonclass = true; expected = ax::Color3B::WHITE; }
        int32_t roleId = 0;
        if (nonclass)
        {
            const auto& roles = conf::Config::instance().table<conf::battle::RoleDef>();
            const auto found = std::find_if(roles.begin(), roles.end(), [](const auto& role) {
                return role.ghostColor && !character_class::fromRoleId(role.id) &&
                       role.ghostColor->rgb.r == 255 && role.ghostColor->rgb.g == 255 && role.ghostColor->rgb.b == 255;
            });
            REQUIRE(found != roles.end());
            roleId = found->id;
        }
        else
        {
            const auto role = character_class::defaultRoleId(cls);
            REQUIRE(role.has_value());
            roleId = *role;
        }
        REQUIRE(authoredColor(roleId) == expected);
        ax::AutoreleasePool pool;
        PresentationFixture fixture(roleId);
        fixture.clip(true);
        fixture.present();
        checkTint(fixture.lastCanvas(), expected);
    }

    TEST_CASE("external color override survives appearance refresh and forward map release until explicitly cleared")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PresentationFixture fixture(101, false);
        CHECK_FALSE(fixture.presenter().setEntityGhostColor(fixture.entity().value, ax::Color3B(250, 163, 46)));
        fixture.ready();
        const ax::Color3B orange(250, 163, 46);
        REQUIRE(fixture.presenter().setEntityGhostColor(fixture.entity().value, orange));
        fixture.clip(true);
        fixture.present();
        auto* old = &fixture.lastCanvas();
        checkTint(*old, orange);
        FashionAppearance appearance;
        appearance.roleId = 101;
        REQUIRE(fixture.presenter().setEntityAppearance(fixture.entity().value, appearance));
        fixture.present(0.121f);
        checkTint(fixture.lastCanvas(), orange);
        REQUIRE(fixture.presenter().setEntityGhostColor(fixture.entity().value, std::nullopt));
        fixture.present(0.121f);
        checkTint(fixture.lastCanvas(), ax::Color3B(0, 47, 127));
        checkTint(*old, orange);
        REQUIRE(fixture.presenter().setEntityGhostColor(fixture.entity().value, orange));
        fixture.presenter().releaseMapNodes(true);
        fixture.presenter().setEntityLayer(fixture.root());
        fixture.ready();
        fixture.present(0.121f);
        checkTint(fixture.lastCanvas(), orange);
    }

    TEST_CASE("identity replacement despawn and a new handle cannot inherit a previous Ghost override")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PresentationFixture fixture;
        fixture.ready();
        REQUIRE(fixture.presenter().setEntityGhostColor(fixture.entity().value, ax::Color3B(250, 163, 46)));
        fixture.clip(true);
        fixture.present();
        auto* old = &fixture.lastCanvas();
        const auto replacement = character_class::defaultRoleId(CharacterClass::kRanger);
        REQUIRE(replacement.has_value());
        fixture.world().ecs().get<sim::IdentityComponent>(fixture.entity()).configId = *replacement;
        fixture.nextFrame();
        fixture.present();
        checkTint(fixture.lastCanvas(), ax::Color3B(102, 51, 204));
        checkTint(*old, ax::Color3B(250, 163, 46));
        const auto removed = fixture.entity();
        fixture.world().ecs().destroy(removed);
        fixture.world().ecs().flushDestroyed();
        fixture.present();
        CHECK_FALSE(fixture.presenter().setEntityGhostColor(removed.value, ax::Color3B::WHITE));
        const auto next = fixture.addRole(101);
        REQUIRE(next != removed);
        fixture.world().ecs().get<sim::ActionTimelineComponent>(next).clipId = ghostClip();
        fixture.present();
        checkTint(fixture.lastCanvas(), ax::Color3B(0, 47, 127));
        REQUIRE(fixture.presenter().setEntityGhostColor(next.value, ax::Color3B(250, 163, 46)));
        fixture.present(0.121f);
        checkTint(fixture.lastCanvas(), ax::Color3B(250, 163, 46));
        fixture.presenter().clear();
        CHECK_FALSE(fixture.presenter().setEntityGhostColor(next.value, ax::Color3B::WHITE));
        fixture.presenter().setEntityLayer(fixture.root());
        fixture.present();
        checkTint(fixture.lastCanvas(), ax::Color3B(0, 47, 127));
    }

    TEST_CASE("WorldPresenter carries only the Ghost phase across forward room entries for the same identity")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PresentationFixture fixture;
        fixture.clip(true);
        auto& world = fixture.world();
        auto& frame = world.ecs().singleton<sim::WorldClock>().frame;
        frame = 10;
        ax::Node root;
        WorldPresenter presenter(root);
        presenter.setFollowEntity(fixture.entity());
        const auto publish = [&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            for (;;)
            {
                const auto status = presenter.presentEvents({}, world, 1.0f, 0.0f);
                renderFrame();
                if (status == PresentationStatus::Presented)
                    break;
                REQUIRE(status == PresentationStatus::Preparing);
                REQUIRE(std::chrono::steady_clock::now() < deadline);
                ax::Director::getInstance()->getScheduler()->update(0.0f);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            REQUIRE(presenter.publishedIdentity() == sim::view::readMapPresentation(world));
        };
        const auto advance = [&](float delta) {
            const auto status = presenter.presentEvents({}, world, 1.0f, delta);
            renderFrame();
            REQUIRE(status == PresentationStatus::Presented);
        };
        publish();
        const auto initial = canvases(root);
        REQUIRE_EQ(initial.size(), 1U);
        ax::RefPtr<ax::RenderTexture> old(initial.front());
        advance(0.050f);
        REQUIRE(canvases(root) == initial);
        const auto revision = presenter.publishedRevision();

        // 只组装目标快照，候选创建、时钟交接与旧树清理均由正式表现入口执行。
        const auto enter = [&](bool sameKey) {
            const auto before = sim::view::readMapPresentation(world);
            const auto& rooms = conf::Config::instance().table<conf::RoomConfig>();
            const auto target = std::find_if(rooms.begin(), rooms.end(), [&](const auto& room) {
                return room.id != before.roomId && !room.mapKey.empty() && (room.mapKey == before.mapKey) == sameKey;
            });
            REQUIRE(target != rooms.end());
            auto& region = world.ecs().singleton<sim::MapRegion>();
            region.mapKey = target->mapKey;
            REQUIRE(region.load(target->mapKey.ends_with(".layer") ? target->mapKey
                                                                   : "/mugen/map/" + target->mapKey + ".layer"));
            region.enteredFrame = ++frame;
            world.ecs().singleton<sim::RoomState>().roomId = target->id;
        };
        bool continuous = false;
        SUBCASE("forward same map") { enter(true); continuous = true; }
        SUBCASE("forward different map") { enter(false); continuous = true; }
        SUBCASE("rewound world frame") { --frame; }
        SUBCASE("explicit same frame resync") { presenter.resetPortalDeniedPresentation(); }
        SUBCASE("forward same handle with a different role")
        {
            enter(true);
            const auto replacement = character_class::defaultRoleId(CharacterClass::kRanger);
            REQUIRE(replacement.has_value());
            world.ecs().get<sim::IdentityComponent>(fixture.entity()).configId = *replacement;
        }
        REQUIRE(fixture.visual().ghostActive);
        publish();
        REQUIRE_EQ(presenter.publishedRevision(), revision + 1);
        CHECK(old->getParent() == nullptr);
        if (continuous)
        {
            CHECK(canvases(root).empty());
            advance(0.069f);
            CHECK(canvases(root).empty());
            advance(0.002f);
        }
        const auto fresh = canvases(root);
        REQUIRE_EQ(fresh.size(), 1U);
        CHECK(fresh.front() != old.get());
        CHECK_EQ(fresh.front()->getSprite()->getOpacity(), 255);
        checkTint(*fresh.front(), authoredColor(world.ecs().get<sim::IdentityComponent>(fixture.entity()).configId));
    }

    TEST_CASE("empty event batches restore Ghost from clones and backwards snapshots without replaying facts")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PresentationFixture fixture;
        fixture.clip(true);
        fixture.world().ecs().singleton<sim::WorldClock>().frame = 10;
        sim::World authority = fixture.world().clone();
        REQUIRE(sim::view::worldEvents(authority).empty());
        ByteBuffer active;
        authority.serialize(active);
        ax::Node root;
        WorldPresenter presenter(root);
        presenter.setFollowEntity(fixture.entity());
        presenter.presentEvents({}, authority, 1.0f, 0.0f);
        auto emitted = canvases(root);
        REQUIRE_EQ(emitted.size(), 1U);
        checkTint(*emitted.front(), ax::Color3B(0, 47, 127));
        authority.ecs().singleton<sim::WorldClock>().frame = 20;
        presenter.presentEvents({}, authority, 1.0f, 0.121f);
        renderFrame();
        active.resetPosition();
        REQUIRE(authority.deserialize(active));
        presenter.presentEvents({}, authority, 1.0f, 0.0f);
        emitted = canvases(root);
        REQUIRE_EQ(emitted.size(), 1U);
        checkTint(*emitted.front(), ax::Color3B(0, 47, 127));
        authority.ecs().get<sim::ActionTimelineComponent>(fixture.entity()).clipId = 0;
        authority.ecs().singleton<sim::WorldClock>().frame = 9;
        presenter.presentEvents({}, authority, 1.0f, 0.0f);
        CHECK(canvases(root).empty());
        renderFrame();
    }
}

#endif
