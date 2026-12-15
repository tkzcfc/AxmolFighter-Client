#include "doctest/doctest.h"
#include "mugen/sim/town/TownCommands.h"

// 缺失生产能力时仍注册全部用例；只有真实头文件存在后才编译依赖代码。
#if __has_include("mugen/render/battle/InkScreenPresenter.h")
#    define MG_INK_HAS_HEADER 1
#else
#    define MG_INK_HAS_HEADER 0
#endif

#if MG_INK_HAS_HEADER
#    include "mugen/render/battle/InkScreenPresenter.h"
#    include "mugen/render/battle/WorldPresenter.h"
#    include "support/SyntheticPresentationFixture.h"
#    include "mugen/render/spine/MgSkeletonAnimation.h"
#    include "mugen/render/spine/SpineSkeletonCache.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/sim/BattleBootstrap.h"
#    include "mugen/sim/skill/LoadoutRules.h"
#    include "../TestsHeadless/support/AdmittedTransfer.h"
#    include "GhostRenderScene.h"
#    include "base/Utils.h"
#    include "renderer/backend/DriverBase.h"

#    include <algorithm>
#    include <array>
#    include <chrono>
#    include <cmath>
#    include <filesystem>
#    include <fstream>
#    include <iostream>
#    include <iterator>
#    include <limits>
#    include <memory>
#    include <string>
#    include <type_traits>
#    include <utility>
#    include <vector>

namespace
{
using namespace mugen;
using namespace mugen::sim;

// 仅为已检查的真实资源夹具，不表示任何生产 Buff 与资源的绑定关系。
constexpr int32_t kInkResource = 3010;
constexpr const char* kInkFile = "/mugen/spine/effect/tx_buff_mozhi.skel";
constexpr const char* kAnimation = "animation";
constexpr float kMatureSeconds = 1.0f;

// 控制台入口同样需要真实设备、VFS 配置和 Avatar 数据。
bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("InkScreenPresenter", ax::Rect(0, 0, 1136, 640));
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

// 公开显示树与共享资源身份足以定位 Ink，不依赖将来的节点名或私有缓存。
void collectInk(ax::Node& root, std::vector<MgSkeletonAnimation*>& out)
{
    const auto data = SpineSkeletonCache::getInstance()->getOrCreate(kInkResource);
    REQUIRE(data);
    for (auto* child : root.getChildren())
    {
        if (auto* skeleton = dynamic_cast<MgSkeletonAnimation*>(child);
            skeleton && skeleton->skeletonData() == data.get())
            out.push_back(skeleton);
        else
            collectInk(*child, out);
    }
}

// 数量也由真实树核对，防止重触发累积隐藏实例。
std::vector<MgSkeletonAnimation*> inkNodes(ax::Node& root)
{
    std::vector<MgSkeletonAnimation*> result;
    collectInk(root, result);
    return result;
}

// 必须存在且唯一，断言失败时不继续解引用。
MgSkeletonAnimation& onlyInk(ax::Node& root)
{
    const auto nodes = inkNodes(root);
    REQUIRE_EQ(nodes.size(), 1U);
    return *nodes.front();
}

// 参照物是同一正式 ID 加载的真实骨架，只通过公开手动时钟求姿态。
ax::RefPtr<MgSkeletonAnimation> referenceInk()
{
    ax::RefPtr<MgSkeletonAnimation> node = MgSkeletonAnimation::createFromCache(kInkResource);
    REQUIRE(node.get());
    node->setAutoUpdate(false);
    node->setTimeScale(1.0f);
    REQUIRE(node->setAnimation(0, kAnimation, false).valid());
    node->update(0.0f);
    return node;
}

// 返回实际动画长度，所有完成断言都以资源而非猜测超时为准。
float inkDuration()
{
    auto node = referenceInk();
    const auto animation = node->findAnimation(kAnimation);
    REQUIRE(animation.valid());
    REQUIRE_GT(animation.duration(), kMatureSeconds);
    return animation.duration();
}

// MgSkeletonAnimation 的公开边界来自内层骨架，与外层屏幕放置分开核对。
ax::Rect poseBounds(MgSkeletonAnimation& node)
{
    return node.getBoundingBox();
}

// 不读取不存在的轨道时间 getter，也不复制动画解析或求姿态算法。
void checkPose(MgSkeletonAnimation& actual, MgSkeletonAnimation& expected)
{
    const auto left = poseBounds(actual);
    const auto right = poseBounds(expected);
    CHECK_EQ(left.origin.x, doctest::Approx(right.origin.x).epsilon(0.0001));
    CHECK_EQ(left.origin.y, doctest::Approx(right.origin.y).epsilon(0.0001));
    CHECK_EQ(left.size.width, doctest::Approx(right.size.width).epsilon(0.0001));
    CHECK_EQ(left.size.height, doctest::Approx(right.size.height).epsilon(0.0001));
}

// 显示树必须活过生产拥有者；独立屏幕根仍具有真实的祖先变换。
class PlaybackFixture final
{
public:
    PlaybackFixture() : m_root(ax::Node::create())
    {
        REQUIRE(m_root.get());
        m_parent.addChild(m_root.get());
        m_presenter = std::make_unique<InkScreenPresenter>(*m_root);
        m_parent.onEnter();
    }
    ~PlaybackFixture()
    {
        m_presenter.reset();
        ax::Director::getInstance()->getRenderer()->render();
        m_parent.onExit();
        m_root->removeFromParent();
    }
    ax::Node& root() { return *m_root; }
    ax::Node& parent() { return m_parent; }
    InkScreenPresenter& presenter() { return *m_presenter; }
    void start() { m_presenter->consume(InkScreen{kInkResource}); }
    void destroy() { m_presenter.reset(); }

private:
    ax::Node m_parent;                                    // 最后销毁的祖先。
    ax::RefPtr<ax::Node> m_root;                           // 被生产拥有者借用的屏幕根。
    std::unique_ptr<InkScreenPresenter> m_presenter;       // 在根树仍存活时显式释放。
};

// 只观察节点真实析构，不延长被观察对象的生命周期。
class ReleaseObserver final : public ax::Object
{
public:
    explicit ReleaseObserver(int& releases) : m_releases(releases) {}
    ~ReleaseObserver() override { ++m_releases; }
private:
    int& m_releases;  // 外层用例覆盖节点和自动释放池的完整生命周期。
};

// userObject 是公开节点能力，不覆盖生产完成监听器。
void observeRelease(ax::Node& node, int& releases)
{
    auto* observer = new ReleaseObserver(releases);
    node.setUserObject(observer);
    observer->release();
}

// 完整快照和哈希必须来自实际传给 WorldPresenter 的同一个 World。
struct WorldFacts
{
    uint64_t frame = 0;
    uint64_t hash = 0;
    std::vector<uint8_t> bytes;
};

// 调用方装配输入后取样，避免把夹具注入误记为渲染写入。
WorldFacts worldFacts(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    return {world.frame(), world.hash(), {buffer.data(), buffer.data() + buffer.len()}};
}

// 不用另一个未传入的 World 充当渲染纯度证据。
void checkWorld(const World& world, const WorldFacts& before)
{
    const auto after = worldFacts(world);
    CHECK_EQ(after.frame, before.frame);
    CHECK_EQ(after.hash, before.hash);
    CHECK(after.bytes == before.bytes);
}

// 真实出生、真实地图与关闭 AI 的正式战斗装配。
World battleWorld()
{
    WorldSetup setup;
    setup.roomId = 2010101;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(101);
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    town::setTownEntityPosition(world, view::playerEntity(world, 0),
                                {Fixed::fromInt(700), {}, Fixed::fromInt(210)});
    return world;
}

// 只有夹具明确要求推进或换房时才执行模拟。
void tick(World& world)
{
    FrameInput input;
    input.frame = world.frame() + 1;
    world.tick(input);
}

// 入口身份由真实 P12 写入，准入门由既有边界夹具播种。
void transfer(World& world, int32_t destination)
{
    const auto before = view::readMapPresentation(world);
    test::admitTransferRequest(world, destination, {Fixed::fromInt(1200), {}, Fixed::fromInt(300)}, 1);
    tick(world);
    const auto after = view::readMapPresentation(world);
    REQUIRE_EQ(after.roomId, destination);
    REQUIRE_EQ(after.enteredFrame, world.frame());
    REQUIRE(after != before);
}

// 按明确 mapKey 关系选择目标，不从配置 ID 推断房间关系。
int32_t destinationRoom(const World& world, bool sameMap)
{
    const auto current = view::readMapPresentation(world);
    const auto& rows = conf::Config::instance().table<conf::RoomConfig>();
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
        return row.id != current.roomId && !row.mapKey.empty() && (row.mapKey == current.mapKey) == sameMap;
    });
    REQUIRE(found != rows.end());
    return found->id;
}

