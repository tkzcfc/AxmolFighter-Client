#include "doctest/doctest.h"
#include "WidgetTestContext.h"
#include "mugen/core/io/FileUtils.h"
#include "mugen/render/spine/MgSpineLoadPipeline.h"
#include "mugen/render/spine/SpineSkeletonCache.h"
#include "vfs/VirtualFileSystem.h"
#include "ui/widgets/common/MessageDialog.h"

#include "resource/LoadTask.h"
#include "resource/Resource.h"
#include "resource/ResourceLoaderRegistry.h"
#include "resource/ResourceLoader.h"
#include "resource/detail/LoaderCore.h"
#include "resource/builtin/FguiPackageResource.h"
#include "resource/builtin/MapResource.h"
#include "resource/builtin/SpineResource.h"
#include "ui/core/FGUIPackageManager.h"
#include "FairyGUI.h"
#include "axmol.h"

#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace gameres;

namespace
{

class FakeResource : public Resource
{
public:
    FakeResource(ResourceType type, std::string key) : Resource(type), m_key(std::move(key)) {}

    std::string getKey() const override { return m_key; }
    void releaseHold() override { ++m_releases; }
    int releases() const { return m_releases; }

private:
    std::string m_key;
    int m_releases = 0;
};

using FakePtr = std::shared_ptr<FakeResource>;

constexpr ResourceType customType(uint16_t offset)
{
    return static_cast<ResourceType>(static_cast<uint16_t>(ResourceType::CustomBegin) + offset);
}

constexpr auto kSyncType      = customType(1);  // 加载函数内同步完成
constexpr auto kAsyncType     = customType(2);  // 由测试代码在“下一帧”手动完成
constexpr auto kCompositeType = customType(3);  // 派生两个 kAsyncType 子资源
constexpr auto kFailType      = customType(4);  // 加载函数内同步失败

// 模拟真实的异步：kAsyncType 的任务先攒起来，测试代码在 tick 之后统一放行
struct AsyncQueue
{
    std::vector<LoadTaskPtr> tasks;

