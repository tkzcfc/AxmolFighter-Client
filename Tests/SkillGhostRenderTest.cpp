#include "doctest/doctest.h"
#include "mugen/sim/town/TownCommands.h"

#include "mugen/render/battle/AvatarPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "GhostRenderScene.h"
#    include "mugen/avatar/AvatarAccessoryRules.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/ReflectedConfig.h"

#    include <algorithm>
#    include <array>
#    include <chrono>
#    include <cmath>
#    include <string>
#    include <thread>
#    include <type_traits>
#    include <utility>
#    include <vector>

namespace
{
using namespace mugen;

constexpr const char* kSkeleton = "/mugen/spine/hero/rw_newzhujue_lishihe.skel";
constexpr int kPoseMs = 100;

// 控制台入口也使用正式图形设备、配置、合并图集和动作资源。
bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("SkillGhostRender", ax::Rect(0, 0, 1136, 640));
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

// 空场景只有默认相机，绘制统计只包含待执行的正式离屏捕获。
struct RenderedFrame
{
    bool began = false;
    bool imageReceived = false;
    size_t batches = 0;
    size_t vertices = 0;
    ax::RefPtr<ax::Image> image;
};

// 公开主循环提交完整帧；after-draw 在绘制完成后请求读回，Metal 在帧结束等待 GPU。
RenderedFrame renderFrame(ax::RenderTexture* readback = nullptr)
{
    auto* director = ax::Director::getInstance();
    auto* renderer = director->getRenderer();
    auto* dispatcher = director->getEventDispatcher();
    // 默认相机来自真实空场景；独立角色树、通知或 FPS 标签不能混入捕获统计。
    REQUIRE(director->isValid());
    REQUIRE(director->getRunningScene());
    REQUIRE(director->getRunningScene()->getDefaultCamera());
    REQUIRE_EQ(director->getRunningScene()->getChildrenCount(), 1U);
    REQUIRE(director->getRunningScene()->getChildren().front() ==
            director->getRunningScene()->getDefaultCamera());
    REQUIRE(director->getNextScene() == nullptr);
    REQUIRE(director->getNotificationNode() == nullptr);
    const bool wasPaused = director->isPaused();
    const bool displayedStats = director->isStatsDisplay();
    const bool nextDeltaTimeZero = director->isNextDeltaTimeZero();
    const auto previousFrames = director->getTotalFrames();
    RenderedFrame frame;

    // mainLoop 清空当前池；捕获源与画布的临时引用必须留在用例的外层池直到显式 clear。
    ax::AutoreleasePool framePool("SkillGhostRender.frame");
    auto* afterDraw = dispatcher->addCustomEventListener(ax::Director::EVENT_AFTER_DRAW, [&](ax::EventCustom*) {
        frame.batches = renderer->getDrawnBatches();
        frame.vertices = renderer->getDrawnVertices();
        if (readback)
            readback->newImage([&frame](ax::RefPtr<ax::Image> image) {
                frame.imageReceived = true;
                frame.image = std::move(image);
            });
    });
    director->setStatsDisplay(false);
    if (!wasPaused)
        director->pause();
    renderer->clearDrawStats();
    // 暂停使 Scheduler 完全不执行；零 delta 也不成为角色/挂件的额外时间来源。
    director->mainLoop(0.0f);
    frame.began = director->getTotalFrames() == previousFrames + 1U;
    dispatcher->removeEventListener(afterDraw);
    if (!wasPaused)
        director->resume();
    director->setStatsDisplay(displayedStats);
    director->setNextDeltaTimeZero(nextDeltaTimeZero);
    return frame;
}

// 实际提交绘制并读回 RGBA，既用于原始身体，也用于经过残影材质与混合的输出。
std::vector<uint8_t> renderedPixels(ax::RenderTexture& canvas)
{
    const auto frame = renderFrame(&canvas);
    REQUIRE(frame.began);
    REQUIRE_GT(frame.batches, 0U);
    REQUIRE_GT(frame.vertices, 0U);
    REQUIRE(frame.imageReceived);
    REQUIRE(frame.image.get());
    auto& image = *frame.image;
    REQUIRE(image.hasAlpha());
    REQUIRE_EQ(image.getBitPerPixel(), 32);
    const size_t pixels = static_cast<size_t>(image.getWidth()) * image.getHeight();
    REQUIRE_GT(pixels, 0U);
    REQUIRE_GE(image.getDataLen(), static_cast<ssize_t>(pixels * 4));
    return {image.getData(), image.getData() + pixels * 4};
}

// 原始捕获必须有真实身体像素与透明区域，不能把空画布当作成功。
std::vector<uint8_t> capturedPixels(ax::RenderTexture& canvas)
{
    auto rgba = renderedPixels(canvas);
    size_t opaque = 0;
    size_t transparent = 0;
    for (size_t i = 0; i < rgba.size(); i += 4)
    {
        opaque += rgba[i + 3] > 32 ? 1 : 0;
        transparent += rgba[i + 3] == 0 ? 1 : 0;
    }
    CHECK_GT(opaque, 64U);
    CHECK_GT(transparent, 0U);
    return rgba;
}

// 朝向等价性只比较原始 alpha，不对最终残影的默认色调作等价性断言。
std::vector<uint8_t> capturedAlpha(ax::RenderTexture& canvas)
{
    const auto rgba = capturedPixels(canvas);
    std::vector<uint8_t> alpha(rgba.size() / 4);
    for (size_t i = 0; i < alpha.size(); ++i)
        alpha[i] = rgba[i * 4 + 3];
    return alpha;
}

// 非零底色同时检验加法目标因子，逐像素对照不能被普通 alpha 混合蒙混通过。
constexpr std::array<uint8_t, 4> kGhostBackground = {7, 11, 13, 17};

// 保留正式 sprite 的材质、透明度和混合；仅把本地放置抵消后平移到验证画布的区域。
void visitGhostSprite(ax::RenderTexture& ghost, float x)
{
    auto& sprite = *ghost.getSprite();
    sprite.getTexture()->setAliasTexParameters();
    const ax::Mat4 transform = sprite.getNodeToParentTransform();
    ax::Mat4 offset;
    ax::Mat4::createTranslation(x, 0.0f, 0.0f, &offset);
    sprite.visit(ax::Director::getInstance()->getRenderer(), offset * transform.getInversed(),
                  ax::Node::FLAGS_TRANSFORM_DIRTY);
    sprite.setNodeToParentTransform(transform);
}

// 真实身体纹理逐纹素采样，排除缩放插值造成的误差；不替换材质或像素。
std::vector<uint8_t> compositedGhostPixels(ax::RenderTexture& ghost)
{
    const auto& sprite = *ghost.getSprite();
    const auto size = sprite.getContentSize();
    auto* output = ax::RenderTexture::create(static_cast<int>(std::lround(size.width)),
                                             static_cast<int>(std::lround(size.height)));
    REQUIRE(output);
    output->beginWithClear(kGhostBackground[0] / 255.0f, kGhostBackground[1] / 255.0f,
                           kGhostBackground[2] / 255.0f, kGhostBackground[3] / 255.0f);
    visitGhostSprite(ghost, 0.0f);
    output->end();
    return renderedPixels(*output);
}

// Shader 输出 (C*A,A)，SRC_ALPHA/ONE 再乘 A；RGBA8 的读取与混合允许两级量化误差。
void checkGhostFormula(const std::vector<uint8_t>& captured, const std::vector<uint8_t>& composited,
                        const ax::Color3B& color, uint8_t opacity)
{
    REQUIRE_EQ(composited.size(), captured.size());
    const std::array<uint8_t, 4> channels = {color.r, color.g, color.b, 255};
    int maxError = 0;
    size_t outsideTolerance = 0;
    for (size_t i = 0; i < captured.size(); i += 4)
    {
        const float alpha = (captured[i + 3] / 255.0f) * (opacity / 255.0f);
        for (size_t channel = 0; channel < channels.size(); ++channel)
        {
            const int expected = static_cast<int>(std::lround(
                std::min(255.0f, kGhostBackground[channel] + channels[channel] * alpha * alpha)));
            const int error = std::abs(static_cast<int>(composited[i + channel]) - expected);
            maxError = std::max(maxError, error);
            outsideTolerance += error > 2 ? 1 : 0;
        }
    }
    INFO("RGB: ", static_cast<int>(color.r), ",", static_cast<int>(color.g), ",", static_cast<int>(color.b),
         ", opacity: ", static_cast<int>(opacity), ", maximum RGBA byte error: ", maxError);
    CHECK_LE(maxError, 2);
    CHECK_EQ(outsideTolerance, 0U);
}

// 纯色标记来自真实 DrawNode，统计原始像素而非依赖分配画布或回调次数。
size_t magentaPixels(const std::vector<uint8_t>& rgba)
{
    size_t count = 0;
    for (size_t i = 0; i < rgba.size(); i += 4)
        if (rgba[i] > 250 && rgba[i + 1] < 5 && rgba[i + 2] > 250 && rgba[i + 3] > 250)
            ++count;
    return count;
}

// 仅按公开节点类型查找正式画布，不依据私有缓存或测试标记。
std::vector<ax::RenderTexture*> canvases(ax::Node& parent)
{
    std::vector<ax::RenderTexture*> result;
    for (auto* child : parent.getChildren())
        if (auto* canvas = dynamic_cast<ax::RenderTexture*>(child))
            result.push_back(canvas);
    return result;
}

// 从真实身体读取轨道和包围盒，挂件层不能被误认成身体。
MgSkeletonAnimation& bodySkeleton(Avatar& avatar)
{
    MgSkeletonAnimation* body = nullptr;
    for (auto* child : avatar.getChildren())
        if (child->getLocalZOrder() == AvatarAccessoryRules::kBodyZOrder)
            if (auto* skeleton = dynamic_cast<MgSkeletonAnimation*>(child))
            {
                REQUIRE(body == nullptr);
                body = skeleton;
            }
    REQUIRE(body);
    return *body;
}

// 使用真实 Ghost 片段作公开视图的输入，不改写共享配置也不伪造事件历史。
int32_t ghostClip(const std::string& motion)
{
    const auto& clips = conf::Config::instance().table<conf::battle::ClipDef>();
    const auto found = std::find_if(clips.begin(), clips.end(), [&](const auto& clip) {
        const auto name = std::visit([](const auto& value) -> std::string {
            if constexpr (std::is_same_v<std::decay_t<decltype(value)>, std::string>)
                return value;
            else
                return std::to_string(value);
        }, clip.motion);
        return name == motion && std::any_of(clip.cues.begin(), clip.cues.end(), [](const auto& cue) {
            return cue.kind == conf::battle::ClipCueKind::Ghost;
        });
    });
    REQUIRE(found != clips.end());
    return found->id;
}

// 身体来源于正式出生与 Presenter；显式外观避免依赖测试进程不存在的会话。
class GhostFixture
{
public:
    GhostFixture()
    {
        sim::WorldSetup setup;
        setup.mode = sim::WorldMode::Town;
        setup.roomId = 41;
        sim::PlayerSetup player;
        player.slot         = 0;
        player.roleId       = 101;
        player.level        = 1;
        player.clickRunMode = sim::ClickRunMode::Run;
        setup.players.push_back(player);
        REQUIRE(m_world.init(setup));
        m_entity = sim::town::spawnTownRole(
            m_world, 101, 1, {Fixed::fromInt(460), Fixed::fromInt(80), Fixed::fromInt(220)}, 1, 0);
        REQUIRE_NE(m_entity.value, 0U);
        m_root.setPosition(31.0f, 19.0f);
        m_root.setScale(1.1f, 0.9f);
        m_presenter.setEntityLayer(m_root);
        m_presenter.setFollowEntity(m_entity);
        FashionAppearance appearance;
        appearance.roleId = 101;
        REQUIRE(m_presenter.setEntityAppearance(m_entity.value, appearance));
        m_root.onEnter();
        present(0.0f);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!avatar().isReady())
        {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            ax::Director::getInstance()->getScheduler()->update(0.0f);
            present(0.0f);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE_FALSE(avatar().phantomDesc().has_value());
        REQUIRE(bodySkeleton(avatar()).isDataExclusive());
        REQUIRE_GE(avatar().getChildrenCount(), 2U);
    }