// 注入只隔离已授权的渲染边界，不代表自然 Buff 准入。
PresentationEvent inkEvent(Entity entity, uint64_t frame, uint64_t seq, int32_t id = kInkResource)
{
    PresentationEvent event;
    event.entity = entity;
    event.frame = frame;
    event.seq = seq;
    event.payload = InkScreen{id};
    return event;
}

// 两条既有入口各自保留事件所有权和排序语义。
enum class Entry { Local, CallerBatch };

// 没有 AppContext 依赖；跟随角色明确提供基础外观。
class WorldFixture final
{
public:
    explicit WorldFixture(World& world, bool attachToScene = false)
        : m_presenter(std::make_unique<WorldPresenter>(m_root))
    {
        const Entity player = view::playerEntity(world, 0);
        REQUIRE_NE(player.value, 0U);
        m_presenter->setFollowEntity(player);
        FashionAppearance look;
        look.roleId = 101;
        REQUIRE(m_presenter->setEntityAppearance(player, look));
        if (attachToScene)
        {
            auto* scene = ax::Director::getInstance()->getRunningScene();
            REQUIRE(scene);
            scene->addChild(&m_root);
        }
        else
            m_root.onEnter();
    }
    ~WorldFixture()
    {
        ax::Director::getInstance()->getRenderer()->render();
        m_presenter.reset();
        ax::Director::getInstance()->getRenderer()->render();
        if (m_root.getParent())
            m_root.removeFromParent();
        else if (m_root.isRunning())
            m_root.onExit();
    }
    // 本地列表在取快照前写入；每次入口都检查实际 World 完全不变。
    void deliver(Entry entry, World& world, const std::vector<PresentationEvent>& events = {}, float delta = 0.0f)
    {
        // 首次带时间的交付先用同入口空批完成准备，非零步只允许调用一次。
        if (delta != 0.0f && m_presenter->lastDelivery() != PresentationStatus::Presented)
            deliver(entry, world);
        if (entry == Entry::Local)
            world.ecs().singleton<PresentationEvents>().events = events;
        const auto before = worldFacts(world);
        const auto attempt = [&] {
            const auto status = entry == Entry::Local ? m_presenter->present(world, 1.0f, delta)
                                                      : m_presenter->presentEvents(events, world, 1.0f, delta);
            REQUIRE_MESSAGE(status != PresentationStatus::Failed, "Ink presentation failed");
            return status == PresentationStatus::Presented;
        };
        if (delta == 0.0f)
            mugen::test::finishPresentationLoads(attempt);
        else
            REQUIRE(attempt());
        REQUIRE(m_presenter->lastDelivery() == PresentationStatus::Presented);
        checkWorld(world, before);
    }
    ax::Node& root() { return m_root; }
    WorldPresenter& presenter() { return *m_presenter; }
    ax::Node& plane()
    {
        auto* node = m_root.getChildByName("world");
        REQUIRE(node);
        return *node;
    }
    ax::Node& screen()
    {
        auto* node = m_root.getChildByName("displaySpineScreen");
        REQUIRE(node);
        return *node;
    }

private:
    ax::Node m_root;                              // 活过 Presenter 以及提交中的帧命令。
    std::unique_ptr<WorldPresenter> m_presenter;   // 仅调用真实生产入口。
};

// 只改并恢复共享 RenderView 的公开视口状态，不写原生设置。
class ViewportScope final
{
public:
    ViewportScope()
        : m_view(*ax::Director::getInstance()->getRenderView()), m_frame(m_view.getFrameSize()),
          m_design(m_view.getDesignResolutionSize()), m_policy(m_view.getResolutionPolicy()) {}
    ~ViewportScope()
    {
        m_view.setFrameSize(m_frame.x, m_frame.y);
        m_view.setDesignResolutionSize(m_design.x, m_design.y, m_policy);
        m_view.pollEvents();
    }
    void set(float width, float height, ResolutionPolicy policy = ResolutionPolicy::SHOW_ALL)
    {
        m_view.setFrameSize(width, height);
        m_view.pollEvents();
        m_view.setDesignResolutionSize(width, height, policy);
    }

private:
    ax::RenderView& m_view;        // 共享设备的公开视口对象。
    ax::Vec2 m_frame;             // 原始帧尺寸。
    ax::Vec2 m_design;            // 原始设计尺寸。
    ResolutionPolicy m_policy;   // 原始适配规则。
};

