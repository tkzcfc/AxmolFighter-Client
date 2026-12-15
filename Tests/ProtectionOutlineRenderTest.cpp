#include "doctest/doctest.h"
#include "mugen/sim/town/TownCommands.h"
#include "mugen/render/battle/AvatarPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "GhostRenderScene.h"
#    include "mugen/avatar/AvatarAccessoryRules.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/render/battle/WorldPresenter.h"
#    include "support/SyntheticPresentationFixture.h"
#    include "mugen/render/spine/SpineSkeletonCache.h"
#    include "mugen/sim/buff/BuffRules.h"
#    if MG_SPINE_USE_3_4
#        include "spine_3_4/SkeletonAnimation.h"
#        include "spine_3_4/RegionAttachment.h"
#        include "spine_3_4/MeshAttachment.h"
#    endif

#    include <algorithm>
#    include <array>
#    include <chrono>
#    include <cmath>
#    include <cstring>
#    include <memory>
#    include <sstream>
#    include <thread>

namespace
{
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

// 与其它离屏回归共用真实设备、VFS 配置和角色资源。
bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("ProtectionOutlineRender", ax::Rect(0, 0, 1136, 640));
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

// 新捕获必须提交几何；冻结时只读取已有图像并验证没有重新绘制。
enum class PixelReadback
{
    FreshDraw,    // 新捕获需要实际提交绘制几何。
    FrozenImage,  // 冻结保留已有纹理，不应提交新的身体绘制。
};

// 主循环提交真实 GPU 帧，并在 AFTER_DRAW 读回非空 RGBA。
std::vector<uint8_t> renderPixels(ax::RenderTexture* canvas = nullptr,
                                PixelReadback readback = PixelReadback::FreshDraw,
                                ax::Size* readbackSize = nullptr)
{
    auto* director = ax::Director::getInstance();
    auto* renderer = director->getRenderer();
    const bool paused = director->isPaused();
    const bool stats = director->isStatsDisplay();
    const bool nextZero = director->isNextDeltaTimeZero();
    ax::RefPtr<ax::Image> image;
    const auto previousFrames = director->getTotalFrames();
    ax::AutoreleasePool framePool("ProtectionOutlineRender.frame");
    auto* listener = director->getEventDispatcher()->addCustomEventListener(
        ax::Director::EVENT_AFTER_DRAW, [&](ax::EventCustom*) {
            if (canvas)
                canvas->newImage([&](ax::RefPtr<ax::Image> pixels) { image = std::move(pixels); });
        });
    if (!paused)
        director->pause();
    director->setStatsDisplay(false);
    renderer->clearDrawStats();
    director->mainLoop(0.0f);
    CHECK_EQ(director->getTotalFrames(), previousFrames + 1U);
    director->getEventDispatcher()->removeEventListener(listener);
    if (!paused)
        director->resume();
    director->setStatsDisplay(stats);
    director->setNextDeltaTimeZero(nextZero);
    if (!canvas)
        return {};
    if (readback == PixelReadback::FreshDraw)
        REQUIRE_GT(renderer->getDrawnVertices(), 0U);
    else
        CHECK_EQ(renderer->getDrawnVertices(), 0U);
    REQUIRE(image.get());
    REQUIRE(image->hasAlpha());
    REQUIRE_EQ(image->getBitPerPixel(), 32);
    const size_t bytes = static_cast<size_t>(image->getWidth()) * image->getHeight() * 4;
    REQUIRE_GT(bytes, 0U);
    REQUIRE_GE(image->getDataLen(), static_cast<ssize_t>(bytes));
    if (readbackSize)
        *readbackSize = ax::Size(static_cast<float>(image->getWidth()), static_cast<float>(image->getHeight()));
    return {image->getData(), image->getData() + bytes};
}

// 测试只读取真实 ProgramState 的已上传值。
template <class T>
T uniform(ax::Node& node, const char* name)
{
    auto* material = node.getProgramState();
    const auto location = material->getUniformLocation(name);
    REQUIRE(location);
    size_t size = 0;
#    ifdef AX_USE_METAL
    const auto stage = location.fragStage;
    const char* bytes = material->getFragmentUniformBuffer(size);
#    else
    const auto stage = location.vertStage;
    const char* bytes = material->getVertexUniformBuffer(size);
#    endif
#    if AX_GLES_PROFILE == 200 && !defined(AX_USE_METAL)
    const size_t offset = static_cast<size_t>(stage.offset);
#    else
    const size_t offset = static_cast<size_t>(stage.location) + static_cast<size_t>(stage.offset);
#    endif
    REQUIRE_LE(offset + sizeof(T), size);
    T value;
    std::memcpy(&value, bytes + offset, sizeof(value));
    return value;
}

// 同时检查三个通道，不以近似亮度代替指定的源颜色。
void checkColor(ax::Sprite& sprite, const char* name, const ax::Color3B& expected)
{
    const auto value = uniform<ax::Vec3>(sprite, name);
    CHECK_EQ(value.x, doctest::Approx(expected.r / 255.0f));
    CHECK_EQ(value.y, doctest::Approx(expected.g / 255.0f));
    CHECK_EQ(value.z, doctest::Approx(expected.b / 255.0f));
}

// 颜色计数只看不透明像素，避开边缘采样量化。
size_t colorPixels(const std::vector<uint8_t>& rgba, const ax::Color3B& color)
{
    size_t count = 0;
    for (size_t i = 0; i < rgba.size(); i += 4)
        if (rgba[i + 3] > 250 && std::abs(int(rgba[i]) - color.r) <= 2 &&
            std::abs(int(rgba[i + 1]) - color.g) <= 2 && std::abs(int(rgba[i + 2]) - color.b) <= 2)
            ++count;
    return count;
}

// 正式描边材质与混合照常执行；抵消放置只为逐纹素检查颜色。
std::vector<uint8_t> shadedPixels(ax::RenderTexture& canvas)
{
    auto& sprite = *canvas.getSprite();
    sprite.getTexture()->setAliasTexParameters();
    const auto size = sprite.getContentSize();
    auto* output = ax::RenderTexture::create(static_cast<int>(std::lround(size.width)),
                                             static_cast<int>(std::lround(size.height)));
    REQUIRE(output);
    const auto transform = sprite.getNodeToParentTransform();
    output->beginWithClear(0, 0, 0, 0);
    sprite.visit(ax::Director::getInstance()->getRenderer(), transform.getInversed(),
                 ax::Node::FLAGS_TRANSFORM_DIRTY);
    output->end();
    sprite.setNodeToParentTransform(transform);
    return renderPixels(output);
}

// 独立武器、翅膀与光环资源只按显式部位及职业选择。
int32_t accessoryResource(FashionPosition position)
{
    const auto& config = conf::Config::instance();
    const auto& rows = config.table<conf::FashionConfig>();
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
        return row.position == static_cast<int32_t>(position) &&
               (row.occupation == 0 || row.occupation == static_cast<int32_t>(CharacterClass::kSwordman)) &&
               row.spineUiId > 0 && config.find<conf::ResSpineConfig>(row.spineUiId);
    });
    REQUIRE(found != rows.end());
    return found->spineUiId;
}