    ~GhostFixture()
    {
        m_presenter.clear();
        renderFrame();
        m_root.onExit();
    }

    // 仅改变测试输入的姿态事实；Presenter 仍通过正式只读视图接收它们。
    void pose(const char* animation, int facing = 1, int x = 460)
    {
        auto& motion = m_world.ecs().get<sim::MotionStateComponent>(m_entity);
        motion.motionName = animation;
        motion.entryId.clear();
        motion.timeMs = Fixed::fromInt(kPoseMs);
        motion.loop = false;
        auto& transform = m_world.ecs().get<sim::TransformComponent>(m_entity);
        transform.position.x = Fixed::fromInt(x);
        transform.towardX = facing;
        transform.vectorZ = Fixed::fromInt(-1);
        m_world.ecs().get<sim::RoleStateComponent>(m_entity).state = sim::RoleStateId::Attack;
        ++m_world.ecs().singleton<sim::WorldClock>().frame;
        if (m_ghostActive)
            ghost(true);
    }

    void present(float delta) { m_presenter.present(m_world, 1.0f, delta); }

    // 只改变真实片段绑定；Presenter 必须从当前视图恢复持续状态。
    void ghost(bool active)
    {
        m_ghostActive = active;
        auto& timeline = m_world.ecs().get<sim::ActionTimelineComponent>(m_entity);
        timeline.clipId = active ? ghostClip(m_world.ecs().get<sim::MotionStateComponent>(m_entity).motionName) : 0;
    }

