#include "doctest/doctest.h"

#include "mugen/render/battle/BossWarningPresenter.h"

#if defined(RUNTIME_IN_AXMOL) && MG_SPINE_USE_3_4

#    include "../TestsHeadless/support/ScopedConfigOverride.h"
#    include "FairyGUI.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/conf/battle/BossWarningDef.h"
#    include "mugen/core/io/FileUtils.h"
#    include "mugen/render/battle/WorldPresenter.h"
#    include "mugen/render/spine/InnerSpine34Animation.h"
#    include "mugen/render/spine/MgSkeletonAnimation.h"
#    include "mugen/render/spine/SpineSkeletonCache.h"
#    include "mugen/sim/room/RoomRules.h"
#    include "vfs/VirtualFileSystem.h"

#    include <algorithm>
#    include <chrono>
#    include <functional>
#    include <limits>
#    include <string_view>
#    include <thread>

namespace
{
using namespace mugen;

// 控制台测试同样使用真实设备、资源缓存和 Spine 运行时。
bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("BossWarningPresenter", ax::Rect(0, 0, 1136, 640));
        if (!view)
            return false;
        director->setRenderView(view);
        view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    }
    auto& config = conf::Config::instance();
    return config.loaded() || config.load("/mugen/config/config.bin");
}

// 只从公开显示树观察实例，不访问 Presenter 私有状态。
ax::Node* findNode(ax::Node& root, const std::string& name)
{
    for (auto* child : root.getChildren())
    {
        if (child->getName() == name)
            return child;
        if (auto* found = findNode(*child, name))
            return found;
    }
    return nullptr;
}

// 所有异步完成均经真实主线程队列交付。
bool waitUntil(const std::function<bool()>& ready)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!ready() && std::chrono::steady_clock::now() < deadline)
    {
        ax::Director::getInstance()->getScheduler()->update(1.0f / 60.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return ready();
}

// 等待两份共享数据，也排空此前合并在同一加载请求上的回调。
bool settleResources(int32_t background, int32_t boss)
{
    auto completed = std::make_shared<int>(0);
    for (const int32_t id : {background, boss})
        SpineSkeletonCache::getInstance()->loadAsync(id, [completed](MgSkeletonDataPtr) { ++*completed; });
    return waitUntil([completed]() { return *completed == 2; });
}

// 原生轨道与骨骼是被测显示实例的真实渲染结果。
InnerSpine34Animation& inner(MgSkeletonAnimation& node)
{
    REQUIRE_EQ(node.getChildrenCount(), 1U);
    auto* result = dynamic_cast<InnerSpine34Animation*>(node.getChildren().at(0));
    REQUIRE(result);
    return *result;
}

MgSkeletonAnimation& track(ax::Node& root, const char* name)
{
    auto* node = dynamic_cast<MgSkeletonAnimation*>(findNode(root, name));
    REQUIRE(node);
    return *node;
}

// 时间不只检查 Presenter 元数据，还核对真实轨道时间与非空几何。
void checkTime(MgSkeletonAnimation& node, float seconds)
{
    auto& animation = inner(node);
    auto* entry = animation.getCurrent(0);
    REQUIRE(entry);
    CHECK_EQ(entry->time, doctest::Approx(seconds));
    CHECK_FALSE(entry->loop);
    CHECK_GT(entry->endTime, 1000.0f);
    REQUIRE_GT(animation.getSkeleton()->slotsCount, 0);
    CHECK_GT(node.getBoundingBox().size.width, 0.0f);
    CHECK_GT(node.getBoundingBox().size.height, 0.0f);
}

// 一根带真实 region attachment 的骨骼；三条不同长度的位移动画用于观察独立尾段。
// 3.4 解析器无条件复制 skeleton 的 hash 与 spine，二者都必须提供字符串。
constexpr std::string_view kFixtureSkeleton = R"json({
  "skeleton":{"hash":"boss-warning-presenter-fixture","spine":"3.4.02","width":16,"height":16},
  "bones":[{"name":"root"}],
  "slots":[{"name":"slot","bone":"root","attachment":"tile"}],
  "skins":{"default":{"slot":{"tile":{"width":16,"height":16}}}},
  "animations":{
    "back":{"bones":{"root":{"translate":[{"time":0,"x":0},{"time":1,"x":60}]}}},
    "enter":{"bones":{"root":{"translate":[{"time":0,"x":0},{"time":2,"x":120}]}}},
    "front":{"bones":{"root":{"translate":[{"time":0,"x":0},{"time":3,"x":180}]}}}
  }
})json";