// 只在本用例作用域添加两条可独立准入的描边定义；正式白框仍使用源数据 159。
class OutlineDefinitions
{
public:
    int32_t armor(bool zoom)
    {
        BuffDef def;
        def.id = 99031000 + static_cast<int32_t>(m_ids.size());
        def.status = LowerStatus::Lowered;
        def.admission.ruleId = def.id;
        def.admission.subType = -1;
        def.admission.maxStacks = 1;
        def.admission.probability = Fixed::fromInt(100);
        def.lifecycle.executeType = 1;
        def.activation.latchOn = static_cast<int32_t>(BuffHook::Enter);
        def.activation.releaseOn = static_cast<int32_t>(BuffHook::Exit);
        def.presentation.spineStep = {1, 0, 0, zoom ? 1 : 0};
        BuffOp op;
        op.kind = BuffOpKind::Visual;
        op.visual = VisualKind::SuperArmorOutline;
        def.persistent.push_back(op);
        const int32_t id = def.id;
        auto& rows = table();
        REQUIRE(std::none_of(rows.begin(), rows.end(), [id](const auto& row) { return row.id == id; }));
        rows.insert(std::lower_bound(rows.begin(), rows.end(), id,
                                    [](const auto& row, int32_t key) { return row.id < key; }), std::move(def));
        m_ids.push_back(id);
        return id;
    }

    ~OutlineDefinitions()
    {
        for (const auto id : m_ids)
            std::erase_if(table(), [id](const auto& row) { return row.id == id; });
    }

private:
    static std::vector<BuffDef>& table()
    {
        return const_cast<std::vector<BuffDef>&>(conf::Config::instance().table<BuffDef>());
    }
    std::vector<int32_t> m_ids;  // 析构时撤下的临时定义。
};

// 身体来自生产出生入口；真实嫁接、独立翅膀和光环都已异步完成。
class ProtectionFixture
{
public:
    ProtectionFixture()
    {
        WorldSetup setup;
        setup.mode = WorldMode::Town;
        setup.roomId = 41;
        setup.fightType = 7;
        PlayerSetup player;
        player.slot         = 0;
        player.roleId       = 101;
        player.level        = 1;
        player.clickRunMode = ClickRunMode::Run;
        setup.players.push_back(player);
        REQUIRE(m_world.init(setup));
        m_entity = town::spawnTownRole(m_world, 101, 1, {Fixed::fromInt(460), {}, Fixed::fromInt(220)}, 1, 0);
        REQUIRE_NE(m_entity.value, 0U);
        m_root.setPosition(31, 19);
        m_root.setScale(1.1f, 0.9f);
        m_presenter.setEntityLayer(m_root);
        FashionAppearance appearance;
        appearance.roleId = 101;
        appearance.baseFashion[FashionPosition::kWing] = accessoryResource(FashionPosition::kWing);
        appearance.baseFashion[FashionPosition::kHalo] = accessoryResource(FashionPosition::kHalo);
        REQUIRE(FashionResolver::resolve(appearance, m_desc));
        REQUIRE(m_presenter.setEntityAppearance(m_entity.value, appearance));
        m_root.onEnter();
        present(0);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!avatar().isReady())
        {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            ax::Director::getInstance()->getScheduler()->update(0);
            present(0);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        pose("10806");
    }

    ~ProtectionFixture()
    {
        m_presenter.clear();
        renderPixels();
        m_root.onExit();
    }