    GhostPlacement placement() const
    {
        const auto& transform = m_world.ecs().get<sim::TransformComponent>(m_entity);
        const auto& position = transform.position;
        return {{position.x.toFloatForRender(), (position.y + position.z).toFloatForRender()},
                position.z.toFloatForRender(), static_cast<float>(transform.towardX)};
    }

    void clearEffects()
    {
        ghost(false);
        armor(false);
        m_presenter.invalidateContinuousEffects();
    }

    // 通过已合闩实例提供当前描边事实，不再依赖历史事件开关。
    void armor(bool enabled)
    {
        auto& instances = m_world.ecs().get<sim::BuffListComponent>(m_entity).instances;
        if (!enabled)
        {
            instances.clear();
            return;
        }
        const auto& rows = conf::Config::instance().table<conf::battle::BuffDef>();
        const auto found = std::find_if(rows.begin(), rows.end(), [](const auto& def) {
            return std::any_of(def.persistent.begin(), def.persistent.end(), [](const auto& op) {
                return op.kind == conf::battle::BuffOpKind::Visual &&
                       op.visual == conf::battle::VisualKind::SuperArmorOutline;
            });
        });
        REQUIRE(found != rows.end());
        instances = {sim::BuffInstance{.serial = 1, .id = found->id, .active = true, .latched = true}};
    }