// 使用正式纹理解码与图集上传路径，不使用空骨架或替代播放器。
constexpr std::string_view kFixtureAtlas =
    "pixel.png\nsize: 16,16\nformat: RGBA8888\nfilter: Linear,Linear\nrepeat: none\n"
    "tile\n  rotate: false\n  xy: 0,0\n  size: 16,16\n  orig: 16,16\n  offset: 0,0\n  index: -1\n";

// 临时内存挂载和配置行均由测试作用域恢复；生产数据及磁盘文件不改写。
class WarningAssets
{
public:
    WarningAssets()
        : m_background(conf::Config::instance().get<conf::ResSpineConfig>(10322)),
          m_boss(conf::Config::instance().get<conf::ResSpineConfig>(10321)),
          m_binding(conf::Config::instance().get<conf::battle::BossWarningDef>(conf::battle::kBossWarningId))
    {
        static uint64_t serial = 0;
        const std::string prefix = "/__boss_warning_presenter_test_" + std::to_string(++serial);
        std::shared_ptr<vfs::MemoryBackend> memory;
        m_mount = io::vfs()->mountMemory(prefix, {}, &memory);
        REQUIRE_NE(m_mount, 0U);
        REQUIRE(memory->addFile("warning.json", kFixtureSkeleton) == vfs::Error::OK);
        REQUIRE(memory->addFile("warning.atlas", kFixtureAtlas) == vfs::Error::OK);
        std::vector<uint8_t> png;
        REQUIRE(io::vfs()->readFile("/mugen/spine/ui/afy_fight/boss_appear_bg.png", png) == vfs::Error::OK);
        REQUIRE_FALSE(png.empty());
        REQUIRE(memory->addFile("pixel.png", std::move(png)) == vfs::Error::OK);
        m_background.value().fileName = prefix + "/warning.json";
        m_background.value().scale = "1.5"_fx;
        m_boss.value().fileName = m_background.value().fileName;
        m_boss.value().scale = "0.75"_fx;
        m_binding.value().resourceId = m_background.value().id;
        m_binding.value().animation = "back";
        m_binding.value().durationFrames = 30;
    }

    ~WarningAssets()
    {
        // 即使断言提前退出，也不留下依赖本挂载的后台解析任务。
        settleResources(backgroundId(), bossId());
        io::vfs()->unmount(m_mount);
    }

    int32_t backgroundId() { return m_background.value().id; }
    int32_t bossId() { return m_boss.value().id; }

    // 冷缓存用于晚到回调；其余用例预热后得到同步且真实的实例。
    void warm()
    {
        REQUIRE(SpineSkeletonCache::getInstance()->getOrCreate(backgroundId()));
        REQUIRE(SpineSkeletonCache::getInstance()->getOrCreate(bossId()));
    }

    sim::BossWarningView view(uint64_t elapsed = 0)
    {
        sim::BossWarningView result;
        result.present = true;
        result.blocking = elapsed > 0 && elapsed < 30;
        result.roomId = 2010101;
        result.startFrame = 4;
        result.durationFrames = 30;
        result.elapsedFrames = elapsed;
        result.resourceId = backgroundId();
        result.animation = "back";
        result.bossSpineId = bossId();
        return result;
    }

private:
    // 作用域恢复原资源路径与 authored scale。
    test::ScopedConfigOverride<conf::ResSpineConfig> m_background;
    // Boss 轨道使用独立 scale 缓存键。
    test::ScopedConfigOverride<conf::ResSpineConfig> m_boss;
    // 实际房间状态机使用同一份有效绑定。
    test::ScopedConfigOverride<conf::battle::BossWarningDef> m_binding;
    // 本用例独立的 VFS 挂载。
    vfs::MountId m_mount = 0;
};

// 不增加被观察节点引用，以实际析构发现跨帧残留。
class ReleaseObserver final : public ax::Object
{
public:
    explicit ReleaseObserver(int& destroyed) : m_destroyed(destroyed) {}
    ~ReleaseObserver() override { ++m_destroyed; }

private:
    int& m_destroyed;  // 由调用方作用域保证其生命周期。
};

void observeRelease(ax::Node& node, int& destroyed)
{
    auto* observer = new ReleaseObserver(destroyed);
    node.setUserObject(observer);
    observer->release();
}