    void completeAll()
    {
        auto pending = std::move(tasks);
        tasks.clear();
        for (auto& t : pending)
            t->complete();
    }
};

void registerFakes(ResourceLoaderRegistry& registry, AsyncQueue& async)
{
    registry.registerType<FakeResource>(kSyncType, [](FakePtr, const LoadTaskPtr& task) { task->complete(); });
    registry.registerType<FakeResource>(kFailType, [](FakePtr, const LoadTaskPtr& task) { task->fail("nope"); });
    registry.registerType<FakeResource>(kAsyncType, [&async](FakePtr res, const LoadTaskPtr& task) {
        if (res->getKey().find("bad") != std::string::npos)
            task->fail("boom");
        else
            async.tasks.push_back(task);
    });
    registry.registerType<FakeResource>(kCompositeType, [](FakePtr res, const LoadTaskPtr& task) {
        task->spawn<FakeResource>(kAsyncType, res->getKey() + "-child-1");
        task->spawn<FakeResource>(kAsyncType, res->getKey() + "-child-2");
        task->onChildrenDone([task]() {
            if (task->anyChildFailed())
                task->fail("child failed");
            else
                task->complete();
        });
    }, 2.0f);
}

// LoaderCore 依赖 enable_shared_from_this，必须由 shared_ptr 持有
std::shared_ptr<detail::LoaderCore> makeCore(ResourceLoaderRegistry& registry)
{
    return std::make_shared<detail::LoaderCore>(registry);
}

ResourcePtr makeFake(ResourceType type, std::string key)
{
    return std::make_shared<FakeResource>(type, std::move(key));
}

constexpr const char* kBuffDescriptor = "UI/Res_BuffIcons/Res_BuffIcons.fui";

class MemoryFileOverlay final
{
public:
    MemoryFileOverlay(const char* path, std::string_view bytes)
    {
        auto memory = vfs::MemoryBackend::create();
        REQUIRE(memory->addFile(path, bytes) == vfs::Error::OK);
        m_mount = mugen::io::vfs()->mount("/", memory, {100, vfs::MountFlags::ReadOnly});
        REQUIRE(m_mount != 0);
    }
    ~MemoryFileOverlay() { CHECK(mugen::io::vfs()->unmount(m_mount) == vfs::Error::OK); }

private:
    vfs::MountId m_mount = 0;
};

class ResidentDialogFixture final
{
public:
    ResidentDialogFixture()
    {
        REQUIRE_FALSE(AppContext::exists());
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("PackageIdentity", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        m_context.create();
        REQUIRE(AppContext::exists());
        m_scene = ax::Scene::create();
        AppContext::get().init(m_scene.get());
        m_scene->onEnter();
    }
    ~ResidentDialogFixture()
    {
        AppContext::get().uiManager()->closeAll();
        m_scene->onExit();
    }

private:
    ax::RefPtr<ax::Scene> m_scene;
    gameui::test::WidgetTestContext m_context;
};

}  // namespace

TEST_SUITE("ResourceLoader.Core")
{
    TEST_CASE("one slot shares one child across two parents and finalizes in order")
    {
        ResourceLoaderRegistry registry;
        auto core = makeCore(registry);
        core->setMaxConcurrent(1);
        core->setFrameBudget(0);
        std::vector<std::string> events;
        LoadTaskPtr child;
        LoadTaskPtr first;
        bool cancelFirst = false;
        bool asyncFailure = false;
        SUBCASE("synchronous success") {}
        SUBCASE("asynchronous failure") { asyncFailure = true; }
        SUBCASE("one parent cancels with finalization queued") { cancelFirst = true; }
        registry.registerType<FakeResource>(kCompositeType, [&](FakePtr res, const LoadTaskPtr& task) {
            events.push_back(res->getKey());
            if (!first)
                first = task;
            task->spawn<FakeResource>(kAsyncType, "shared");
            task->onChildrenDone([&, res, task]() {
                events.push_back("finish " + res->getKey());
                if (task->anyChildFailed())
                    task->fail("child failed");
                else
                    task->complete();
            });
        });
        registry.registerType<FakeResource>(kAsyncType, [&](FakePtr res, const LoadTaskPtr& task) {
            events.push_back(res->getKey());
            child = task;
            if (!asyncFailure)
                task->complete();
        });
        auto a = core->addRoot(makeFake(kCompositeType, "A"));
        auto b = core->addRoot(makeFake(kCompositeType, "B"));
        // 预先将共享项列为第三个根项，两个父项才能在单名额下先后订阅同一个待加载条目。
        auto shared = core->addRoot(makeFake(kAsyncType, "shared"));
        std::vector<ResourcePtr> failed;
        core->start([&](const LoadProgress&) { core->tick(0); }, [&](const auto& result) {
            events.push_back("done");
            failed = result;
        });

        core->tick(0);
        CHECK(events == std::vector<std::string>{"A"});
        core->tick(0);
        CHECK(events == std::vector<std::string>({"A", "B"}));
        core->tick(0);
        REQUIRE(child);
        CHECK(events == std::vector<std::string>({"A", "B", "shared"}));
        if (asyncFailure)
        {
            CHECK(shared->getState() == ResourceState::Loading);
            child->fail("shared child failed");
        }
        child->complete();
        CHECK_FALSE(child->isActive());
        if (cancelFirst)
        {
            REQUIRE(first);
            first->cancel();
            first->fail("late failure");
            CHECK(first->isCancelled());
        }
        core->tick(0);
        const auto result = asyncFailure ? ResourceState::Failed : ResourceState::Loaded;
        CHECK(a->getState() == (cancelFirst ? ResourceState::Cancelled : result));
        CHECK(b->getState() == ResourceState::Loading);
        core->tick(0);
        core->tick(0);
        std::vector<std::string> expected{"A", "B", "shared"};
        if (!cancelFirst)
            expected.push_back("finish A");
        expected.push_back("finish B");
        expected.push_back("done");
        CHECK(events == expected);
        CHECK(core->isFinished());
        CHECK(b->getState() == result);
        CHECK(shared->getState() == result);
        CHECK(failed == core->getFailedResources());
        if (asyncFailure)
            CHECK(failed == std::vector<ResourcePtr>({a, b, shared}));
        else if (cancelFirst)
            CHECK(failed == std::vector<ResourcePtr>{a});
        else
            CHECK(failed.empty());
    }

    TEST_CASE("shared batch cancellation is terminal and releases only dispatched resources")
    {
        constexpr auto type = customType(53);
        auto queue = std::make_shared<AsyncQueue>();
        ResourceLoaderRegistry::getInstance().registerType<FakeResource>(
            type, [pending = std::weak_ptr<AsyncQueue>(queue)](FakePtr, const LoadTaskPtr& task) {
                if (auto active = pending.lock())
                    active->tasks.push_back(task);
            });
        int reports = 0;
        auto owner = std::make_shared<ResourceLoader>();
        auto borrower = owner;
        owner->setMaxConcurrent(1);
        auto running = owner->add<FakeResource>(type, "running");
        auto queued = owner->add<FakeResource>(type, "queued");
        owner->start([&](const LoadProgress&) { ++reports; }, [](const auto&) { FAIL("unexpected completion"); });
        auto* scheduler = ax::Director::getInstance()->getScheduler();
        for (int frame = 0; frame < 8 && queue->tasks.empty(); ++frame)
            scheduler->update(0.0f);
        REQUIRE(queue->tasks.size() == 1);
        REQUIRE(running->getState() == ResourceState::Loading);
        REQUIRE_FALSE(borrower->isFinished());
        const int beforeCancel = reports;
        owner->cancel();
        owner.reset();
        CHECK(borrower->isFinished());
        CHECK(running->getState() == ResourceState::Cancelled);
        CHECK(queued->getState() == ResourceState::Cancelled);
        const auto failed = borrower->getFailedResources();
        auto late = queue->tasks.front();
        CHECK_FALSE(late->isActive());
        late->complete();
        late->fail("late failure");
        scheduler->update(0.0f);
        CHECK(borrower->isFinished());
        CHECK(borrower->getFailedResources() == failed);
        CHECK(running->getState() == ResourceState::Cancelled);
        CHECK(queued->getState() == ResourceState::Cancelled);
        CHECK(queue->tasks.size() == 1);
        CHECK(reports == beforeCancel);
        CHECK(running->releases() == 0);
        borrower.reset();
        CHECK(running->releases() == 1);
        CHECK(queued->releases() == 0);
    }

    TEST_CASE("cancel during loading suppresses progress and completion")
    {
        ResourceLoaderRegistry registry;
        auto core = makeCore(registry);
        registry.registerType<FakeResource>(kSyncType, [&](FakePtr, const LoadTaskPtr& task) {
            core->cancel();
            task->complete();
        });
        auto item = core->addRoot(makeFake(kSyncType, "cancel"));
        core->start([](const auto&) { FAIL("unexpected progress"); },
                    [](const auto&) { FAIL("unexpected completion"); });
        core->tick(0);
        CHECK(item->getState() == ResourceState::Cancelled);
    }

    TEST_CASE("synchronous and asynchronous shared child failures finish both parents")
    {
        for (bool synchronous : {true, false})
        {
            ResourceLoaderRegistry registry;
            auto core = makeCore(registry);
            core->setMaxConcurrent(1);
            core->setFrameBudget(0);
            LoadTaskPtr child;
            int childLoads = 0;
            registry.registerType<FakeResource>(kCompositeType, [](FakePtr, const LoadTaskPtr& task) {
                task->spawn<FakeResource>(kAsyncType, "shared-failure");
                task->onChildrenDone([task]() {
                    if (task->anyChildFailed())
                        task->fail("shared child failed");
                    else
                        task->complete();
                });
            });
            registry.registerType<FakeResource>(kAsyncType, [&](FakePtr, const LoadTaskPtr& task) {
                ++childLoads;
                child = task;
                if (synchronous)
                    task->fail("synchronous child failure");
            });
            auto a = core->addRoot(makeFake(kCompositeType, "A"));
            auto b = core->addRoot(makeFake(kCompositeType, "B"));
            core->start(nullptr, nullptr);
            for (int i = 0; i < 20 && !core->isFinished(); ++i)
            {
                core->tick(0);
                if (!synchronous && child && child->isActive())
                    child->fail("asynchronous child failure");
            }
            CHECK(core->isFinished());
            CHECK(childLoads == 1);
            CHECK(a->getState() == ResourceState::Failed);
            CHECK(b->getState() == ResourceState::Failed);
            CHECK(core->getFailedResources() == std::vector<ResourcePtr>({a, b}));
        }
    }

    TEST_CASE("last holder destroyed in final progress releases shared and failed resources exactly once")
    {
        constexpr auto parentType = customType(51);
        constexpr auto childType = customType(52);
        auto& registry = ResourceLoaderRegistry::getInstance();
        registry.registerType<FakeResource>(parentType, [childType](FakePtr, const LoadTaskPtr& task) {
            task->spawn<FakeResource>(childType, "shared");
            task->onChildrenDone([task]() { task->fail("preload failed"); });
        });
        registry.registerType<FakeResource>(childType, [](FakePtr, const LoadTaskPtr& task) { task->complete(); });
        auto loader = std::make_shared<ResourceLoader>();
        auto holder = loader;
        loader->setMaxConcurrent(1);
        loader->setFrameBudget(0);
        auto a = loader->add<FakeResource>(parentType, "A");
        auto b = loader->add<FakeResource>(parentType, "B");
        auto shared = loader->add<FakeResource>(childType, "shared");
        int completions = 0;
        loader->start([&](const LoadProgress& p) {
            if (p.finishedCount != p.totalCount)
                return;
            holder->cancel();
            CHECK(a->releases() == 0);
            CHECK(shared->releases() == 0);
            holder.reset();
            CHECK(a->releases() == 1);
            CHECK(shared->releases() == 1);
        }, [&](const auto&) { ++completions; });
        loader.reset();
        auto* scheduler = ax::Director::getInstance()->getScheduler();
        for (int i = 0; i < 8; ++i)
            scheduler->update(0.0f);
        CHECK_FALSE(holder);
        CHECK(a->getState() == ResourceState::Failed);
        CHECK(b->getState() == ResourceState::Failed);
        CHECK(shared->isLoaded());
        CHECK(a->releases() == 1);
        CHECK(b->releases() == 1);
        CHECK(shared->releases() == 1);
        CHECK(completions == 0);
    }

    TEST_CASE("FairyGUI rejects conflicting descriptors before changing resident indexes")
    {
        using fairygui::UIPackage;
        auto& manager = gameui::FGUIPackageManager::getInstance();
        REQUIRE_FALSE(UIPackage::getByName("Common_Base"));
        REQUIRE_FALSE(UIPackage::getByName("Res_BuffIcons"));
        std::string residentId;
        std::string buffId;
        {
            ResidentDialogFixture fixture;
            auto* resident = UIPackage::getByName("Common_Base");
            REQUIRE(resident);
            residentId = resident->getId();
            REQUIRE(UIPackage::getById(residentId) == resident);

            std::string bytes;
            REQUIRE(mugen::io::vfs()->readFile(kBuffDescriptor, bytes) == vfs::Error::OK);
            // 保留完整导出文件，只替换等长的 ID 字段，包名和索引表不变。
            constexpr size_t idOffset = 11;
            REQUIRE(bytes.size() >= idOffset);
            const size_t idSize = (static_cast<unsigned char>(bytes[9]) << 8) | static_cast<unsigned char>(bytes[10]);
            REQUIRE(idSize == residentId.size());
            REQUIRE(idSize > 0);
            REQUIRE(bytes.size() > idOffset + idSize + 2);
            buffId = bytes.substr(idOffset, idSize);
            REQUIRE(buffId != residentId);
            SUBCASE("complete resident file under the buff path")
            {
                REQUIRE(mugen::io::vfs()->readFile("UI/Common_Base/Common_Base.fui", bytes) == vfs::Error::OK);
            }
            SUBCASE("correct name but resident ID") { bytes.replace(idOffset, idSize, residentId); }
            SUBCASE("wrong name with unused ID") { bytes.at(idOffset + idSize + 2) = 'X'; }
            SUBCASE("truncated ID") { bytes.resize(idOffset + idSize - 1); }
            SUBCASE("truncated name length") { bytes.resize(idOffset + idSize + 1); }
            SUBCASE("truncated name payload") { bytes.resize(idOffset + idSize + 3); }
            SUBCASE("unsupported compression flag") { bytes[8] = 1; }
            {
                MemoryFileOverlay overlay(kBuffDescriptor, bytes);
                const bool loaded = manager.load({"UI/Common_Base", "UI/Res_BuffIcons"});
                if (loaded)
                    manager.unload({"UI/Res_BuffIcons", "UI/Common_Base"});
                REQUIRE_FALSE(loaded);
                REQUIRE(UIPackage::getByName("Common_Base") == resident);
                REQUIRE(UIPackage::getById(residentId) == resident);
                CHECK_FALSE(UIPackage::getByName("Res_BuffIcons"));
                CHECK_FALSE(UIPackage::getById(buffId));
                CHECK_FALSE(UIPackage::getById("UI/Res_BuffIcons/Res_BuffIcons"));
                auto dialog = gameui::MessageDialog::showGlobal("Package identity test").lock();
                REQUIRE(dialog);
                REQUIRE(dialog->getContent());
                REQUIRE(dialog->getContent()->getPackageItem());
                CHECK(dialog->getContent()->getPackageItem()->owner == resident);
            }
            REQUIRE(manager.load({"UI/Res_BuffIcons"}));
            auto* restored = UIPackage::getByName("Res_BuffIcons");
            CHECK(restored != nullptr);
            CHECK(UIPackage::getById(buffId) == restored);
            manager.unload({"UI/Res_BuffIcons"});
            CHECK_FALSE(UIPackage::getByName("Res_BuffIcons"));
            CHECK_FALSE(UIPackage::getById(buffId));
            CHECK_FALSE(UIPackage::getById("UI/Res_BuffIcons/Res_BuffIcons"));
            CHECK(UIPackage::getById(residentId) == resident);
        }
        CHECK_FALSE(UIPackage::getByName("Common_Base"));
        CHECK_FALSE(UIPackage::getById(residentId));
        CHECK_FALSE(UIPackage::getById("UI/Common_Base/Common_Base"));
    }

    TEST_CASE("missing FairyGUI package rolls back only this batch and fails again on retry")
    {
        auto& manager = gameui::FGUIPackageManager::getInstance();
        const std::string existing = "UI/Panel_Pet";
        const std::string added = "UI/Panel_Weapon";
        const std::string missing = "UI/MissingResourceLoaderTestPackage";
        auto* before = fairygui::UIPackage::getByName("Panel_Pet");
        auto* other = fairygui::UIPackage::getByName("Panel_Weapon");
        REQUIRE(manager.load({existing}));
        auto* held = fairygui::UIPackage::getByName("Panel_Pet");
        CHECK_FALSE(manager.load({existing, added, existing, missing}));
        CHECK_FALSE(manager.load({missing}));
        CHECK(fairygui::UIPackage::getByName("Panel_Pet") == held);
        CHECK(fairygui::UIPackage::getByName("Panel_Weapon") == other);

        auto core = std::make_shared<detail::LoaderCore>();
        auto item = core->addRoot(std::make_shared<FguiPackageResource>(missing, false, false));
        core->start(nullptr, nullptr);
        core->tick(0);
        CHECK(item->getState() == ResourceState::Failed);
        CHECK(core->getFailedResources() == std::vector<ResourcePtr>{item});
        item->releaseHold();
        manager.unload({existing});
        CHECK(fairygui::UIPackage::getByName("Panel_Pet") == before);
    }

    TEST_CASE("synchronous completion finishes on the first tick")
    {
        ResourceLoaderRegistry registry;
        AsyncQueue async;
        registerFakes(registry, async);

        auto core = makeCore(registry);
        core->addRoot(makeFake(kSyncType, "a"));

        bool completed = false;
        core->start(nullptr, [&](const std::vector<ResourcePtr>& failed) {
            completed = true;
            CHECK(failed.empty());
        });

        core->tick(0.0f);
        CHECK(core->isFinished());
        CHECK(completed);
    }

    TEST_CASE("duplicate type + key is deduplicated")
    {
        ResourceLoaderRegistry registry;
        int callCount = 0;
        registry.registerType<FakeResource>(kSyncType, [&callCount](FakePtr, const LoadTaskPtr& task) {
            ++callCount;
            task->complete();
        });

        auto core = makeCore(registry);
        auto a    = core->addRoot(makeFake(kSyncType, "same"));
        auto b    = core->addRoot(makeFake(kSyncType, "same"));
        CHECK_EQ(a.get(), b.get());

        core->start(nullptr, nullptr);
        core->tick(0.0f);
        CHECK_EQ(callCount, 1);
    }

    TEST_CASE("Spine deduplication preserves adjacent float scales for the same skeleton and atlas")
    {
        ResourceLoader loader;
        const std::vector<std::string> atlases{"hero.atlas"};
        const float adjacent = std::nextafter(1.0f, 2.0f);
        auto first = loader.add<SpineResource>("hero.skel", atlases, 1.0f);
        auto second = loader.add<SpineResource>("hero.skel", atlases, adjacent);
        CHECK(first->getKey() != second->getKey());
        CHECK(first != second);
        CHECK(loader.add<SpineResource>("hero.skel", atlases, 1.0f) == first);
        CHECK(loader.add<SpineResource>("hero.skel", atlases, adjacent) == second);
    }

    TEST_CASE("Spine cache drops all pending waiters on shutdown and delivers the same key once after restart")
    {
        using mugen::MgSpineLoadPipeline;
        using mugen::SpineSkeletonCache;
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("SpineCacheRestart", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }

        struct Deliveries
        {
            int oldCalls = 0;
            int newCalls = 0;
            mugen::MgSkeletonDataPtr data;
        };
        auto deliveries = std::make_shared<Deliveries>();
        constexpr auto skeleton = "/mugen/spine/effect/tx_lilimu_pugong.skel";
        const std::vector<std::string> atlases{"/mugen/spine/effect/tx_lilimu_pugong.atlas"};
        // 用独立缩放避开其他用例的热缓存，关闭前不泵主线程交付。
        constexpr float scale = 0.812375f;
        MgSpineLoadPipeline::initialize();
        std::weak_ptr<int> captures[2];
        for (auto& capture : captures)
        {
            auto held = std::make_shared<int>(0);
            capture = held;
            SpineSkeletonCache::getInstance()->loadAsync(skeleton, atlases, scale, [deliveries, held](mugen::MgSkeletonDataPtr) {
                ++*held;
                ++deliveries->oldCalls;
            });
        }
        REQUIRE(deliveries->oldCalls == 0);
        for (const auto& capture : captures)
            REQUIRE_FALSE(capture.expired());
        {
            class ScopedShutdown final
            {
            public:
                ScopedShutdown() { MgSpineLoadPipeline::shutdown(); }
                ~ScopedShutdown() { MgSpineLoadPipeline::initialize(); }
            } shutdown;
            CHECK(deliveries->oldCalls == 0);
            for (const auto& capture : captures)
                CHECK(capture.expired());
        }

        auto* cache = SpineSkeletonCache::getInstance();
        cache->loadAsync(skeleton, atlases, scale, [deliveries](mugen::MgSkeletonDataPtr data) {
            ++deliveries->newCalls;
            deliveries->data = std::move(data);
        });
        CHECK(deliveries->newCalls == 0);
        auto* scheduler = director->getScheduler();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (deliveries->newCalls == 0 && std::chrono::steady_clock::now() < deadline)
        {
            scheduler->update(1.0f / 60.0f);
            std::this_thread::yield();
        }
        // 再处理已排队的投递，旧代不能触发回调或覆盖新代的缓存项。
        const auto first = deliveries->data;
        for (int frame = 0; frame < 8; ++frame)
            scheduler->update(1.0f / 60.0f);
        CHECK(deliveries->oldCalls == 0);
        CHECK(deliveries->newCalls == 1);
        REQUIRE(first);
        CHECK(cache->getOrCreate(skeleton, atlases, scale) == first);
    }

    TEST_CASE("map preloading distinguishes invalid documents and missing files from an empty manifest")
    {
        constexpr auto path = "ResourceLoaderTest/fixture.layer";
        const char* requested = path;
        std::string_view bytes = R"({"root":{}})";
        bool valid = false;
        SUBCASE("missing path") { requested = "ResourceLoaderTest/missing.layer"; }
        SUBCASE("malformed JSON") { bytes = "{"; }
        SUBCASE("invalid root") { bytes = R"({"root":[]})"; }
        SUBCASE("valid root without dependencies") { valid = true; }

        MemoryFileOverlay overlay(path, bytes);
        ResourceLoader loader;
        auto map = loader.add<MapResource>(requested);
        loader.start(nullptr, nullptr);
        auto* scheduler = ax::Director::getInstance()->getScheduler();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!loader.isFinished() && std::chrono::steady_clock::now() < deadline)
        {
            scheduler->update(0.0f);
            std::this_thread::yield();
        }
        REQUIRE(loader.isFinished());
        CHECK(map->getState() == (valid ? ResourceState::Loaded : ResourceState::Failed));
        if (valid)
            CHECK(loader.getFailedResources().empty());
        else
            CHECK(loader.getFailedResources() == std::vector<ResourcePtr>{map});
    }