// 整个主循环和读回回调返回后才允许销毁场景、相机和 Image。
ax::RefPtr<ax::Image> framebuffer(bool requireDraw = true)
{
    auto* director = ax::Director::getInstance();
    REQUIRE(director->isValid());
    REQUIRE(director->getRunningScene());
    REQUIRE(director->getRunningScene()->getDefaultCamera());
    REQUIRE(director->getNextScene() == nullptr);
    auto* renderer = director->getRenderer();
    const bool paused = director->isPaused();
    const bool stats = director->isStatsDisplay();
    const bool nextZero = director->isNextDeltaTimeZero();
    const auto frames = director->getTotalFrames();
    ax::RefPtr<ax::Image> image;
    size_t batches = 0, vertices = 0;
    bool completed = false;
    ax::AutoreleasePool framePool("InkScreenPresenter.framebuffer");
    auto* listener = director->getEventDispatcher()->addCustomEventListener(
        ax::Director::EVENT_AFTER_DRAW, [&](ax::EventCustom*) {
            batches = renderer->getDrawnBatches();
            vertices = renderer->getDrawnVertices();
        });
    if (!paused)
        director->pause();
    director->setStatsDisplay(false);
    renderer->clearDrawStats();
    // 公共 captureScreen 保留原始放置，并处理 Metal 的 BEFORE_DRAW 帧缓冲要求。
    ax::utils::captureScreen([&](ax::RefPtr<ax::Image> pixels) {
        image = std::move(pixels);
        completed = true;
    });
    director->mainLoop(0.0f);
    director->getEventDispatcher()->removeEventListener(listener);
    if (!paused)
        director->resume();
    director->setStatsDisplay(stats);
    director->setNextDeltaTimeZero(nextZero);
    REQUIRE_EQ(director->getTotalFrames(), frames + 1U);
    REQUIRE_MESSAGE(completed, "Framebuffer callback must finish before any capture owner is destroyed");
    REQUIRE(image.get());
    REQUIRE(image->getData());
    REQUIRE_EQ(image->getBitPerPixel(), 32);
    REQUIRE_GT(image->getWidth(), 0);
    REQUIRE_GT(image->getHeight(), 0);
    REQUIRE_GE(image->getDataLen(), static_cast<ssize_t>(image->getWidth()) * image->getHeight() * 4);
    if (requireDraw)
    {
        REQUIRE_GT(batches, 0U);
        REQUIRE_GT(vertices, 0U);
    }
    std::cout << "Ink framebuffer: " << image->getWidth() << 'x' << image->getHeight()
              << " batches=" << batches << " vertices=" << vertices << '\n';
    return image;
}

// 读取实际帧字节，不以节点存在或 uniform 充当 GPU 证据。
std::vector<uint8_t> pixels(ax::Image& image)
{
    const size_t size = static_cast<size_t>(image.getWidth()) * image.getHeight() * 4;
    return {image.getData(), image.getData() + size};
}

// 差异分布同时记录实际覆盖边界与像素数量，不要求不透明铺满屏幕。
struct PixelDifference
{
    size_t count = 0;
    uint64_t total = 0;
    int maxChannel = 0;
    int minX = 0, minY = 0, maxX = -1, maxY = -1;
};

// 使用原始通道差；小于等于 2 的量化差不算可见覆盖。
PixelDifference difference(const std::vector<uint8_t>& left, const std::vector<uint8_t>& right, int width)
{
    REQUIRE_EQ(left.size(), right.size());
    REQUIRE_GT(width, 0);
    PixelDifference result;
    result.minX = width;
    result.minY = static_cast<int>(left.size() / 4 / width);
    for (size_t i = 0; i < left.size(); i += 4)
    {
        int maximum = 0;
        for (size_t channel = 0; channel < 4; ++channel)
        {
            const int delta = std::abs(int(left[i + channel]) - int(right[i + channel]));
            maximum = std::max(maximum, delta);
            result.total += static_cast<uint64_t>(delta);
        }
        result.maxChannel = std::max(result.maxChannel, maximum);
        if (maximum <= 2)
            continue;
        ++result.count;
        const int x = static_cast<int>((i / 4) % width);
        const int y = static_cast<int>((i / 4) / width);
        result.minX = std::min(result.minX, x);
        result.minY = std::min(result.minY, y);
        result.maxX = std::max(result.maxX, x);
        result.maxY = std::max(result.maxY, y);
    }
    return result;
}

// 可移动地标是显式测试几何，颜色质心必须来自最终可见 framebuffer。
ax::Vec2 landmarkCenter(const std::vector<uint8_t>& rgba, int width)
{
    size_t count = 0;
    double xSum = 0, ySum = 0;
    for (size_t i = 0; i < rgba.size(); i += 4)
        if (rgba[i] > 245 && rgba[i + 1] < 10 && rgba[i + 2] > 245)
        {
            ++count;
            xSum += static_cast<double>((i / 4) % width);
            ySum += static_cast<double>((i / 4) / width);
        }
    REQUIRE_GT(count, 64U);
    return {static_cast<float>(xSum / count), static_cast<float>(ySum / count)};
}

// raw SHA 与 PNG SHA 均用既有引擎摘要设施；不新增图像或摘要依赖。
std::string rawSha(const std::vector<uint8_t>& bytes)
{
    return ax::utils::computeDigest(
        std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), "sha256");
}

// 一个新目录保留本次六张图片；不读取环境变量，不写产品目录或 UserDefault。
std::filesystem::path captureDirectory()
{
    const std::filesystem::path base = "/private/var/folders/jw/tr37lrb925z9hrfkxwsg4cvh0000gn/T/opencode";
    REQUIRE(std::filesystem::is_directory(base));
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int attempt = 0; attempt < 32; ++attempt)
    {
        const auto path = base / ("v3-ink-" + std::to_string(stamp) + "-" + std::to_string(attempt));
        if (std::filesystem::create_directory(path))
            return path;
    }
    FAIL("A fresh task capture directory is required");
    return {};
}

// 保存发生在完整 GPU 回调之后，父观察者可复读精确路径和摘要。
void saveCapture(ax::Image& image, const std::filesystem::path& path, float phase)
{
    REQUIRE_FALSE(std::filesystem::exists(path));
    REQUIRE(image.saveToFile(path.string(), false));
    std::ifstream stream(path, std::ios::binary);
    REQUIRE(stream.good());
    const std::string png{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    REQUIRE_FALSE(png.empty());
    std::cout << "Ink retained PNG: " << path.string() << " phaseSeconds=" << phase
              << " PNGbytes=" << png.size() << " PNGsha256=" << ax::utils::computeDigest(png, "sha256")
              << " rawSHA256=" << rawSha(pixels(image)) << '\n';
}

// 源资源字节与实际加载的表记录一起核对，不能只打印一个声明的 ID。
void resourceMetadata()
{
    const auto& row = conf::Config::instance().get<conf::ResSpineConfig>(kInkResource);
    REQUIRE_EQ(row.fileName, kInkFile);
    REQUIRE_EQ(row.binary, 1);
    REQUIRE(row.scale == Fixed::fromInt(1));
    const std::array<std::pair<const char*, const char*>, 3> files{{
        {kInkFile, "a46efc8070f125a7a6710e5ba6fbcc1016db7bf026f621c929f0061edd1687fa"},
        {"/mugen/spine/effect/tx_buff_mozhi.atlas", "6fa81455a4b6fced867d32a52aae4616ebbad8a3414cb754b1adefae446cbcba"},
        {"/mugen/spine/effect/tx_buff_mozhi.png", "b61247fbaba5ffd4048c52d02b6ac93f930c5a746c8a6b30479a4104f2727d15"}
    }};
    for (const auto& [path, expected] : files)
    {
        const auto data = ax::FileUtils::getInstance()->getDataFromFile(path);
        REQUIRE_FALSE(data.isNull());
        const auto sha = ax::utils::computeDigest(
            std::string_view(reinterpret_cast<const char*>(data.getBytes()), data.getSize()), "sha256");
        CHECK_EQ(sha, expected);
        std::cout << "Ink fixture resource: id=" << row.id << " path=" << path << " bytes=" << data.getSize()
                  << " sha256=" << sha << " authoredScale=" << row.scale.toFloatForRender() << '\n';
    }
}
}  // namespace
#endif