// 进入真实状态机，但不生成不相关角色、机关或掉落物。
void enterWarning(sim::World& world, WarningAssets& assets)
{
    sim::WorldSetup setup;
    setup.roomId = 2010101;
    setup.aiEnabled = false;
    REQUIRE(world.init(setup));
    auto room = conf::Config::instance().get<conf::RoomConfig>(setup.roomId);
    room.monsterIds.clear();
    room.obstacleIds.clear();
    room.goodIds.clear();
    room.portalIds.clear();
    room.isWarning = {0, assets.bossId()};
    sim::room::rules::enter(world, room);
    for (int attempt = 0; attempt < 16 && !sim::view::readBossWarning(world).present; ++attempt)
        world.tick(sim::FrameInput{world.frame() + 1});
    REQUIRE(sim::view::readBossWarning(world).present);
    REQUIRE_EQ(sim::view::readBossWarning(world).elapsedFrames, 0U);
}

// 两条 WorldPresenter 入口均从真实 World 快照恢复，而非直接驱动警告 Presenter。
void checkWorldPath(bool eventBatch)
{
    REQUIRE(ensureResources());
    ax::AutoreleasePool pool;
    WarningAssets assets;
    assets.warm();
    sim::World world;
    enterWarning(world, assets);
    ax::Node root;
    WorldPresenter presenter(root);
    auto present = [&]() {
        const auto hash = world.hash();
        const auto status = eventBatch ? presenter.presentEvents({}, world, 1.0f, 20.0f)
                                       : presenter.present(world, 1.0f, 20.0f);
        REQUIRE(status == PresentationStatus::Presented);
        CHECK_EQ(world.hash(), hash);
    };
    present();
    auto* debugOverlay = findNode(root, "overlay");
    REQUIRE(debugOverlay);
    auto& back = track(root, "boss_warning_back");
    checkTime(back, 0.0f);
    for (int frame = 0; frame < 15; ++frame)
        world.tick(sim::FrameInput{world.frame() + 1});
    ByteBuffer snapshot;
    world.serialize(snapshot);
    present();
    checkTime(back, 0.5f);
    for (int frame = 0; frame < 30; ++frame)
        world.tick(sim::FrameInput{world.frame() + 1});
    REQUIRE_FALSE(sim::view::readBossWarning(world).blocking);
    present();
    CHECK_FALSE(back.isVisible());
    CHECK(track(root, "boss_warning_boss").isVisible());
    CHECK(track(root, "boss_warning_front").isVisible());
    snapshot.resetPosition();
    REQUIRE(world.deserialize(snapshot));
    present();
    CHECK(track(root, "boss_warning_back").isVisible());
    checkTime(track(root, "boss_warning_back"), 0.5f);
    CHECK_EQ(findNode(root, "overlay"), debugOverlay);
    const auto published = sim::view::readMapPresentation(world);
    ax::RefPtr<MgSkeletonAnimation> restoredBack = &track(root, "boss_warning_back");
    ax::RefPtr<MgSkeletonAnimation> restoredBoss = &track(root, "boss_warning_boss");
    ax::RefPtr<MgSkeletonAnimation> restoredFront = &track(root, "boss_warning_front");
    const auto checkRetained = [&] {
        REQUIRE(&track(root, "boss_warning_back") == restoredBack.get());
        REQUIRE(&track(root, "boss_warning_boss") == restoredBoss.get());
        REQUIRE(&track(root, "boss_warning_front") == restoredFront.get());
        for (auto* node : {restoredBack.get(), restoredBoss.get(), restoredFront.get()})
        {
            CHECK(node->isVisible());
            checkTime(*node, 0.5f);
        }
    };
    presenter.loadMap(published.mapKey);
    checkRetained();
    present();
    checkRetained();
    const auto warningFrame = world.frame();
    const auto setup = world.setup();
    REQUIRE(world.init(setup));
    REQUIRE(world.frame() < warningFrame);
    REQUIRE(sim::view::readMapPresentation(world).mapKey == published.mapKey);
    REQUIRE_FALSE(sim::view::readBossWarning(world).present);
    present();
    CHECK(findNode(root, "boss_warning_back") == nullptr);
    CHECK(findNode(root, "boss_warning_boss") == nullptr);
    CHECK(findNode(root, "boss_warning_front") == nullptr);
    CHECK_EQ(findNode(root, "overlay"), debugOverlay);
}
}  // namespace