    TEST_CASE("root weight comes from the registry")
    {
        ResourceLoaderRegistry registry;
        AsyncQueue async;
        registerFakes(registry, async);
        registry.setWeight(kAsyncType, 3.0f);

        auto core = makeCore(registry);
        core->addRoot(makeFake(kSyncType, "light"));    // 权重 1
        core->addRoot(makeFake(kAsyncType, "heavy"));   // 权重 3
        core->start(nullptr, nullptr);

        core->tick(0.0f);
        CHECK_EQ(core->getProgress(), doctest::Approx(0.25f));

        async.completeAll();
        CHECK_EQ(core->getProgress(), doctest::Approx(1.0f));
    }

    TEST_CASE("progress is reported only when a task finishes")
    {
        ResourceLoaderRegistry registry;
        AsyncQueue async;
        registerFakes(registry, async);

        auto core = makeCore(registry);
        core->addRoot(makeFake(kAsyncType, "a"));
        core->addRoot(makeFake(kAsyncType, "b"));

        std::vector<float> reports;
        bool completed = false;
        core->start([&](const LoadProgress& p) { reports.push_back(p.percent); }, [&](const auto&) {
            completed = true;
        });

        core->tick(0.0f);  // 首帧上报初始值 0
        core->tick(0.0f);  // 没有任务结束，不上报
        core->tick(0.0f);
        REQUIRE_EQ(reports.size(), 1);
        CHECK_EQ(reports[0], doctest::Approx(0.0f));

        async.completeAll();
        core->tick(0.0f);  // 两个任务结束，上报 100%，随后触发 onComplete
        REQUIRE_EQ(reports.size(), 2);
        CHECK_EQ(reports[1], doctest::Approx(1.0f));
        CHECK(completed);
    }