TEST_SUITE("InkScreenPresenter")
{
    TEST_CASE("production header capability")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        CHECK(std::is_final_v<InkScreenPresenter>);
        CHECK((std::is_constructible_v<InkScreenPresenter, ax::Node&>));
        CHECK_FALSE((std::is_convertible_v<ax::Node&, InkScreenPresenter>));
        CHECK_FALSE(std::is_copy_constructible_v<InkScreenPresenter>);
        CHECK_FALSE(std::is_copy_assignable_v<InkScreenPresenter>);
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PlaybackFixture fixture;
        fixture.presenter().update(0.0f);
        fixture.presenter().clear();
        CHECK(inkNodes(fixture.root()).empty());
#endif
    }

    TEST_CASE("configured resource uses a manual named nonlooping track")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        resourceMetadata();
        PlaybackFixture fixture;
        fixture.start();
        auto& node = onlyInk(fixture.root());
        const auto track = node.getCurrent(0);
        REQUIRE(track.valid());
        CHECK_EQ(track.trackIndex(), 0);
        CHECK_EQ(std::string(track.animationName()), kAnimation);
        CHECK(track.runtime() == MgSpineRuntime::Spine34);
        CHECK_FALSE(node.getCurrent(1).valid());
        const auto data = SpineSkeletonCache::getInstance()->getOrCreate(kInkResource);
        CHECK(node.skeletonData() == data.get());
        CHECK_EQ(node.getScaleX(), doctest::Approx(1.0f));
        CHECK_EQ(node.getScaleY(), doctest::Approx(1.0f));
        auto fresh = referenceInk();
        checkPose(node, *fresh);
        fixture.presenter().update(0.0f);
        checkPose(node, *fresh);
        // 根树已 onEnter；自动 Scheduler 时钟不得偷偷推进这条轨道。
        ax::Director::getInstance()->getScheduler()->update(0.5f);
        checkPose(node, *fresh);
        fixture.presenter().update(kMatureSeconds);
        fresh->update(kMatureSeconds);
        checkPose(onlyInk(fixture.root()), *fresh);
        const auto bounds = poseBounds(onlyInk(fixture.root()));
        REQUIRE_GT(bounds.size.width, 0.0f);
        REQUIRE_GT(bounds.size.height, 0.0f);
        fixture.presenter().update(inkDuration() - kMatureSeconds - 0.01f);
        REQUIRE_EQ(inkNodes(fixture.root()).size(), 1U);
        fixture.presenter().update(0.02f);
        CHECK(inkNodes(fixture.root()).empty());
#endif
    }

    TEST_CASE("invalid resources preserve an active occurrence")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        int32_t invalid = 0;
        SUBCASE("zero is not a stop command") {}
        SUBCASE("negative resource") { invalid = -1; }
        SUBCASE("missing configured resource")
        {
            invalid = std::numeric_limits<int32_t>::max();
            REQUIRE(conf::Config::instance().find<conf::ResSpineConfig>(invalid) == nullptr);
        }
        SUBCASE("real configured resource lacks the required animation")
        {
            const auto& rows = conf::Config::instance().table<conf::ResSpineConfig>();
            const auto found = std::find_if(rows.begin(), rows.end(), [](const auto& row) {
                return row.fileName == "/mugen/spine/effect/tx_lilimu_pugong.skel";
            });
            REQUIRE(found != rows.end());
            const auto data = SpineSkeletonCache::getInstance()->getOrCreate(found->id);
            REQUIRE(data);
            REQUIRE_FALSE(data->findAnimation(kAnimation).valid());
            invalid = found->id;
        }
        PlaybackFixture fixture;
        fixture.start();
        fixture.presenter().update(kMatureSeconds);
        auto* active = &onlyInk(fixture.root());
        const auto before = poseBounds(*active);
        fixture.presenter().consume(InkScreen{invalid});
        fixture.presenter().update(0.0f);
        REQUIRE(&onlyInk(fixture.root()) == active);
        CHECK(poseBounds(*active).equals(before));
        auto reference = referenceInk();
        reference->update(kMatureSeconds);
        reference->update(0.25f);
        fixture.presenter().update(0.25f);
        checkPose(*active, *reference);
        fixture.presenter().update(inkDuration());
        CHECK(inkNodes(fixture.root()).empty());
#endif
    }

    TEST_CASE("render time advances while simulation remains frozen")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Entry entry = Entry::Local;
        SUBCASE("present without a simulation tick") {}
        SUBCASE("presentEvents with hitstop and paused room") { entry = Entry::CallerBatch; }
        World world = battleWorld();
        const Entity player = view::playerEntity(world, 0);
        auto& pause = world.ecs().get<PauseComponent>(player);
        pause.paused = true;
        pause.freezeMs = Fixed::fromInt(1000);
        world.ecs().singleton<sim::RoomState>().paused = true;
        WorldFixture fixture(world);
        fixture.deliver(entry, world, {inkEvent(player, world.frame(), 10)});
        const auto before = worldFacts(world);
        auto fresh = referenceInk();
        checkPose(onlyInk(fixture.screen()), *fresh);
        for (int i = 0; i < 4; ++i)
        {
            fixture.deliver(entry, world, {}, 0.25f);
            fresh->update(0.25f);
        }
        checkPose(onlyInk(fixture.screen()), *fresh);
        const auto mature = poseBounds(onlyInk(fixture.screen()));
        const auto zero = referenceInk();
        CHECK_FALSE(mature.equals(poseBounds(*zero)));
        for (int i = 0; i < 3; ++i)
        {
            fixture.deliver(entry, world);
            CHECK(poseBounds(onlyInk(fixture.screen())).equals(mature));
        }
        // Local 注入列表已被明确清空，只比较之后未再变更的输入事实。
        const auto frozen = worldFacts(world);
        fixture.deliver(entry, world, {}, inkDuration());
        CHECK(inkNodes(fixture.screen()).empty());
        checkWorld(world, frozen);
        CHECK_EQ(world.frame(), before.frame);
#endif
    }

    TEST_CASE("retrigger matches a fresh start and isolates the old node")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PlaybackFixture fixture;
        fixture.start();
        fixture.presenter().update(kMatureSeconds);
        ax::RefPtr<MgSkeletonAnimation> old = &onlyInk(fixture.root());
        fixture.start();
        auto& current = onlyInk(fixture.root());
        REQUIRE(&current != old.get());
        CHECK(old->getParent() == nullptr);
        CHECK_FALSE(old->getCurrent(0).valid());
        auto fresh = referenceInk();
        checkPose(current, *fresh);
        // 已移除的旧回调不可公开取回；这里只实际推进保留的旧节点。
        old->update(inkDuration() + 0.25f);
        fixture.presenter().update(0.0f);
        CHECK(&onlyInk(fixture.root()) == &current);
        checkPose(current, *fresh);
        fixture.presenter().update(0.25f);
        fresh->update(0.25f);
        checkPose(current, *fresh);