    Avatar& avatar()
    {
        const auto tier = conf::Config::instance().get<conf::battle::RoleDef>(101).tier;
        Avatar* body = nullptr;
        for (auto* child : m_presenter.sharedTierLayer(tier).getChildren())
            if (auto* avatar = dynamic_cast<Avatar*>(child))
            {
                REQUIRE(body == nullptr);
                body = avatar;
            }
        REQUIRE(body);
        return *body;
    }

    sim::World& world() { return m_world; }
    AvatarPresenter& presenter() { return m_presenter; }

private:
    ghost_render_test::SceneScope m_scene;  // 先建立默认相机，最后才恢复前一个场景。
    sim::World m_world;           // 渲染循环不能改写的模拟输入。
    ax::Node m_root;              // 非单位父变换可暴露误用世界坐标的捕获。
    AvatarPresenter m_presenter;  // 角色、挂件和残影都由正式入口管理。
    Entity m_entity;             // 唯一的真实角色句柄。
    bool m_ghostActive = false;  // 夹具当前绑定片段的开关意图。
};

// 验证四角在共同父层与世界空间都重合，同时保留角色本地包围盒的原点。
void checkPlacement(ax::RenderTexture& canvas, Avatar& avatar, const ax::Rect& bounds,
                    const GhostPlacement& forecast)
{
    REQUIRE(canvas.getParent() == avatar.getParent());
    CHECK(canvas.getPosition() == ax::Vec2::ZERO);
    CHECK_EQ(canvas.getScaleX(), doctest::Approx(1.0f));
    CHECK_EQ(canvas.getScaleY(), doctest::Approx(1.0f));
    CHECK_EQ(canvas.getLocalZOrder(), -static_cast<int>(std::floor(forecast.depth)) - 1);
    auto* sprite = canvas.getSprite();
    REQUIRE(sprite->getParent() == nullptr);
    CHECK(sprite->getAnchorPoint() == ax::Vec2(0.5f, 0.0f));
    CHECK_EQ(sprite->getPositionX(), doctest::Approx(forecast.position.x));
    CHECK_EQ(sprite->getPositionY(), doctest::Approx(forecast.position.y));
    CHECK_EQ(sprite->getScaleX(), doctest::Approx(forecast.towardX));
    CHECK_EQ(sprite->getContentSize().width, doctest::Approx(std::ceil(bounds.size.width)));
    CHECK_EQ(sprite->getContentSize().height, doctest::Approx(std::ceil(bounds.size.height)));
    // RenderTexture 持有无父节点的 sprite，visit 显式传入画布矩阵，再乘 sprite 的本地变换。
    const auto displayedTransform = canvas.getNodeToWorldTransform() * sprite->getNodeToParentTransform();
    const std::array<ax::Vec2, 4> corners = {
        {{0, 0}, {bounds.size.width, 0}, {0, bounds.size.height}, {bounds.size.width, bounds.size.height}}};
    for (const auto& corner : corners)
    {
        ax::Vec3 actual;
        displayedTransform.transformPoint(ax::Vec3(corner.x, corner.y, 0.0f), &actual);
        const auto expected = canvas.getParent()->convertToWorldSpace(
            {forecast.position.x + forecast.towardX * (corner.x - std::ceil(bounds.size.width) * 0.5f),
             forecast.position.y + corner.y});
        CHECK_EQ(actual.x, doctest::Approx(expected.x));
        CHECK_EQ(actual.y, doctest::Approx(expected.y));
    }
}

// 同一真实姿态左右翻转后，纹理仍为相同的本地身体，镜像只在显示画布上应用一次。
void checkActorCapture(const char* animation)
{
    REQUIRE(ensureResources());
    FashionAppearance appearance;
    appearance.roleId = 101;
    AvatarDesc desc;
    REQUIRE(FashionResolver::resolve(appearance, desc));
    REQUIRE_EQ(desc.skeleton, kSkeleton);
    REQUIRE_GT(desc.accessory(AvatarAccessorySlot::kWeapon), 0);
    const auto* motions = AvatarAssetCache::getInstance()->getMotionMap(desc.motionFile);
    REQUIRE(motions);
    const auto* motion = motions->findMotion(animation);
    REQUIRE(motion);
    REQUIRE_GT(motion->durationMs(), kPoseMs);
    REQUIRE_EQ(motion->clipCount(), 1U);
    REQUIRE_EQ(motion->clipAtIndex(0)->source, animation);

    ax::AutoreleasePool pool;
    GhostFixture fixture;
    std::vector<uint8_t> rightAlpha;
    for (const int facing : {1, -1})
    {
        INFO("Animation: ", animation, ", facing: ", facing);
        fixture.pose(animation, facing);
        fixture.present(0.0f);
        auto& avatar = fixture.avatar();
        auto& body = bodySkeleton(avatar);
        REQUIRE_EQ(std::string(body.getCurrent().animationName()), animation);
        REQUIRE_EQ(avatar.getCurrentTimeMs(), kPoseMs);
        REQUIRE(canvases(*avatar.getParent()).empty());
        const auto idle = renderFrame();
        REQUIRE(idle.began);
        CHECK_EQ(idle.vertices, 0U);
        const auto bounds = avatar.localSkeletonBounds();
        REQUIRE_GT(bounds.size.width, 1.0f);
        REQUIRE_GT(bounds.size.height, 1.0f);
        const auto position = avatar.getPosition();
        fixture.ghost(true);
        const auto hash = fixture.world().hash();
        fixture.present(0.0f);
        const auto emitted = canvases(*avatar.getParent());
        REQUIRE_EQ(emitted.size(), 1U);
        checkPlacement(*emitted.front(), avatar, bounds, fixture.placement());
        const auto alpha = capturedAlpha(*emitted.front());
        // 精确重放身体在 (width/2,0) 的源采样；故意保留侧边及脚底以下的裁切。
        auto* reference = ax::RenderTexture::create(static_cast<int>(std::ceil(bounds.size.width)),
                                                    static_cast<int>(std::ceil(bounds.size.height)));
        REQUIRE(reference);
        ax::Mat4 origin;
        ax::Mat4::createTranslation(bounds.size.width * 0.5f - body.getPositionX(), -body.getPositionY(),
                                    0.0f, &origin);
        const ax::Mat4 bodyTransform = body.getNodeToParentTransform();
        reference->beginWithClear(0, 0, 0, 0);
        body.visit(ax::Director::getInstance()->getRenderer(), origin, ax::Node::FLAGS_TRANSFORM_DIRTY);
        reference->end();
        body.setNodeToParentTransform(bodyTransform);
        CHECK(alpha == capturedAlpha(*reference));
        if (facing == 1)
            rightAlpha = alpha;
        else
            CHECK(alpha == rightAlpha);
        CHECK(avatar.getPosition() == position);
        CHECK_EQ(avatar.getScaleX(), doctest::Approx(static_cast<float>(facing)));
        CHECK_EQ(fixture.world().hash(), hash);
        fixture.clearEffects();
        pool.clear();
    }
}

// 观察真实节点析构，不通过持有节点延长被测试的生命周期。
class ReleaseObserver final : public ax::Object
{
public:
    explicit ReleaseObserver(int& released) : m_released(released) {}
    ~ReleaseObserver() override { ++m_released; }

private:
    int& m_released;
};

void observeRelease(ax::Node& node, int& released)
{
    auto* observer = new ReleaseObserver(released);
    node.setUserObject(observer);
    observer->release();
}

// 只记录捕获执行时机，不添加测试几何，GPU 像素必须来自真实角色。
class CaptureProbe final : public ax::Node
{
public:
    explicit CaptureProbe(int& captures) : m_captures(captures) {}
    void draw(ax::Renderer* renderer, const ax::Mat4&, uint32_t) override
    {
        renderer->addCallbackCommand([this] { ++m_captures; });
    }

private:
    int& m_captures;
};

// 释放地图和清空拥有者都必须保留已排队捕获借用的整个真实角色子树。
void checkPendingTeardown(bool releaseMap)
{
    REQUIRE(ensureResources());
    int avatarReleased = 0;
    int bodyReleased = 0;
    int canvasReleased = 0;
    int capturesExecuted = 0;
    ax::AutoreleasePool pool;
    GhostFixture fixture;
    fixture.pose("10808", -1);
    fixture.present(0.0f);
    auto& avatar = fixture.avatar();
    auto& body = bodySkeleton(avatar);
    auto* probe = new CaptureProbe(capturesExecuted);
    REQUIRE(probe->init());
    // 残影只访问身体；探针随身体遍历，不能依赖独立 Avatar 子节点被采样。
    body.addChild(probe);
    probe->release();
    observeRelease(avatar, avatarReleased);
    observeRelease(body, bodyReleased);
    renderFrame();
    pool.clear();
    REQUIRE_EQ(avatar.getReferenceCount(), 1U);
    REQUIRE_EQ(body.getReferenceCount(), 1U);
    fixture.ghost(true);
    fixture.present(0.0f);
    const auto emitted = canvases(*avatar.getParent());
    REQUIRE_EQ(emitted.size(), 1U);
    auto* canvas = emitted.front();
    observeRelease(*canvas, canvasReleased);
    REQUIRE_EQ(capturesExecuted, 0);
    CHECK(pool.contains(&avatar));
    CHECK_FALSE(pool.contains(&body));
    if (releaseMap)
        fixture.presenter().releaseMapNodes();
    else
        fixture.presenter().clear();
    CHECK_EQ(avatarReleased, 0);
    CHECK_EQ(bodyReleased, 0);
    CHECK_EQ(canvasReleased, 0);
    if (avatarReleased == 0 && bodyReleased == 0 && canvasReleased == 0)
    {
        CHECK(avatar.getParent() == nullptr);
        CHECK(body.getParent() == &avatar);
        CHECK(canvas->getParent() == nullptr);
        capturedAlpha(*canvas);
        CHECK_EQ(capturesExecuted, 1);
        CHECK_EQ(avatarReleased, 0);
        CHECK_EQ(bodyReleased, 0);
        CHECK_EQ(canvasReleased, 0);
    }
    else
        ax::Director::getInstance()->getRenderer()->clean();
    pool.clear();
    CHECK_EQ(avatarReleased, 1);
    CHECK_EQ(bodyReleased, 1);
    CHECK_EQ(canvasReleased, 1);
}
}  // namespace