    TEST_CASE("cancel turns LoadTask methods into no-ops")
    {
        ResourceLoaderRegistry registry;
        AsyncQueue async;
        registerFakes(registry, async);

        auto core     = makeCore(registry);
        auto resource = core->addRoot(makeFake(kAsyncType, "a"));
        bool completed = false;
        core->start(nullptr, [&](const auto&) { completed = true; });
        core->tick(0.0f);
        CHECK_EQ(resource->getState(), ResourceState::Loading);

        core->cancel();
        CHECK_EQ(resource->getState(), ResourceState::Cancelled);

        async.completeAll();
        core->tick(0.0f);
        CHECK_EQ(resource->getState(), ResourceState::Cancelled);
        CHECK_FALSE(completed);
    }

    TEST_CASE("child failure makes the parent fail and is reported in onComplete")
    {
        ResourceLoaderRegistry registry;
        AsyncQueue async;
        registerFakes(registry, async);

        auto core   = makeCore(registry);
        auto parent = core->addRoot(makeFake(kCompositeType, "bad"));  // 子资源 key 含 bad，同步失败

        std::vector<ResourcePtr> failedResult;
        core->start(nullptr, [&](const std::vector<ResourcePtr>& failed) { failedResult = failed; });

        for (int i = 0; i < 10 && !core->isFinished(); ++i)
        {
            core->tick(0.0f);
            async.completeAll();
        }
        core->tick(0.0f);

        CHECK_EQ(parent->getState(), ResourceState::Failed);
        REQUIRE_EQ(failedResult.size(), 1);
        CHECK_EQ(failedResult.front().get(), parent.get());
    }