#endif
    }

    TEST_CASE("natural completion releases after the update returns")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        int releases = 0;
        ax::AutoreleasePool pool;
        PlaybackFixture fixture;
        fixture.start();
        auto* node = &onlyInk(fixture.root());
        ax::RefPtr<MgSkeletonAnimation> retained = node;
        observeRelease(*node, releases);
        pool.clear();
        const float duration = inkDuration();
        SUBCASE("completion callback marks only until skeleton update unwinds")
        {
            // 调用正式骨架的公开 update，保留生产监听器，不覆盖或伪造回调。
            node->update(duration + 0.01f);
            CHECK_EQ(releases, 0);
            REQUIRE(node->getParent() != nullptr);
            fixture.presenter().update(0.0f);
        }
        SUBCASE("presenter advances through the actual duration")
        {
            fixture.presenter().update(duration - 0.01f);
            REQUIRE_EQ(releases, 0);
            REQUIRE(node->getParent() != nullptr);
            fixture.presenter().update(0.02f);
        }
        CHECK(inkNodes(fixture.root()).empty());
        CHECK(retained->getParent() == nullptr);
        CHECK_FALSE(retained->getCurrent(0).valid());
        retained.reset();
        pool.clear();
        CHECK_EQ(releases, 1);
        fixture.presenter().update(duration);
        CHECK(inkNodes(fixture.root()).empty());
#endif
    }

    TEST_CASE("clear and destruction preserve unrelated screen children")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PlaybackFixture fixture;
        ax::RefPtr<ax::Node> unrelated = ax::Node::create();
        fixture.root().addChild(unrelated.get());
        // 实际 DisplaySpine 拥有自己的同根节点，Ink 不得清理它。
        DisplaySpinePresenter display(fixture.root());
        display.consume(DisplaySpine{0, {{kInkResource}}});
        auto* displayNode = fixture.root().getChildByName("display_spine");
        REQUIRE(displayNode);
        BossWarningPresenter warning(fixture.root());
        auto* warningRoot = fixture.root().getChildByName("bossWarningScreen");
        REQUIRE(warningRoot);
        const bool warningVisible = warningRoot->isVisible();
        fixture.start();
        ax::RefPtr<MgSkeletonAnimation> retained;
        for (auto* candidate : inkNodes(fixture.root()))
            if (candidate != displayNode)
                retained = candidate;
        REQUIRE(retained.get());
        SUBCASE("explicit clear is idempotent")
        {
            fixture.presenter().clear();
            fixture.presenter().clear();
        }
        SUBCASE("destructor with retained old skeleton") { fixture.destroy(); }
        CHECK(retained->getParent() == nullptr);
        CHECK_FALSE(retained->getCurrent(0).valid());
        retained->update(inkDuration() + 0.1f);
        CHECK(unrelated->getParent() == &fixture.root());
        CHECK(displayNode->getParent() == &fixture.root());
        CHECK(warningRoot->getParent() == &fixture.root());
        CHECK_EQ(warningRoot->isVisible(), warningVisible);
        CHECK_EQ(fixture.root().getChildrenCount(), 3U);
        display.clear();
#endif
    }

    TEST_CASE("viewport centering is independent of world transforms")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ViewportScope viewport;
        PlaybackFixture fixture;
        fixture.parent().setPosition(71, -29);
        fixture.parent().setScale(1.1f, 0.9f);
        fixture.root().setPosition(-13, 37);
        fixture.root().setScale(0.8f, 1.2f);
        auto* worldPlane = ax::Node::create();
        fixture.parent().addChild(worldPlane);
        fixture.start();
        for (const auto size : {ax::Size(1136, 640), ax::Size(1280, 720)})
        {
            viewport.set(size.width, size.height);
            // 刻意制造非零 visibleOrigin，检查的是当前视口而非固定设计中心。
            ax::Director::getInstance()->getRenderView()->setDesignResolutionSize(
                size.width * 0.8f, size.height, ResolutionPolicy::NO_BORDER);
            auto* director = ax::Director::getInstance();
            const auto origin = director->getVisibleOrigin();
            const auto visible = director->getVisibleSize();
            REQUIRE(std::abs(origin.x) + std::abs(origin.y) > 0.01f);
            worldPlane->setPosition(280, -130);
            worldPlane->setScale(1.7f);
            worldPlane->setRotation(9.0f);
            fixture.presenter().update(0.0f);
            auto& node = onlyInk(fixture.root());
            const ax::Vec2 expected(origin.x + visible.width * 0.5f, origin.y + visible.height * 0.5f);
            const auto actual = fixture.root().convertToWorldSpace(node.getPosition());
            CHECK_EQ(actual.x, doctest::Approx(expected.x));
            CHECK_EQ(actual.y, doctest::Approx(expected.y));
            auto fresh = referenceInk();
            checkPose(node, *fresh);
            CHECK_EQ(node.getScaleX(), doctest::Approx(1.0f));
            CHECK_EQ(node.getScaleY(), doctest::Approx(1.0f));
        }
#endif
    }

    TEST_CASE("presentEvents requires an exact nonzero follow handle")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        World world = battleWorld();
        const Entity player = view::playerEntity(world, 0);
        WorldFixture fixture(world);
        fixture.presenter().setFollowEntity({});
        fixture.deliver(Entry::CallerBatch, world, {inkEvent({}, 0, 0), inkEvent(player, 0, 0)});
        CHECK(inkNodes(fixture.screen()).empty());
        fixture.presenter().setFollowEntity(player);
        const Entity other = world.ecs().create();
        fixture.deliver(Entry::CallerBatch, world, {inkEvent(other, 0, 0)});
        CHECK(inkNodes(fixture.screen()).empty());
        world.ecs().destroy(other);
        world.ecs().flushDestroyed();
        const Entity recycled = world.ecs().create();
        REQUIRE_EQ(recycled.index(), other.index());
        REQUIRE_NE(recycled.generation(), other.generation());
        fixture.presenter().setFollowEntity(recycled);
        fixture.deliver(Entry::CallerBatch, world, {inkEvent(other, 0, 0)});
        CHECK(inkNodes(fixture.screen()).empty());
        fixture.deliver(Entry::CallerBatch, world, {inkEvent(recycled, 0, 0)});
        auto fresh = referenceInk();
        checkPose(onlyInk(fixture.screen()), *fresh);