    void pose(const char* motion, int facing = 1)
    {
        auto& state = m_world.ecs().get<MotionStateComponent>(m_entity);
        state.motionName = motion;
        state.entryId.clear();
        state.loop = false;
        state.timeMs = Fixed::fromInt(100);
        m_world.ecs().get<TransformComponent>(m_entity).towardX = facing;
        ++m_world.ecs().singleton<WorldClock>().frame;
        present(0);
    }

    void present(float delta) { m_presenter.present(m_world, 1, delta); }
    void admit(int32_t id)
    {
        buff::rules::admit(m_world, m_entity, id);
        m_world.ecs().singleton<PresentationEvents>().events.clear();
        m_world.ecs().singleton<EventQueue<CueEvent>>().clear();
        REQUIRE(view::readProtectionOutline(m_world, m_entity).kind != ProtectionOutlineKind::None);
    }
    void remove(int32_t id) { buff::rules::remove(m_world, m_entity, id); }
    Avatar& avatar()
    {
        Avatar* result = nullptr;
        const auto tier = conf::Config::instance().get<RoleDef>(101).tier;
        for (auto* child : m_presenter.sharedTierLayer(tier).getChildren())
            if (auto* avatar = dynamic_cast<Avatar*>(child))
                result = avatar;
        REQUIRE(result);
        return *result;
    }
    MgSkeletonAnimation& body()
    {
        MgSkeletonAnimation* result = nullptr;
        for (auto* child : avatar().getChildren())
            if (child->getLocalZOrder() == AvatarAccessoryRules::kBodyZOrder)
                if (auto* body = dynamic_cast<MgSkeletonAnimation*>(child))
                    result = body;
        REQUIRE(result);
        return *result;
    }
    ax::RenderTexture& canvas()
    {
        ax::RenderTexture* result = nullptr;
        for (auto* child : avatar().getParent()->getChildren())
            if (auto* canvas = dynamic_cast<ax::RenderTexture*>(child))
            {
                REQUIRE(result == nullptr);
                result = canvas;
            }
        REQUIRE(result);
        return *result;
    }
    World& world() { return m_world; }
    Entity entity() const { return m_entity; }
    AvatarPresenter& presenter() { return m_presenter; }
    const AvatarDesc& desc() const { return m_desc; }

private:
    ghost_render_test::SceneScope m_scene;  // 提供真实默认相机。
    World m_world;                         // 由测试输入驱动，渲染不得写入。
    ax::Node m_root;                       // 独立于空场景的角色树。
    AvatarPresenter m_presenter;           // 生产表现入口。
    Entity m_entity;                       // 生产角色句柄。
    AvatarDesc m_desc;                     // 已解析的实际嫁接资源。
};

// 与原始身体访问逐像素比较，同时故意保留源脚底原点和宽高 padding。
std::vector<uint8_t> directPixels(ProtectionFixture& fixture, bool wholeAvatar)
{
    auto& canvas = fixture.canvas();
    const auto size = canvas.getSprite()->getContentSize();
    auto* output = ax::RenderTexture::create(static_cast<int>(size.width), static_cast<int>(size.height));
    REQUIRE(output);
    ax::Node& node = wholeAvatar ? static_cast<ax::Node&>(fixture.avatar()) : fixture.body();
    const auto transform = node.getNodeToParentTransform();
    ax::Mat4 origin;
    ax::Mat4::createTranslation(size.width * 0.5f, size.height * 0.1f, 0, &origin);
    const auto local = wholeAvatar ? origin * transform.getInversed() : origin;
    output->beginWithClear(0, 0, 0, 0);
    node.visit(ax::Director::getInstance()->getRenderer(), local, ax::Node::FLAGS_TRANSFORM_DIRTY);
    output->end();
    node.setNodeToParentTransform(transform);
    return renderPixels(output);
}

// 保留完整像素差分布；此诊断不为严格 alpha 比较引入容差。
std::string alphaDifference(const char* label, const std::vector<uint8_t>& before,
                            const std::vector<uint8_t>& after, int width)
{
    REQUIRE_EQ(before.size(), after.size());
    REQUIRE_GT(width, 0);
    std::array<size_t, 511> deltas{};
    size_t changed = 0, increased = 0, decreased = 0, appeared = 0, disappeared = 0, becameOpaque = 0;
    uint64_t beforeSum = 0, afterSum = 0;
    int minX = width, minY = static_cast<int>(before.size() / 4 / width), maxX = -1, maxY = -1;
    std::ostringstream samples;
    for (size_t pixel = 0; pixel < before.size() / 4; ++pixel)
    {
        const int a = before[pixel * 4 + 3], b = after[pixel * 4 + 3];
        beforeSum += a;
        afterSum += b;
        const int delta = b - a;
        ++deltas[static_cast<size_t>(delta + 255)];
        if (delta == 0)
            continue;
        const int x = static_cast<int>(pixel % width), y = static_cast<int>(pixel / width);
        if (changed < 16)
            samples << " (" << x << ',' << y << ':' << a << "->" << b << ')';
        ++changed;
        increased += delta > 0;
        decreased += delta < 0;
        appeared += a == 0 && b > 0;
        disappeared += a > 0 && b == 0;
        becameOpaque += a < 255 && b == 255;
        minX = std::min(minX, x);
        minY = std::min(minY, y);
        maxX = std::max(maxX, x);
        maxY = std::max(maxY, y);
    }
    std::ostringstream out;
    out << label << ": pixels=" << before.size() / 4 << " changed=" << changed
        << " increased=" << increased << " decreased=" << decreased << " appeared=" << appeared
        << " disappeared=" << disappeared << " becameOpaque=" << becameOpaque
        << " alphaSum=" << beforeSum << "->" << afterSum
        << " changedBounds=(" << minX << ',' << minY << ")..(" << maxX << ',' << maxY << ')'
        << " samples=" << samples.str() << " deltaHistogram=";
    for (size_t i = 0; i < deltas.size(); ++i)
        if (deltas[i] != 0)
            out << ' ' << static_cast<int>(i) - 255 << ':' << deltas[i];
    return out.str();
}