TEST_SUITE("SkillGhostRender")
{
    TEST_CASE("10806 captures the real composite actor in both facings")
    {
        checkActorCapture("10806");
    }

    TEST_CASE("10808 captures the real composite actor in both facings")
    {
        checkActorCapture("10808");
    }

    TEST_CASE("ghost and armor exclude independent colored children")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        GhostFixture fixture;
        for (const int facing : {1, -1})
        {
            INFO("Facing: ", facing);
            fixture.pose("10806", facing);
            fixture.present(0.0f);
            auto& avatar = fixture.avatar();
            auto& parent = *avatar.getParent();
            const auto bounds = avatar.localSkeletonBounds();
            REQUIRE_GT(bounds.size.width, 1.0f);
            REQUIRE_GT(bounds.size.height, 1.0f);
            REQUIRE(canvases(parent).empty());
            fixture.ghost(true);
            fixture.present(0.0f);
            auto emitted = canvases(parent);
            REQUIRE_EQ(emitted.size(), 1U);
            const auto baseline = capturedPixels(*emitted.front());
            fixture.clearEffects();

            // 标记拥有独立父节点，覆盖身体范围；若捕获整个 Avatar，会遮住原始身体像素。
            auto* decoration = ax::Node::create();
            REQUIRE(decoration);
            avatar.addChild(decoration, 100);
            decoration->setPosition(bounds.origin);
            auto* marker = ax::DrawNode::create();
            REQUIRE(marker);
            marker->drawSolidRect(ax::Vec2::ZERO, ax::Vec2(bounds.size.width, bounds.size.height),
                                  ax::Color4F(1.0f, 0.0f, 1.0f, 1.0f));
            decoration->addChild(marker);
            fixture.ghost(true);
            fixture.present(0.0f);
            emitted = canvases(parent);
            REQUIRE_EQ(emitted.size(), 1U);
            checkPlacement(*emitted.front(), avatar, bounds, fixture.placement());
            const auto ghost = capturedPixels(*emitted.front());
            CHECK(ghost == baseline);
            CHECK(decoration->getParent() == &avatar);
            CHECK(marker->getParent() == decoration);
            CHECK(decoration->isVisible());
            CHECK(marker->isVisible());
            CHECK(bodySkeleton(avatar).isVisible());
            fixture.clearEffects();

            fixture.armor(true);
            fixture.present(0.0f);
            emitted = canvases(parent);
            REQUIRE_EQ(emitted.size(), 1U);
            const auto armor = capturedPixels(*emitted.front());
            CHECK_EQ(magentaPixels(armor), 0U);
            CHECK(decoration->isVisible());
            CHECK(marker->isVisible());
            fixture.clearEffects();
            decoration->removeFromParent();
            pool.clear();
        }
    }

    TEST_CASE("skill ghost samples at 0.12 seconds and stops while existing captures fade for 0.5 seconds")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        GhostFixture fixture;
        fixture.pose("10806");
        fixture.present(0.0f);
        auto& avatar = fixture.avatar();
        auto& parent = *avatar.getParent();
        REQUIRE(canvases(parent).empty());
        fixture.ghost(true);
        fixture.present(0.0f);
        auto emitted = canvases(parent);
        REQUIRE_EQ(emitted.size(), 1U);
        auto* first = emitted.front();
        const auto firstPosition = first->getSprite()->getPosition();
        capturedAlpha(*first);
        fixture.present(0.119f);
        REQUIRE_EQ(canvases(parent).size(), 1U);
        CHECK_EQ(renderFrame().vertices, 0U);
        fixture.pose("10808", -1, 620);
        fixture.present(0.002f);
        emitted = canvases(parent);
        REQUIRE_EQ(emitted.size(), 2U);
        const auto found = std::find_if(emitted.begin(), emitted.end(),
                                        [first](auto* canvas) { return canvas != first; });
        REQUIRE(found != emitted.end());
        auto* second = *found;
        checkPlacement(*second, avatar, avatar.localSkeletonBounds(), fixture.placement());
        capturedAlpha(*second);
        CHECK(first->getSprite()->getPosition() == firstPosition);
        CHECK_EQ(first->getSprite()->getScaleX(), doctest::Approx(1.0f));
        fixture.ghost(false);
        fixture.present(0.129f);
        CHECK_EQ(canvases(parent).size(), 2U);
        CHECK_EQ(first->getSprite()->getOpacity(), 127);
        CHECK_GT(second->getSprite()->getOpacity(), first->getSprite()->getOpacity());
        CHECK_EQ(renderFrame().vertices, 0U);
        fixture.present(0.249f);
        CHECK_EQ(canvases(parent).size(), 2U);
        fixture.present(0.002f);
        emitted = canvases(parent);
        REQUIRE_EQ(emitted.size(), 1U);
        CHECK(emitted.front() == second);
        fixture.present(0.121f);
        CHECK(canvases(parent).empty());
        CHECK_EQ(renderFrame().vertices, 0U);
    }

    TEST_CASE("clear preserves pending real actor ghost capture until GPU execution and pool drain")
    {
        checkPendingTeardown(false);
    }

    TEST_CASE("map release preserves pending real actor ghost capture until GPU execution and pool drain")
    {
        checkPendingTeardown(true);
    }

    TEST_CASE("authored Ghost RGB and white fallback follow additive alpha squared at two fade ages")
    {
        ax::Color3B color;
        bool supplied = true;
        SUBCASE("explicit purple RGB 102 51 204") { color = ax::Color3B(102, 51, 204); }
        SUBCASE("explicit blue RGB 0 47 127") { color = ax::Color3B(0, 47, 127); }
        SUBCASE("explicit partner orange RGB 250 163 46") { color = ax::Color3B(250, 163, 46); }
        SUBCASE("white until the caller supplies an authored color")
        {
            color = ax::Color3B::WHITE;
            supplied = false;
        }
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        GhostFixture fixture;
        fixture.pose("10806");
        fixture.present(0.0f);
        auto& avatar = fixture.avatar();
        auto& parent = *avatar.getParent();
        AvatarVisualEffects effects;
        constexpr uint32_t entity = 1;
        if (supplied)
            effects.setGhostColor(entity, color);
        effects.setGhostActive(entity, true);
        effects.present(entity, avatar, avatar.localSkeletonBounds(), fixture.placement(), false, 0.0f);
        const auto emitted = canvases(parent);
        REQUIRE_EQ(emitted.size(), 1U);
        auto& ghost = *emitted.front();
        const auto captured = capturedPixels(ghost);
        effects.setGhostActive(entity, false);
        checkGhostFormula(captured, compositedGhostPixels(ghost), color, 255);
        effects.update(0.125f);
        checkGhostFormula(captured, compositedGhostPixels(ghost), color, 191);
        effects.update(0.125f);
        checkGhostFormula(captured, compositedGhostPixels(ghost), color, 127);
        effects.clear();
    }

    TEST_CASE("a future Ghost color changes new canvases while an emitted canvas keeps its original pixels")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        GhostFixture fixture;
        fixture.pose("10808", -1);
        fixture.present(0.0f);
        auto& avatar = fixture.avatar();
        auto& parent = *avatar.getParent();
        const auto bounds = avatar.localSkeletonBounds();
        AvatarVisualEffects effects;
        constexpr uint32_t entity = 1;
        const ax::Color3B purple(102, 51, 204);
        const ax::Color3B blue(0, 47, 127);
        effects.setGhostColor(entity, purple);
        effects.setGhostActive(entity, true);
        effects.present(entity, avatar, bounds, fixture.placement(), false, 0.0f);
        auto emitted = canvases(parent);
        REQUIRE_EQ(emitted.size(), 1U);
        auto* oldGhost = emitted.front();
        const auto oldCapture = capturedPixels(*oldGhost);
        const auto oldPixels = compositedGhostPixels(*oldGhost);
        checkGhostFormula(oldCapture, oldPixels, purple, 255);
        effects.setGhostColor(entity, blue);
        effects.present(entity, avatar, bounds, fixture.placement(), false, 0.12f);
        emitted = canvases(parent);
        REQUIRE_EQ(emitted.size(), 2U);
        const auto found = std::find_if(emitted.begin(), emitted.end(),
                                        [oldGhost](auto* canvas) { return canvas != oldGhost; });
        REQUIRE(found != emitted.end());
        auto& nextGhost = **found;
        const auto nextCapture = capturedPixels(nextGhost);
        const auto nextPixels = compositedGhostPixels(nextGhost);
        checkGhostFormula(nextCapture, nextPixels, blue, 255);
        const auto oldAgain = compositedGhostPixels(*oldGhost);
        CHECK(oldAgain == oldPixels);
        checkGhostFormula(oldCapture, oldAgain, purple, 255);
        CHECK(nextPixels != oldPixels);
        effects.clear();
    }

    TEST_CASE("distinct entities retain their own Ghost RGB when the same shader program is reused")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        GhostFixture fixture;
        fixture.pose("10806");
        fixture.present(0.0f);
        auto& firstAvatar = fixture.avatar();
        GhostFixture secondFixture;
        secondFixture.pose("10806");
        secondFixture.present(0.0f);
        auto& secondAvatar = secondFixture.avatar();
        AvatarVisualEffects effects;
        constexpr uint32_t firstEntity = 1;
        constexpr uint32_t secondEntity = 2;
        const ax::Color3B blue(0, 47, 127);
        const ax::Color3B orange(250, 163, 46);
        effects.setGhostColor(firstEntity, blue);
        effects.setGhostColor(secondEntity, orange);
        effects.setGhostActive(firstEntity, true);
        effects.setGhostActive(secondEntity, true);
        effects.present(firstEntity, firstAvatar, firstAvatar.localSkeletonBounds(), fixture.placement(), false, 0.0f);
        const auto firstEmitted = canvases(*firstAvatar.getParent());
        REQUIRE_EQ(firstEmitted.size(), 1U);
        auto* firstGhost = firstEmitted.front();
        const auto firstCapture = capturedPixels(*firstGhost);
        effects.present(secondEntity, secondAvatar, secondAvatar.localSkeletonBounds(), secondFixture.placement(), false, 0.0f);
        const auto secondEmitted = canvases(*secondAvatar.getParent());
        REQUIRE_EQ(secondEmitted.size(), 1U);
        auto& secondGhost = *secondEmitted.front();
        const auto secondCapture = capturedPixels(secondGhost);

        // 同帧绘入并列区域，颜色错误的批合并也会反映到实际读回，而不只验证独立绘制。
        const auto size = firstGhost->getSprite()->getContentSize();
        REQUIRE(secondGhost.getSprite()->getContentSize() == size);
        const size_t width = static_cast<size_t>(std::lround(size.width));
        const size_t height = static_cast<size_t>(std::lround(size.height));
        auto* output = ax::RenderTexture::create(static_cast<int>(width * 2), static_cast<int>(height));
        REQUIRE(output);
        output->beginWithClear(kGhostBackground[0] / 255.0f, kGhostBackground[1] / 255.0f,
                               kGhostBackground[2] / 255.0f, kGhostBackground[3] / 255.0f);
        visitGhostSprite(*firstGhost, 0.0f);
        visitGhostSprite(secondGhost, static_cast<float>(width));
        output->end();
        const auto together = renderedPixels(*output);
        REQUIRE_EQ(together.size(), width * 2 * height * 4);
        std::vector<uint8_t> firstPixels;
        std::vector<uint8_t> secondPixels;
        for (size_t row = 0; row < height; ++row)
        {
            const auto start = together.begin() + row * width * 8;
            firstPixels.insert(firstPixels.end(), start, start + width * 4);
            secondPixels.insert(secondPixels.end(), start + width * 4, start + width * 8);
        }
        checkGhostFormula(firstCapture, firstPixels, blue, 255);
        checkGhostFormula(secondCapture, secondPixels, orange, 255);
        effects.clear();
    }
}

#endif