#endif
    }

    TEST_CASE("bootstrap future and old-entry filters remain unchanged")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Entry entry = Entry::Local;
        SUBCASE("present") {}
        SUBCASE("presentEvents") { entry = Entry::CallerBatch; }
        World world = battleWorld();
        const Entity player = view::playerEntity(world, 0);
        WorldFixture fixture(world);
        fixture.deliver(entry, world, {inkEvent(player, 1, 0)});
        CHECK(inkNodes(fixture.screen()).empty());
        fixture.deliver(entry, world, {inkEvent(player, 0, 1)});
        REQUIRE_EQ(inkNodes(fixture.screen()).size(), 1U);
        transfer(world, world.setup().roomId);
        fixture.deliver(entry, world);
        CHECK(inkNodes(fixture.screen()).empty());
        const auto entered = view::readMapPresentation(world).enteredFrame;
        REQUIRE_GT(entered, 0U);
        tick(world);
        fixture.deliver(entry, world, {inkEvent(player, entered - 1, 20), inkEvent(player, entered, 21),
                                       inkEvent(player, world.frame() + 1, 22)});
        CHECK(inkNodes(fixture.screen()).empty());
        fixture.deliver(entry, world, {inkEvent(player, world.frame(), 23)});
        CHECK_EQ(inkNodes(fixture.screen()).size(), 1U);
#endif
    }

    TEST_CASE("sequence and caller-owned batch ordering remain distinct")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Entry entry = Entry::Local;
        SUBCASE("present advances over rejected future sequence") {}
        SUBCASE("presentEvents accepts repeated and decreasing sequence") { entry = Entry::CallerBatch; }
        World world = battleWorld();
        const Entity player = view::playerEntity(world, 0);
        WorldFixture fixture(world);
        fixture.deliver(entry, world, {inkEvent(player, 0, 10)}, kMatureSeconds);
        ax::RefPtr<MgSkeletonAnimation> old = &onlyInk(fixture.screen());
        fixture.deliver(entry, world, {inkEvent(player, 0, 10)});
        auto fresh = referenceInk();
        if (entry == Entry::Local)
        {
            REQUIRE(&onlyInk(fixture.screen()) == old.get());
            fresh->update(kMatureSeconds);
        }
        else
        {
            REQUIRE(old->getParent() == nullptr);
            REQUIRE(&onlyInk(fixture.screen()) != old.get());
        }
        checkPose(onlyInk(fixture.screen()), *fresh);
        // future 的 seq 也被本地游标越过，不得在下一帧重新解释。
        fixture.deliver(entry, world, {inkEvent(player, world.frame() + 1, 50)});
        tick(world);
        ax::RefPtr<MgSkeletonAnimation> before = &onlyInk(fixture.screen());
        fixture.deliver(entry, world, {inkEvent(player, world.frame(), 50)});
        if (entry == Entry::Local)
            CHECK(&onlyInk(fixture.screen()) == before.get());
        else
            CHECK(before->getParent() == nullptr);
        // 先让旧实例离开零姿态，再检验同一批次的相同及递减 seq。
        // 第一条无效事实不能让调用方拥有的下一条有效事实被额外去重。
        for (const bool decreasing : {false, true})
        {
            fixture.deliver(entry, world, {}, 0.25f);
            const auto aged = poseBounds(onlyInk(fixture.screen()));
            const uint64_t high = decreasing ? 90 : 80;
            const uint64_t accepted = decreasing ? 89 : 80;
            fixture.deliver(entry, world, {inkEvent(player, world.frame(), high, 0),
                                           inkEvent(player, world.frame(), accepted),
                                           inkEvent(player, world.frame(), accepted, 0)});
            if (entry == Entry::CallerBatch)
            {
                auto zero = referenceInk();
                checkPose(onlyInk(fixture.screen()), *zero);
            }
            else
                CHECK(poseBounds(onlyInk(fixture.screen())).equals(aged));
        }
#endif
    }

    TEST_CASE("both presentation entries apply one render delta per call")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Entry entry = Entry::Local;
        SUBCASE("present catch-up then empty frames") {}
        SUBCASE("presentEvents catch-up then empty frames") { entry = Entry::CallerBatch; }
        World world = battleWorld();
        const Entity player = view::playerEntity(world, 0);
        for (int i = 0; i < 4; ++i)
            tick(world);
        WorldFixture fixture(world);
        fixture.deliver(entry, world, {}, 0.0f);
        REQUIRE(inkNodes(fixture.screen()).empty());
        std::vector<PresentationEvent> catchup;
        for (uint64_t i = 1; i <= 4; ++i)
            catchup.push_back(inkEvent(player, i, i));
        fixture.deliver(entry, world, catchup, 0.25f);
        auto fresh = referenceInk();
        fresh->update(0.25f);
        checkPose(onlyInk(fixture.screen()), *fresh);
        for (int i = 0; i < 3; ++i)
        {
            fixture.deliver(entry, world, {}, 0.25f);
            fresh->update(0.25f);
            checkPose(onlyInk(fixture.screen()), *fresh);
        }
        fixture.deliver(entry, world, {}, inkDuration() - 1.01f);
        REQUIRE_EQ(inkNodes(fixture.screen()).size(), 1U);
        fixture.deliver(entry, world, {}, 0.02f);
        CHECK(inkNodes(fixture.screen()).empty());
#endif
    }

    TEST_CASE("room and map changes clear on empty event batches")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Entry entry = Entry::Local;
        SUBCASE("present") {}
        SUBCASE("presentEvents") { entry = Entry::CallerBatch; }
        World world = battleWorld();
        const Entity player = view::playerEntity(world, 0);
        WorldFixture fixture(world);
        fixture.deliver(entry, world, {inkEvent(player, world.frame(), 1)}, 0.25f);
        ax::RefPtr<MgSkeletonAnimation> old = &onlyInk(fixture.screen());
        auto reference = referenceInk();
        reference->update(0.25f);
        checkPose(*old, *reference);
        fixture.presenter().loadMap(view::readMapPresentation(world).mapKey);
        REQUIRE(&onlyInk(fixture.screen()) == old.get());
        checkPose(*old, *reference);
        fixture.deliver(entry, world);
        REQUIRE(&onlyInk(fixture.screen()) == old.get());
        checkPose(*old, *reference);
        uint64_t seq = 10;
        for (const int change : {0, 1, 2})
        {
            if (change != 0)
                fixture.deliver(entry, world, {inkEvent(player, world.frame(), seq++)});
            REQUIRE_EQ(inkNodes(fixture.screen()).size(), 1U);
            ax::RefPtr<MgSkeletonAnimation> current = &onlyInk(fixture.screen());
            const int32_t destination = change == 0 ? view::readMapPresentation(world).roomId :
                                           destinationRoom(world, change == 1);
            transfer(world, destination);
            fixture.deliver(entry, world);
            CHECK(inkNodes(fixture.screen()).empty());
            CHECK(current->getParent() == nullptr);
            // P11 事件须晚于 P12 entry，才属于新房间。
            tick(world);
        }
        old->update(inkDuration() + 0.1f);
        fixture.deliver(entry, world);
        CHECK(inkNodes(fixture.screen()).empty());