TEST_SUITE("BossWarningPresenter")
{
    TEST_CASE("source resource binding creates three real nonempty ordered animations")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        const auto& config = conf::Config::instance();
        const auto& binding = config.get<conf::battle::BossWarningDef>(conf::battle::kBossWarningId);
        const auto& rooms = config.table<conf::RoomConfig>();
        const auto room = std::find_if(rooms.begin(), rooms.end(), [&](const auto& candidate) {
            return candidate.isWarning.size() > 1 && candidate.isWarning[1] > 0 &&
                   config.find<conf::ResSpineConfig>(candidate.isWarning[1]);
        });
        REQUIRE(room != rooms.end());
        sim::BossWarningView view;
        view.present = true;
        view.roomId = room->id;
        view.startFrame = 4;
        view.durationFrames = binding.durationFrames;
        view.resourceId = binding.resourceId;
        view.animation = binding.animation;
        view.bossSpineId = room->isWarning[1];
        ax::Node root;
        BossWarningPresenter presenter(root);
        presenter.reconcile(view);
        REQUIRE(settleResources(view.resourceId, view.bossSpineId));
        auto& back = track(root, "boss_warning_back");
        auto& boss = track(root, "boss_warning_boss");
        auto& front = track(root, "boss_warning_front");
        REQUIRE_EQ(back.getParent()->getChildrenCount(), 3U);
        CHECK(back.skeletonDataPtr() == front.skeletonDataPtr());
        CHECK_FALSE(back.isDataExclusive());
        CHECK_EQ(std::string(back.getCurrent().animationName()), view.animation);
        CHECK_EQ(std::string(boss.getCurrent().animationName()), "enter");
        CHECK_EQ(std::string(front.getCurrent().animationName()), "front");
        CHECK_LT(back.getLocalZOrder(), boss.getLocalZOrder());
        CHECK_LT(boss.getLocalZOrder(), front.getLocalZOrder());
        // 部分资源在零帧尚未展示附件，选每条动画的中间时刻检查真实几何。
        for (auto* node : {&back, &boss, &front})
        {
            const auto name = std::string(node->getCurrent().animationName());
            const float seconds = node->findAnimation(name).duration() * 0.5f;
            REQUIRE_GT(seconds, 0.0f);
            node->seekCurrentTrack(0, seconds);
            node->update(0.0f);
            checkTime(*node, seconds);
        }
    }

    TEST_CASE("independent tails ignore unlock and render clocks and preserve cached resource scale")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        WarningAssets assets;
        assets.warm();
        ax::Node root;
        root.setPosition(37, 19);
        root.setScale(0.8f);
        BossWarningPresenter presenter(root);
        auto view = assets.view();
        presenter.reconcile(view);
        auto& back = track(root, "boss_warning_back");
        auto& boss = track(root, "boss_warning_boss");
        auto& front = track(root, "boss_warning_front");
        for (auto* node : {&back, &boss, &front})
        {
            CHECK(node->isVisible());
            CHECK_EQ(node->getScale(), doctest::Approx(1.0f));
            checkTime(*node, 0.0f);
        }
        CHECK_EQ(back.getParent()->getScale(), doctest::Approx(1.0f));
        const auto* director = ax::Director::getInstance();
        const auto bottom = director->getVisibleOrigin() + ax::Vec2(director->getVisibleSize().width * 0.5f, 0);
        const auto anchor = back.getParent()->convertToWorldSpace(ax::Vec2::ZERO);
        CHECK_EQ(anchor.x, doctest::Approx(bottom.x));
        CHECK_EQ(anchor.y, doctest::Approx(bottom.y));
        view.elapsedFrames = 15;
        view.durationFrames = 1;
        view.blocking = false;
        presenter.reconcile(view);
        CHECK(back.isVisible());
        CHECK(boss.isVisible());
        CHECK(front.isVisible());
        checkTime(back, 0.5f);
        CHECK_EQ(inner(back).getSkeleton()->root->x, doctest::Approx(45.0f));
        CHECK_EQ(inner(boss).getSkeleton()->root->x, doctest::Approx(22.5f));
        presenter.reconcile(view);
        checkTime(back, 0.5f);
        CHECK_EQ(back.getParent()->getChildrenCount(), 3U);
        view.elapsedFrames = 31;
        presenter.reconcile(view);
        CHECK_FALSE(back.isVisible());
        CHECK(boss.isVisible());
        CHECK(front.isVisible());
        view.elapsedFrames = 61;
        presenter.reconcile(view);
        CHECK_FALSE(back.isVisible());
        CHECK_FALSE(boss.isVisible());
        CHECK(front.isVisible());
        view.elapsedFrames = 91;
        presenter.reconcile(view);
        CHECK_FALSE(back.isVisible());
        CHECK_FALSE(boss.isVisible());
        CHECK_FALSE(front.isVisible());
    }

    TEST_CASE("late asynchronous callbacks seek the current snapshot and skip finished tracks")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        WarningAssets assets;
        ax::Node root;
        BossWarningPresenter presenter(root);
        presenter.reconcile(assets.view());
        CHECK(findNode(root, "boss_warning_back") == nullptr);
        presenter.reconcile(assets.view(45));
        REQUIRE(settleResources(assets.backgroundId(), assets.bossId()));
        auto& back = track(root, "boss_warning_back");
        auto& boss = track(root, "boss_warning_boss");
        auto& front = track(root, "boss_warning_front");
        CHECK_FALSE(back.isVisible());
        CHECK(boss.isVisible());
        CHECK(front.isVisible());
        for (auto* node : {&back, &boss, &front})
            checkTime(*node, 1.5f);
        CHECK_EQ(inner(boss).getSkeleton()->root->x, doctest::Approx(67.5f));
        CHECK_EQ(inner(front).getSkeleton()->root->x, doctest::Approx(135.0f));
    }

    TEST_CASE("rollback reshows hidden tails and restores the same nodes to an earlier real pose")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        WarningAssets assets;
        assets.warm();
        ax::Node root;
        BossWarningPresenter presenter(root);
        presenter.reconcile(assets.view(100));
        auto& back = track(root, "boss_warning_back");
        auto& boss = track(root, "boss_warning_boss");
        auto& front = track(root, "boss_warning_front");
        for (auto* node : {&back, &boss, &front})
            CHECK_FALSE(node->isVisible());
        presenter.reconcile(assets.view(15));
        for (auto* node : {&back, &boss, &front})
        {
            CHECK(node->isVisible());
            checkTime(*node, 0.5f);
        }
        CHECK(&track(root, "boss_warning_back") == &back);
        CHECK(&track(root, "boss_warning_boss") == &boss);
        CHECK(&track(root, "boss_warning_front") == &front);
        CHECK_EQ(inner(front).getSkeleton()->root->x, doctest::Approx(45.0f));
        presenter.reconcile(assets.view());
        checkTime(back, 0.0f);
        CHECK_EQ(inner(back).getSkeleton()->root->x, doctest::Approx(0.0f));
    }

    TEST_CASE("occurrence identity invalidates pending loads and every room start or binding replacement")
    {
        REQUIRE(ensureResources());
        int destroyed = 0;
        ax::AutoreleasePool pool;
        WarningAssets assets;
        ax::Node root;
        BossWarningPresenter presenter(root);
        auto view = assets.view();
        presenter.reconcile(view);
        ++view.startFrame;
        view.elapsedFrames = 15;
        presenter.reconcile(view);
        REQUIRE(settleResources(assets.backgroundId(), assets.bossId()));
        REQUIRE_EQ(track(root, "boss_warning_back").getParent()->getChildrenCount(), 3U);
        checkTime(track(root, "boss_warning_back"), 0.5f);
        for (int replacement = 0; replacement < 5; ++replacement)
        {
            for (const char* name : {"boss_warning_back", "boss_warning_boss", "boss_warning_front"})
                observeRelease(track(root, name), destroyed);
            pool.clear();
            if (replacement == 0)
                ++view.roomId;
            else if (replacement == 1)
                ++view.startFrame;
            else if (replacement == 2)
                view.animation = "enter";
            else if (replacement == 3)
                view.resourceId = assets.bossId();
            else
                view.bossSpineId = assets.backgroundId();
            presenter.reconcile(view);
            CHECK_EQ(destroyed, (replacement + 1) * 3);
            CHECK_EQ(track(root, "boss_warning_back").getParent()->getChildrenCount(), 3U);
            checkTime(track(root, "boss_warning_back"), 0.5f);
        }
    }

    TEST_CASE("clear and destruction cancel pending generations and release active nodes across pool drains")
    {
        REQUIRE(ensureResources());
        int destroyed = 0;
        ax::AutoreleasePool pool;
        WarningAssets assets;
        ax::Node root;
        {
            BossWarningPresenter presenter(root);
            presenter.reconcile(assets.view());
            presenter.clear();
            REQUIRE(settleResources(assets.backgroundId(), assets.bossId()));
            CHECK(findNode(root, "boss_warning_back") == nullptr);
            presenter.reconcile(assets.view());
            for (const char* name : {"boss_warning_back", "boss_warning_boss", "boss_warning_front"})
                observeRelease(track(root, name), destroyed);
            pool.clear();
            presenter.reconcile({});
            CHECK_EQ(destroyed, 3);
            CHECK(findNode(root, "boss_warning_back") == nullptr);
        }
        CHECK_EQ(root.getChildrenCount(), 0U);
        // 新路径确保在构造器离开作用域时仍存在真实后台解析。
        WarningAssets pendingAssets;
        {
            BossWarningPresenter presenter(root);
            presenter.reconcile(pendingAssets.view());
            CHECK(findNode(root, "boss_warning_back") == nullptr);
        }
        REQUIRE(settleResources(pendingAssets.backgroundId(), pendingAssets.bossId()));
        pool.clear();
        CHECK_EQ(root.getChildrenCount(), 0U);
    }

    TEST_CASE("actual FairyGUI screen context places a nontouchable bottom centered cover above HUD")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        WarningAssets assets;
        assets.warm();
        ax::RefPtr<ax::Scene> scene(ax::Scene::create());
        auto* uiRoot = fairygui::GRoot::create(scene.get());
        REQUIRE(uiRoot);
        ax::RefPtr<fairygui::GRoot> rootOwner(uiRoot);
        scene->onEnter();
        auto* screens = fairygui::GComponent::create();
        auto* ui = fairygui::GComponent::create();
        auto* content = fairygui::GComponent::create();
        uiRoot->addChild(screens);
        uiRoot->addChild(ui);
        screens->addChild(content);
        auto* battle = ax::Node::create();
        content->displayObject()->addChild(battle, 10);
        {
            BossWarningPresenter presenter(*battle);
            presenter.reconcile(assets.view(15));
            auto* cover = uiRoot->getChild("bossWarningCover");
            REQUIRE(cover);
            CHECK_FALSE(cover->isTouchable());
            CHECK_GT(uiRoot->getChildIndex(cover), uiRoot->getChildIndex(ui));
            // 晚打开的 HUD 与连接遮罩不能改变覆盖层所属层级。
            ui->addChild(fairygui::GComponent::create());
            auto* connectionMask = fairygui::GComponent::create();
            connectionMask->setSortingOrder(std::numeric_limits<int>::max());
            uiRoot->addChild(connectionMask);
            CHECK_GT(uiRoot->getChildIndex(cover), uiRoot->getChildIndex(ui));
            CHECK_LT(uiRoot->getChildIndex(cover), uiRoot->getChildIndex(connectionMask));
            auto& back = track(*cover->displayObject(), "boss_warning_back");
            CHECK(findNode(*battle, "boss_warning_back") == nullptr);
            const auto* director = ax::Director::getInstance();
            const auto bottom = director->getVisibleOrigin() + ax::Vec2(director->getVisibleSize().width * 0.5f, 0);
            const auto position = back.getParent()->convertToWorldSpace(ax::Vec2::ZERO);
            CHECK_EQ(position.x, doctest::Approx(bottom.x));
            CHECK_EQ(position.y, doctest::Approx(bottom.y));
            CHECK_EQ(back.getScale(), doctest::Approx(1.0f));
            CHECK_EQ(back.getParent()->getScale(), doctest::Approx(1.0f));
            content->setVisible(false);
            presenter.reconcile(assets.view(15));
            CHECK_FALSE(cover->isVisible());
            content->setVisible(true);
            presenter.reconcile(assets.view(15));
            CHECK(cover->isVisible());
            presenter.clear();
            CHECK(uiRoot->getChild("bossWarningCover") == nullptr);
        }
        scene->onExit();
        uiRoot->displayObject()->removeFromParent();
    }

    TEST_CASE("WorldPresenter present reconciles real warning snapshots rewind and reset without sim writes")
    {
        checkWorldPath(false);
    }

    TEST_CASE("WorldPresenter empty presentEvents reconciles real warning snapshots rewind and reset without sim writes")
    {
        checkWorldPath(true);
    }
}

#endif  // RUNTIME_IN_AXMOL && MG_SPINE_USE_3_4