// 整毫秒之外直接记录原生轨道时间和实际顶点，区分材质与隐藏姿态变化。
struct BodyCaptureFacts
{
    std::vector<float> values;                // 节点矩阵、原生时间、颜色和所有可绘制顶点。
    std::vector<const void*> attachmentOrder; // 实际绘制顺序与 attachment 身份。
    float nativeTrackTime = 0.0f;             // 未量化的 Spine 轨道时间。

    bool operator==(const BodyCaptureFacts&) const = default;
};

BodyCaptureFacts bodyCaptureFacts(ProtectionFixture& fixture)
{
    BodyCaptureFacts facts;
    auto& body = fixture.body();
    const auto matrix = body.getNodeToParentTransform();
    facts.values.insert(facts.values.end(), matrix.m, matrix.m + 16);
    const auto bounds = body.getBoundingBox();
    facts.values.insert(facts.values.end(), {bounds.origin.x, bounds.origin.y, bounds.size.width,
                                             bounds.size.height, static_cast<float>(body.getDisplayedOpacity())});
#    if MG_SPINE_USE_3_4
    auto* inner = dynamic_cast<spine34::SkeletonAnimation*>(body.getChildren().front());
    REQUIRE(inner);
    const auto* track = spAnimationState_getCurrent(inner->getState(), 0);
    REQUIRE(track);
    facts.nativeTrackTime = track->time;
    facts.values.insert(facts.values.end(), {track->time, track->lastTime, track->mixTime,
                                             track->mixDuration, track->mix});
    const auto* skeleton = inner->getSkeleton();
    facts.values.insert(facts.values.end(), {skeleton->time, skeleton->x, skeleton->y,
                                             static_cast<float>(inner->getDisplayedOpacity())});
    for (int i = 0; i < skeleton->slotsCount; ++i)
    {
        auto* slot = skeleton->drawOrder[i];
        facts.attachmentOrder.push_back(slot);
        facts.attachmentOrder.push_back(slot->attachment);
        facts.values.insert(facts.values.end(), {slot->r, slot->g, slot->b, slot->a});
        if (!slot->attachment)
            continue;
        if (slot->attachment->type == SP_ATTACHMENT_REGION)
        {
            std::array<float, 8> vertices{};
            auto* region = reinterpret_cast<spRegionAttachment*>(slot->attachment);
            spRegionAttachment_computeWorldVertices(region, slot->bone, vertices.data());
            facts.values.insert(facts.values.end(), vertices.begin(), vertices.end());
        }
        else if (slot->attachment->type == SP_ATTACHMENT_MESH)
        {
            auto* mesh = reinterpret_cast<spMeshAttachment*>(slot->attachment);
            std::vector<float> vertices(static_cast<size_t>(mesh->super.worldVerticesLength));
            spMeshAttachment_computeWorldVertices(mesh, slot, vertices.data());
            facts.values.insert(facts.values.end(), vertices.begin(), vertices.end());
        }
    }
#    endif
    return facts;
}

// 打印未量化时间及第一个原生数值差，避免浮点格式再次隐藏微小姿态变化。
std::string captureFactsDifference(const BodyCaptureFacts& before, const BodyCaptureFacts& after)
{
    size_t differences = 0, first = before.values.size();
    const size_t count = std::min(before.values.size(), after.values.size());
    for (size_t i = 0; i < count; ++i)
        if (before.values[i] != after.values[i])
        {
            if (differences == 0)
                first = i;
            ++differences;
        }
    std::ostringstream out;
    out.precision(9);
    out << "nativeTrackTime=" << before.nativeTrackTime << "->" << after.nativeTrackTime
        << " nativeValueCount=" << before.values.size() << "->" << after.values.size()
        << " changedNativeValues=" << differences
        << " identicalAttachmentOrder=" << (before.attachmentOrder == after.attachmentOrder);
    if (differences != 0)
        out << " firstNativeDifference=" << first << ':' << before.values[first] << "->" << after.values[first];
    return out.str();
}

// 比较每一个 alpha 字节，保留原断言的严格程度。
bool equalAlpha(const std::vector<uint8_t>& before, const std::vector<uint8_t>& after)
{
    REQUIRE_EQ(before.size(), after.size());
    for (size_t i = 3; i < before.size(); i += 4)
        if (before[i] != after[i])
            return false;
    return true;
}

// 释放观察不额外持有被测源或画布。
class ReleaseObserver final : public ax::Object
{
public:
    explicit ReleaseObserver(int& count) : m_count(count) {}
    ~ReleaseObserver() override { ++m_count; }
private:
    int& m_count;
};