#endif
    }

    TEST_CASE("observable rewind clears and admits the lower sequence again")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        // 两种公开回退事实均可观察；没有发明同帧或前进 resync 通知。
        const auto exercise = [](Entry entry, bool changedEntry) {
            World world = battleWorld();
            const Entity player = view::playerEntity(world, 0);
            tick(world);
            ByteBuffer earlier;
            world.serialize(earlier);
            const auto earlierEntry = view::readMapPresentation(world);
            if (changedEntry)
                transfer(world, world.setup().roomId);
            tick(world);
            WorldFixture fixture(world);
            fixture.deliver(entry, world, {inkEvent(player, world.frame(), 100)});
            ax::RefPtr<MgSkeletonAnimation> old = &onlyInk(fixture.screen());
            earlier.resetPosition();
            REQUIRE(world.deserialize(earlier));
            REQUIRE(view::readMapPresentation(world) == earlierEntry);
            fixture.deliver(entry, world);
            CHECK(inkNodes(fixture.screen()).empty());
            CHECK(old->getParent() == nullptr);
            fixture.deliver(entry, world, {inkEvent(player, world.frame(), 1)});
            auto fresh = referenceInk();
            checkPose(onlyInk(fixture.screen()), *fresh);
            old->update(inkDuration() + 0.1f);
            fixture.deliver(entry, world);
            REQUIRE_EQ(inkNodes(fixture.screen()).size(), 1U);
        };
        SUBCASE("present same-entry backwards frame") { exercise(Entry::Local, false); }
        SUBCASE("presentEvents same-entry backwards frame") { exercise(Entry::CallerBatch, false); }
        SUBCASE("present earlier entry identity") { exercise(Entry::Local, true); }
        SUBCASE("presentEvents earlier entry identity") { exercise(Entry::CallerBatch, true); }
#endif
    }

    TEST_CASE("invalid removal facts cannot stop valid injected playback")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Entry entry = Entry::Local;
        SUBCASE("present") {}
        SUBCASE("presentEvents") { entry = Entry::CallerBatch; }
        World world = battleWorld();
        const Entity player = view::playerEntity(world, 0);
        WorldFixture fixture(world);
        fixture.deliver(entry, world, {inkEvent(player, 0, 10)}, 0.25f);
        ax::RefPtr<MgSkeletonAnimation> active = &onlyInk(fixture.screen());
        // 当前转换丢失 apply/remove 区分；本测试仅注入其无效 id0 形状。
        auto removal = inkEvent(player, world.frame(), 11, 0);
        auto unrelated = removal;
        unrelated.seq = 12;
        unrelated.payload = WhiteFrame{false};
        fixture.deliver(entry, world, {removal, unrelated}, 0.25f);
        REQUIRE(&onlyInk(fixture.screen()) == active.get());
        auto fresh = referenceInk();
        fresh->update(0.25f);
        fresh->update(0.25f);
        checkPose(*active, *fresh);
        fixture.deliver(entry, world, {}, inkDuration());
        CHECK(inkNodes(fixture.screen()).empty());