    TEST_CASE("collectHeldResources includes every started resource, including failed ones")
    {
        ResourceLoaderRegistry registry;
        AsyncQueue async;
        registerFakes(registry, async);

        auto core = makeCore(registry);
        core->setMaxConcurrent(1);
        core->addRoot(makeFake(kSyncType, "ok"));
        core->addRoot(makeFake(kFailType, "fail"));
        core->start(nullptr, nullptr);

        core->tick(0.0f);
        CHECK(core->isFinished());
        CHECK_EQ(core->collectHeldResources().size(), 2);
    }

    TEST_CASE("frame budget of 0 processes one main-thread work item per tick")
    {
        ResourceLoaderRegistry registry;
        AsyncQueue async;
        registerFakes(registry, async);

        auto core = makeCore(registry);
        core->setFrameBudget(0.0f);
        core->addRoot(makeFake(kSyncType, "a"));
        core->addRoot(makeFake(kSyncType, "b"));
        core->addRoot(makeFake(kSyncType, "c"));
        core->start(nullptr, nullptr);

        core->tick(0.0f);
        CHECK_FALSE(core->isFinished());
        core->tick(0.0f);
        CHECK_FALSE(core->isFinished());
        core->tick(0.0f);
        CHECK(core->isFinished());
    }

    TEST_CASE("composite finalization (onChildrenDone) is also deferred by the frame budget")
    {
        ResourceLoaderRegistry registry;
        AsyncQueue async;
        registerFakes(registry, async);

        auto core = makeCore(registry);
        core->setFrameBudget(0.0f);
        core->addRoot(makeFake(kCompositeType, "composite"));
        core->start(nullptr, nullptr);

        core->tick(0.0f);  // 启动组合资源，派生两个子资源
        core->tick(0.0f);  // 启动 child-1
        core->tick(0.0f);  // 启动 child-2
        async.completeAll();
        CHECK_FALSE(core->isFinished());  // 收尾回调只入队，尚未执行

        core->tick(0.0f);  // 执行收尾回调
        CHECK(core->isFinished());
    }

    TEST_CASE("composite resources release their concurrency slot while waiting on children (deadlock regression)")
    {
        ResourceLoaderRegistry registry;
        AsyncQueue async;
        registerFakes(registry, async);

        auto core = makeCore(registry);
        core->setMaxConcurrent(1);
        core->addRoot(makeFake(kCompositeType, "composite-1"));
        core->addRoot(makeFake(kCompositeType, "composite-2"));
        core->start(nullptr, nullptr);

        int frame = 0;
        for (; frame < 30 && !core->isFinished(); ++frame)
        {
            core->tick(0.0f);
            async.completeAll();
        }
        CHECK_MESSAGE(core->isFinished(), "loading stalled after " << frame << " frames");
    }
}