void observe(ax::Node& node, int& count)
{
    auto* observer = new ReleaseObserver(count);
    node.setUserObject(observer);
    observer->release();
}

// 世界入口用公开显示树寻找唯一玩家身体，NPC 不使用 Avatar。
Avatar* findAvatar(ax::Node& root)
{
    if (auto* avatar = dynamic_cast<Avatar*>(&root))
        return avatar;
    for (auto* child : root.getChildren())
        if (auto* avatar = findAvatar(*child))
            return avatar;
    return nullptr;
}

// 只查询当前身体同层中仍挂载的共享描边画布。
ax::RenderTexture* findOutline(ax::Node& parent)
{
    ax::RenderTexture* result = nullptr;
    for (auto* child : parent.getChildren())
        if (auto* canvas = dynamic_cast<ax::RenderTexture*>(child))
        {
            REQUIRE(result == nullptr);
            result = canvas;
        }
    return result;
}
}  // namespace

TEST_SUITE("ProtectionOutlineRender")
{
    TEST_CASE("body capture excludes visible accessory and halo markers in both facings")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        OutlineDefinitions defs;
        ProtectionFixture fixture;
        fixture.pose("stand");
        fixture.admit(defs.armor(false));
        for (const int facing : {1, -1})
        {
            fixture.pose("stand", facing);
            fixture.present(0);
            auto& canvas = fixture.canvas();
            const auto baseline = renderPixels(&canvas);
            size_t opaque = 0;
            for (size_t i = 3; i < baseline.size(); i += 4)
                opaque += baseline[i] > 32 ? 1 : 0;
            CHECK_GT(opaque, 64U);
            size_t marked = 0;
            std::vector<ax::DrawNode*> markers;
            for (auto* child : fixture.avatar().getChildren())
                if (child != &fixture.body() && child->isVisible())
                {
                    auto* marker = ax::DrawNode::create();
                    marker->drawSolidRect({-1000, -1000}, {1000, 1000}, {1, 0, 1, 1});
                    child->addChild(marker, 100);
                    markers.push_back(marker);
                    ++marked;
                }
            REQUIRE_GE(marked, 3U);
            fixture.present(0);
            const auto body = renderPixels(&canvas);
            CHECK(body == baseline);
            CHECK(body == directPixels(fixture, false));
            CHECK_EQ(colorPixels(body, {255, 0, 255}), 0U);
            CHECK_GT(colorPixels(directPixels(fixture, true), {255, 0, 255}), 64U);
            CHECK_EQ(canvas.getScaleX(), doctest::Approx(static_cast<float>(facing)));
            CHECK(canvas.getSprite()->getAnchorPoint() == ax::Vec2(0.5f, 0));
            CHECK_EQ(canvas.getPositionX(), doctest::Approx(fixture.avatar().getPositionX()));
            CHECK_EQ(canvas.getPositionY(), doctest::Approx(fixture.avatar().getPositionY() -
                         canvas.getSprite()->getContentSize().height * 0.1f));
            for (auto* marker : markers)
            {
                CHECK(marker->isVisible());
                marker->removeFromParent();
            }
        }
    }

    TEST_CASE("real body weapon and wing grafts contribute to the captured silhouette")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        OutlineDefinitions defs;
        ProtectionFixture fixture;
        fixture.admit(defs.armor(false));
        fixture.present(0);
        CHECK(renderPixels(&fixture.canvas()) == directPixels(fixture, false));
        for (const auto slot : {AvatarAccessorySlot::kWeapon, AvatarAccessorySlot::kWing})
        {
            CAPTURE(static_cast<int>(slot));
            fixture.pose("10806");
            fixture.present(0);
            const auto withGraft = renderPixels(&fixture.canvas());
            auto& body = fixture.body();
            REQUIRE(body.isDataExclusive());
            const auto rule = AvatarAccessoryRules::rule(slot, CharacterClass::kSwordman);
            REQUIRE(rule.graftSlots);
            REQUIRE_FALSE(rule.graftSlots->empty());
            const int32_t donorId = fixture.desc().accessory(slot);
            REQUIRE_GT(donorId, 0);
            const auto donor = SpineSkeletonCache::getInstance()->getOrCreate(donorId);
            REQUIRE(donor);
            body.clearSkinSlots(*rule.graftSlots);
            body.setSlotsToSetupPose();
            body.seekCurrentTrack(0, 0.1f);
            body.update(0);
            fixture.present(0);
            const auto withoutGraft = renderPixels(&fixture.canvas());
            REQUIRE_EQ(withGraft.size(), withoutGraft.size());
            size_t changedAlpha = 0;
            for (size_t i = 3; i < withGraft.size(); i += 4)
                changedAlpha += withGraft[i] != withoutGraft[i] ? 1 : 0;
            CHECK_GT(changedAlpha, 16U);
            REQUIRE(body.graftSkinSlots(donor, AvatarAccessoryRules::kDonorSkin, *rule.graftSlots));
            body.setSlotsToSetupPose();
            body.seekCurrentTrack(0, 0.1f);
            body.update(0);
            fixture.present(0);
            CHECK(renderPixels(&fixture.canvas()) == withGraft);
        }
    }

    TEST_CASE("shared canvas uses source red gold white constants and optional opening zoom")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        OutlineDefinitions defs;
        ProtectionFixture fixture;
        const auto armor = defs.armor(true);
        fixture.admit(armor);
        const auto hash = fixture.world().hash();
        fixture.present(0);
        auto& canvas = fixture.canvas();
        auto& sprite = *canvas.getSprite();
        CHECK_EQ(sprite.getScaleX(), doctest::Approx(1.2f));
        const ax::Color3B red(216, 56, 64), gold(248, 248, 48);
        checkColor(sprite, "u_fill", red);
        checkColor(sprite, "u_border", red);
        CHECK_GT(colorPixels(shadedPixels(canvas), red), 64U);
        fixture.present(0.09f);
        CHECK_EQ(sprite.getScaleX(), doctest::Approx(1));
        renderPixels(&canvas);
        for (int i = 0; i < 31; ++i)
        {
            fixture.present(0.01f);
            renderPixels();
        }
        checkColor(sprite, "u_border", red);
        for (int i = 0; i < 32; ++i)
        {
            fixture.present(0.01f);
            renderPixels();
        }
        checkColor(sprite, "u_fill", red);
        checkColor(sprite, "u_border", gold);
        CHECK_GT(colorPixels(shadedPixels(canvas), gold), 4U);
        CHECK_EQ(fixture.world().hash(), hash);

        {
            ProtectionFixture other;
            other.admit(159);
            other.present(0);
            auto& otherSprite = *other.canvas().getSprite();
            CHECK(otherSprite.getProgramState() != sprite.getProgramState());
            checkColor(otherSprite, "u_fill", ax::Color3B::WHITE);
            checkColor(sprite, "u_fill", red);
            checkColor(sprite, "u_border", gold);
            CHECK_GT(colorPixels(shadedPixels(other.canvas()), ax::Color3B::WHITE), 64U);
        }

        fixture.remove(armor);
        fixture.admit(159);
        const auto whiteHash = fixture.world().hash();
        fixture.present(0);
        REQUIRE(&fixture.canvas() == &canvas);
        CHECK_EQ(sprite.getScaleX(), doctest::Approx(1));
        checkColor(sprite, "u_fill", ax::Color3B::WHITE);
        checkColor(sprite, "u_border", ax::Color3B::WHITE);
        CHECK_GT(colorPixels(shadedPixels(canvas), ax::Color3B::WHITE), 64U);
        CHECK_EQ(fixture.world().hash(), whiteHash);
        const auto texel = uniform<ax::Vec2>(sprite, "u_texel");
        CHECK_EQ(texel.x, doctest::Approx(1.0f / sprite.getTexture()->getPixelsWide()));
        CHECK_EQ(texel.y, doctest::Approx(1.0f / sprite.getTexture()->getPixelsHigh()));
    }

    TEST_CASE("overlapping armor removal freeze and hit flash retain independent ownership")
    {
        REQUIRE(ensureResources());
        float stateIntensity = 1.0f;
        SUBCASE("default state intensity") {}
        SUBCASE("non-default state intensity") { stateIntensity = 1.2f; }
        ax::AutoreleasePool pool;
        OutlineDefinitions defs;
        ProtectionFixture fixture;
        const auto first = defs.armor(true), second = defs.armor(true);
        fixture.admit(first);
        fixture.admit(second);
        fixture.present(0);
        auto& canvas = fixture.canvas();
        auto& sprite = *canvas.getSprite();
        const auto withoutState = renderPixels(&canvas);
        REQUIRE(fixture.presenter().setEntityIntensity(fixture.entity().value, stateIntensity));
        fixture.present(0);
        const auto beforeFreeze = renderPixels(&canvas);
        if (stateIntensity != 1.0f)
            CHECK_FALSE(equalAlpha(withoutState, beforeFreeze));
        else
            CHECK(equalAlpha(withoutState, beforeFreeze));
        size_t opaque = 0;
        for (size_t i = 3; i < beforeFreeze.size(); i += 4)
            opaque += beforeFreeze[i] > 32 ? 1 : 0;
        REQUIRE_GT(opaque, 64U);
        auto& pause = fixture.world().ecs().get<PauseComponent>(fixture.entity());
        pause.paused = true;
        fixture.present(0.09f);
        CHECK_EQ(sprite.getScaleX(), doctest::Approx(1));
        fixture.present(0.8f);
        checkColor(sprite, "u_border", {216, 56, 64});
        const auto frozen = renderPixels(&canvas, PixelReadback::FrozenImage);
        REQUIRE_EQ(frozen.size(), beforeFreeze.size());
        CHECK(frozen == beforeFreeze);
        pause.paused = false;
        fixture.remove(first);
        fixture.present(0);
        CHECK(&fixture.canvas() == &canvas);
        CHECK(canvas.isVisible());
        CHECK_EQ(sprite.getScaleX(), doctest::Approx(1));
        // 解除冻结后先采样当前姿态，命中闪光只与同一姿态的鲜活基线比较。
        ax::Size beforeFlashSize;
        const auto beforeFlash = renderPixels(&canvas, PixelReadback::FreshDraw, &beforeFlashSize);
        const int beforeFlashTime = fixture.avatar().getCurrentTimeMs();
        const auto beforeFlashFacts = bodyCaptureFacts(fixture);
        const int captureWidth = static_cast<int>(beforeFlashSize.width);
        // 零 delta 对照先排除反复求姿态；随后的直接捕获不再调用 Presenter。
        fixture.present(0);
        const auto repeated = renderPixels(&canvas);
        {
            const auto alphaDiagnostics = alphaDifference("zero-delta no-hit repeat", beforeFlash, repeated, captureWidth);
            INFO(alphaDiagnostics);
            CHECK(equalAlpha(beforeFlash, repeated));
            CHECK(bodyCaptureFacts(fixture) == beforeFlashFacts);
        }
        const auto directBefore = directPixels(fixture, false);
        {
            const auto alphaDiagnostics = alphaDifference("production vs direct no-hit capture", beforeFlash, directBefore, captureWidth);
            INFO(alphaDiagnostics);
            CHECK(equalAlpha(beforeFlash, directBefore));
        }
        const auto hash = fixture.world().hash();
        auto* originalMaterial = fixture.body().getChildren().front()->getProgramState();
        PresentationEvent impact;
        impact.entity = fixture.entity();
        impact.payload = HitImpact{true};
        fixture.presenter().consumeVisualEffect(impact);
        CHECK(fixture.body().getChildren().front()->getProgramState() != originalMaterial);
        auto& flashInner = *fixture.body().getChildren().front();
        const float flashIntensity = uniform<float>(flashInner, "u_intensity");
        CHECK_EQ(flashIntensity, doctest::Approx(1.7f));
        CHECK_EQ(uniform<float>(flashInner, "u_stateIntensity"), doctest::Approx(stateIntensity));
        const auto materialOnlyFacts = bodyCaptureFacts(fixture);
        const auto materialOnly = directPixels(fixture, false);
        {
            const auto alphaDiagnostics = alphaDifference("material-only hit before Presenter", directBefore, materialOnly, captureWidth);
            INFO(alphaDiagnostics);
            INFO(captureFactsDifference(beforeFlashFacts, materialOnlyFacts), "; hit intensity=", flashIntensity);
            CHECK(materialOnlyFacts == beforeFlashFacts);
            CHECK(equalAlpha(directBefore, materialOnly));
        }
        fixture.present(0);
        CHECK_EQ(fixture.avatar().getCurrentTimeMs(), beforeFlashTime);
        const auto flashed = renderPixels(&canvas);
        {
            const auto alphaDiagnostics = alphaDifference("production hit vs material-only direct hit", materialOnly, flashed, captureWidth);
            INFO(alphaDiagnostics);
            CHECK(equalAlpha(materialOnly, flashed));
        }
        REQUIRE_EQ(flashed.size(), beforeFlash.size());
        bool sameAlpha = true;
        for (size_t i = 3; i < flashed.size(); i += 4)
            sameAlpha = sameAlpha && flashed[i] == beforeFlash[i];
        const auto flashedFacts = bodyCaptureFacts(fixture);
        const auto alphaDiagnostics = alphaDifference("original strict hit alpha comparison", beforeFlash, flashed, captureWidth);
        INFO(alphaDiagnostics);
        INFO(captureFactsDifference(beforeFlashFacts, flashedFacts), "; hit intensity=", flashIntensity);
        CHECK(flashedFacts == beforeFlashFacts);
        CHECK(sameAlpha);
        size_t brightenedPixels = 0;
        for (size_t i = 0; i < flashed.size(); i += 4)
            if (beforeFlash[i + 3] > 0 &&
                (flashed[i] > beforeFlash[i] || flashed[i + 1] > beforeFlash[i + 1] ||
                 flashed[i + 2] > beforeFlash[i + 2]))
                ++brightenedPixels;
        CHECK_GT(brightenedPixels, 0U);
        checkColor(sprite, "u_fill", {216, 56, 64});
        fixture.present(0.2f);
        const auto restoredPixels = renderPixels(&canvas);
        CHECK(restoredPixels == beforeFlash);
        CHECK(fixture.body().getChildren().front()->getProgramState() == originalMaterial);
        CHECK_EQ(fixture.world().hash(), hash);
        fixture.remove(second);
        fixture.present(0);
        CHECK_FALSE(canvas.isVisible());
        // 旧诊断开关既不能授予已结束的来源，也不能代替当前事实恢复画布。
        PresentationEvent stale;
        stale.entity = fixture.entity();
        stale.payload = SuperArmorBorder{true};
        fixture.presenter().consumeVisualEffect(stale);
        stale.payload = WhiteFrame{true};
        fixture.presenter().consumeVisualEffect(stale);
        fixture.present(0);
        CHECK_FALSE(canvas.isVisible());
    }

    TEST_CASE("clear restores active facts and queued body capture survives owner teardown")
    {
        REQUIRE(ensureResources());
        int bodyReleased = 0, canvasReleased = 0;
        ax::AutoreleasePool pool;
        OutlineDefinitions defs;
        ProtectionFixture fixture;
        fixture.admit(defs.armor(false));
        fixture.present(0);
        renderPixels(&fixture.canvas());
        fixture.presenter().invalidateContinuousEffects();
        fixture.present(0);
        auto& canvas = fixture.canvas();
        auto& avatar = fixture.avatar();
        const auto current = renderPixels(&canvas);
        CHECK_GT(current.size(), 0U);
        observe(canvas, canvasReleased);
        observe(avatar, bodyReleased);
        pool.clear();
        fixture.present(0);
        fixture.presenter().clear();
        CHECK_EQ(bodyReleased, 0);
        CHECK_EQ(canvasReleased, 0);
        CHECK(canvas.getParent() == nullptr);
        CHECK(avatar.getParent() == nullptr);
        CHECK(renderPixels(&canvas) == current);
        pool.clear();
        CHECK_EQ(bodyReleased, 1);
        CHECK_EQ(canvasReleased, 1);
    }

    TEST_CASE("regular and empty batch routes restore a backwards snapshot and reject reused look identity")
    {
        REQUIRE(ensureResources());
        for (const bool emptyBatch : {false, true})
        {
            CAPTURE(emptyBatch);
            ax::AutoreleasePool pool;
            ghost_render_test::SceneScope scene;
            WorldSetup setup;
            setup.mode = WorldMode::Town;
            setup.roomId = 41;
            setup.fightType = 7;
            PlayerSetup player;
            player.slot         = 0;
            player.roleId       = 101;
            player.level        = 1;
            player.clickRunMode = ClickRunMode::Run;
            setup.players.push_back(player);
            World world;
            REQUIRE(world.init(setup));
            const Entity entity = town::spawnTownRole(world, 101, 1, {Fixed::fromInt(460), {}, Fixed::fromInt(220)}, 1, 0);
            world.ecs().singleton<WorldClock>().frame = 10;
            buff::rules::admit(world, entity, 159);
            REQUIRE(view::readProtectionOutline(world, entity).kind == ProtectionOutlineKind::WhiteFrame);
            world.ecs().singleton<PresentationEvents>().events.clear();
            world.ecs().singleton<EventQueue<CueEvent>>().clear();
            ByteBuffer snapshot;
            world.serialize(snapshot);
            ax::Node root;
            root.onEnter();
            auto presenter = std::make_unique<WorldPresenter>(root);
            presenter->setFollowEntity(entity);
            FashionAppearance look;
            look.roleId = 101;
            REQUIRE(presenter->setEntityAppearance(entity, look));
            const std::vector<PresentationEvent> events;
            const auto present = [&]() -> Avatar& {
                mugen::test::finishPresentationLoads([&] {
                    const auto status = emptyBatch ? presenter->presentEvents(events, world, 1, 0)
                                                   : presenter->present(world, 1, 0);
                    REQUIRE_MESSAGE(status != PresentationStatus::Failed, "Outline presentation failed");
                    return status == PresentationStatus::Presented;
                });
                REQUIRE(presenter->lastDelivery() == PresentationStatus::Presented);
                // 准备时旧树仍可见，提交后才查询当前身体。
                auto* avatar = findAvatar(root);
                REQUIRE(avatar);
                REQUIRE(avatar->isReady());
                return *avatar;
            };
            auto& initial = present();
            auto* initialCanvas = findOutline(*initial.getParent());
            REQUIRE(initialCanvas);
            CHECK_GT(colorPixels(shadedPixels(*initialCanvas), ax::Color3B::WHITE), 64U);
            world.ecs().singleton<WorldClock>().frame = 20;
            buff::rules::remove(world, entity, 159);
            world.ecs().singleton<PresentationEvents>().events.clear();
            auto& removed = present();
            REQUIRE(findOutline(*removed.getParent()) == initialCanvas);
            CHECK_FALSE(initialCanvas->isVisible());
            REQUIRE(world.deserialize(snapshot));
            const auto restoredHash = world.hash();
            auto& restored = present();
            auto* restoredCanvas = findOutline(*restored.getParent());
            REQUIRE(restoredCanvas);
            CHECK(restoredCanvas->isVisible());
            CHECK_GT(colorPixels(shadedPixels(*restoredCanvas), ax::Color3B::WHITE), 64U);
            CHECK_EQ(world.hash(), restoredHash);
            // 在身份替换前排队正式捕获；旧身体与旧画布必须继续活到 GPU 提交。
            renderPixels();
            pool.clear();
            auto& queued = present();
            REQUIRE(findOutline(*queued.getParent()) == restoredCanvas);
            World replacement;
            WorldSetup replacementSetup;
            replacementSetup.mode = WorldMode::Town;
            replacementSetup.roomId = 41;
            replacementSetup.fightType = 7;
            PlayerSetup replacementPlayer;
            replacementPlayer.slot         = 0;
            replacementPlayer.roleId       = 102;
            replacementPlayer.level        = 1;
            replacementPlayer.clickRunMode = ClickRunMode::Run;
            replacementSetup.players.push_back(replacementPlayer);
            REQUIRE(replacement.init(replacementSetup));
            const Entity reused = town::spawnTownRole(replacement, 102, 1,
                {Fixed::fromInt(460), {}, Fixed::fromInt(220)}, 1, 0);
            REQUIRE(reused == entity);
            ByteBuffer other;
            replacement.serialize(other);
            REQUIRE(world.deserialize(other));
            world.ecs().singleton<PresentationEvents>().events.clear();
            // 替换者是非跟随角色，按实际职业默认外观创建，不需要测试进程的会话上下文。
            presenter->setFollowEntity(Entity{});
            auto& changed = present();
            CHECK(findOutline(*changed.getParent()) == nullptr);
            CHECK(restoredCanvas->getParent() == nullptr);
            CHECK_GT(renderPixels(restoredCanvas).size(), 0U);
            presenter.reset();
            renderPixels();
            root.onExit();
        }
    }
}

#endif