#endif
    }

    TEST_CASE("real pixels remain screen fixed at both viewports")
    {
        REQUIRE_MESSAGE(MG_INK_HAS_HEADER, "Missing production capability: mugen/render/battle/InkScreenPresenter.h");
#if MG_INK_HAS_HEADER
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        resourceMetadata();
        const auto output = captureDirectory();
        ViewportScope viewport;
        for (const auto size : {ax::Size(1136, 640), ax::Size(1280, 720)})
        {
            // 所有内层对象先析构，再退出该池；绝不提前清理仍有内层池的旧池。
            ax::AutoreleasePool viewportPool("InkScreenPresenter.viewport");
            viewport.set(size.width, size.height);
            ghost_render_test::SceneScope scene;
            // 只设独立相机的对照清屏色，不改 Ink 的透明度、缩放或 authored 覆盖。
            auto* background = ax::CameraBackgroundBrush::createColorBrush({0.75f, 0.75f, 0.75f, 1.0f}, 1.0f);
            REQUIRE(background);
            ax::Director::getInstance()->getRunningScene()->getDefaultCamera()->setBackgroundBrush(background);
            World world = battleWorld();
            WorldFixture fixture(world, true);
            const Entity player = view::playerEntity(world, 0);
            fixture.deliver(Entry::CallerBatch, world);
            // 保留真实生产树，但本像素证据只比较明确的地标和 Ink。
            for (auto* child : fixture.plane().getChildren())
                child->setVisible(false);
            auto* landmark = ax::DrawNode::create();
            REQUIRE(landmark);
            landmark->drawSolidRect({-12, -12}, {12, 12}, {1, 0, 1, 1});
            landmark->setPosition(size.width * 0.2f, size.height * 0.25f);
            // 明确的诊断地标保持可见，不能把它的遮挡当作 Ink 覆盖。
            landmark->setGlobalZOrder(10.0f);
            fixture.plane().addChild(landmark);
            auto camera = VirtualCamera::create();
            REQUIRE(camera);
            camera->setViewPortSize(size);
            camera->setRegion({size.width * 4, size.height * 4});
            camera->setEnableCollision(false);
            camera->setSmoothSpeed(0.0f);
            // WorldPresenter 自身也会写 plane；每次明确应用公开相机输出，
            // 不依赖另一拥有者未知的 setCall 缓存是否认为变换已提交。
            const auto applyCamera = [&](float delta = 0.0f) {
                camera->doUpdate(delta);
                fixture.plane().setPosition(camera->getViewPosition() + camera->getShakeOffset());
                fixture.plane().setScale(camera->getZoom());
            };
            camera->setFocusPosition({size.width * 0.5f, size.height * 0.5f});
            camera->snapToFocus();
            applyCamera();
            const auto renderWorld = worldFacts(world);
            const auto blankImage = framebuffer();
            const auto blank = pixels(*blankImage);
            const auto firstLandmark = landmarkCenter(blank, blankImage->getWidth());
            landmark->setVisible(false);
            const auto emptyImage = framebuffer(false);
            const auto empty = pixels(*emptyImage);
            fixture.deliver(Entry::CallerBatch, world, {inkEvent(player, world.frame(), 0)}, kMatureSeconds);
            applyCamera();
            auto& active = onlyInk(fixture.screen());
            auto reference = referenceInk();
            reference->update(kMatureSeconds);
            checkPose(active, *reference);
            const auto inkOnlyImage = framebuffer();
            const auto inkOnly = pixels(*inkOnlyImage);
            auto* renderer = ax::Director::getInstance()->getRenderer();
            REQUIRE_GT(renderer->getDrawnBatches(), 0U);
            REQUIRE_GT(renderer->getDrawnVertices(), 0U);
            const auto coverage = difference(inkOnly, empty, inkOnlyImage->getWidth());
            REQUIRE_GT(coverage.count, 64U);
            REQUIRE_GT(coverage.total, 0U);
            landmark->setVisible(true);
            const auto matureImage = framebuffer();
            const auto mature = pixels(*matureImage);
            const auto visibleFirst = landmarkCenter(mature, matureImage->getWidth());
            CHECK_LT(visibleFirst.distance(firstLandmark), 1.0f);
            const auto matureCoverage = difference(mature, blank, matureImage->getWidth());
            REQUIRE_GT(matureCoverage.count, 64U);
            auto* director = ax::Director::getInstance();
            const auto* view = director->getRenderView();
            const auto origin = director->getVisibleOrigin();
            const auto visible = director->getVisibleSize();
            REQUIRE_EQ(visible.width, doctest::Approx(size.width));
            REQUIRE_EQ(visible.height, doctest::Approx(size.height));
            REQUIRE_EQ(matureImage->getWidth(), static_cast<int>(size.width));
            REQUIRE_EQ(matureImage->getHeight(), static_cast<int>(size.height));
            const auto center = active.getParent()->convertToWorldSpace(active.getPosition());
            CHECK_EQ(center.x, doctest::Approx(origin.x + visible.width * 0.5f));
            CHECK_EQ(center.y, doctest::Approx(origin.y + visible.height * 0.5f));
            auto* driver = ax::backend::DriverBase::getInstance();
            REQUIRE(driver);
            std::cout << "Ink GPU metadata: view=" << view->getViewName()
                      << " frame=" << view->getFrameSize().x << 'x' << view->getFrameSize().y
                      << " design=" << view->getDesignResolutionSize().x << 'x' << view->getDesignResolutionSize().y
                      << " visible=" << visible.width << 'x' << visible.height
                      << " origin=" << origin.x << ',' << origin.y
                      << " framebuffer=" << matureImage->getWidth() << 'x' << matureImage->getHeight()
                      << " contentScale=" << director->getContentScaleFactor()
                      << " viewScale=" << view->getScaleX() << ',' << view->getScaleY()
                      << " retina=" << view->getRetinaFactor() << " frameZoom=" << view->getFrameZoomFactor()
                      << " backend=" << driver->getVersion() << " device=" << driver->getRenderer()
                      << " shaderVersion=" << driver->getShaderVersion() << " spine=3.4 animation=animation"
                      << " duration=" << inkDuration() << " phase=" << kMatureSeconds
                      << " inkPixels=" << coverage.count << " channelDeltaSum=" << coverage.total
                      << " bounds=" << coverage.minX << ',' << coverage.minY << ".." << coverage.maxX << ',' << coverage.maxY
                      << " coverageFraction=" << static_cast<double>(coverage.count) /
                             (matureImage->getWidth() * matureImage->getHeight())
                      << " touchesImageEdge=" << (coverage.minX == 0 || coverage.minY == 0 ||
                             coverage.maxX + 1 == matureImage->getWidth() || coverage.maxY + 1 == matureImage->getHeight())
                      << " worldFrame=" << renderWorld.frame << " worldHash=" << renderWorld.hash
                      << " snapshotBytes=" << renderWorld.bytes.size() << '\n';
            const std::string prefix = std::to_string(static_cast<int>(size.width)) + "x" +
                                       std::to_string(static_cast<int>(size.height));
            saveCapture(*matureImage, output / (prefix + "-mature.png"), kMatureSeconds);
            // 重复零 delta 与空批次不能改变姿态或像素。
            fixture.deliver(Entry::CallerBatch, world);
            applyCamera();
            CHECK(pixels(*framebuffer()) == mature);
            // 同一动画相位，实际世界平移、缩放、震屏；地标必须在 framebuffer 中移动。
            camera->setZoom(1.2f);
            camera->setFocusPosition({size.width * 0.5f + 70.0f, size.height * 0.5f - 40.0f});
            REQUIRE(camera->shake(27, 19, 1000, 2, "d", 1));
            applyCamera(0.0625f);
            applyCamera();
            REQUIRE_GT(camera->getShakeOffset().length(), 1.0f);
            const auto cameraImage = framebuffer();
            const auto moved = pixels(*cameraImage);
            const auto secondLandmark = landmarkCenter(moved, cameraImage->getWidth());
            CHECK_GT(secondLandmark.distance(visibleFirst), 20.0f);
            CHECK_GT(difference(mature, moved, cameraImage->getWidth()).count, 64U);
            saveCapture(*cameraImage, output / (prefix + "-camera.png"), kMatureSeconds);
            landmark->setVisible(false);
            const auto fixedInk = pixels(*framebuffer());
            CHECK(fixedInk == inkOnly);
            checkPose(onlyInk(fixture.screen()), *reference);
            // 重触发的成熟帧与全新生产拥有者的成熟帧作原始像素比较。
            fixture.deliver(Entry::CallerBatch, world, {inkEvent(player, world.frame(), 0)}, kMatureSeconds);
            applyCamera();
            const auto restarted = pixels(*framebuffer());
            CHECK(restarted == inkOnly);
            fixture.screen().setVisible(false);
            ax::RefPtr<ax::Node> freshRoot = ax::Node::create();
            REQUIRE(freshRoot.get());
            ax::Director::getInstance()->getRunningScene()->addChild(freshRoot.get(), 1);
            {
                InkScreenPresenter fresh(*freshRoot);
                fresh.consume(InkScreen{kInkResource});
                fresh.update(kMatureSeconds);
                CHECK(pixels(*framebuffer()) == restarted);
                fresh.clear();
                CHECK(pixels(*framebuffer(false)) == empty);
                ax::Director::getInstance()->getRenderer()->render();
            }
            freshRoot->removeFromParent();
            fixture.screen().setVisible(true);
            landmark->setVisible(true);
            fixture.deliver(Entry::CallerBatch, world, {}, inkDuration() - kMatureSeconds + 0.01f);
            applyCamera();
            CHECK(inkNodes(fixture.screen()).empty());
            const auto finishedImage = framebuffer();
            const auto finished = pixels(*finishedImage);
            // 相同 camera 和可见地标下，完成帧必须等于没有 Ink 的实际控制帧。
            fixture.screen().setVisible(false);
            CHECK(pixels(*framebuffer()) == finished);
            landmarkCenter(finished, finishedImage->getWidth());
            landmark->setVisible(false);
            CHECK(pixels(*framebuffer()) == empty);
            saveCapture(*finishedImage, output / (prefix + "-finished.png"), inkDuration() + 0.01f);
            checkWorld(world, renderWorld);
            std::cout << "Ink landmark framebuffer centers: " << visibleFirst.x << ',' << visibleFirst.y
                      << " -> " << secondLandmark.x << ',' << secondLandmark.y
                      << " fixedInkSHA256=" << rawSha(fixedInk) << '\n';
            // 最后一次真实帧和所有读回已完成，之后才拆节点、场景、相机和内层池。
            fixture.root().removeFromParent();
            ax::Director::getInstance()->getRenderer()->render();
        }
        size_t pngCount = 0;
        for (const auto& entry : std::filesystem::directory_iterator(output))
            pngCount += entry.path().extension() == ".png" ? 1U : 0U;
        CHECK_EQ(pngCount, 6U);
        std::cout << "Ink observer capture directory: " << output.string() << '\n';
#endif
    }
}

#undef MG_INK_HAS_HEADER
