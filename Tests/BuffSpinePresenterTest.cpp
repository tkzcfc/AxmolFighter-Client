#include "doctest/doctest.h"
#include "mugen/sim/town/TownCommands.h"

#include "mugen/conf/ReflectedConfig.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/render/battle/AvatarPresenter.h"
#include "mugen/render/battle/BuffSpinePresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "PresenterFixtureReady.h"

#    include "axmol.h"

#    include <chrono>
#    include <string>
#    include <thread>

namespace
{

bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;

    auto* view = ax::RenderViewImpl::createWithRect("BuffSpinePresenter", ax::Rect(0, 0, 1136, 640));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    return director->getRenderView() != nullptr;
}

bool ensureConfig()
{
    auto& config = mugen::conf::Config::instance();
    return config.loaded() || config.load("/mugen/config/config.bin");
}

mugen::sim::PresentationEvent buffEvent(uint32_t entity, uint64_t serial, int32_t stage)
{
    mugen::sim::PresentationEvent event;
    event.entity = mugen::Entity{entity};
    event.payload = mugen::sim::BuffSpine{serial, 7124, stage, 58};
    return event;
}

// 不延长节点寿命，以实际析构证明创建帧的 autorelease 引用已经排空。
class ReleaseObserver final : public ax::Object
{
public:
    explicit ReleaseObserver(int& destructions) : m_destructions(destructions) {}
    ~ReleaseObserver() override { ++m_destructions; }

private:
    int& m_destructions;
};

void observeRelease(ax::Node& node, int& destructions)
{
    auto* observer = new ReleaseObserver(destructions);
    node.setUserObject(observer);
    observer->release();
}

// 正式城镇木偶和 Buff 实例，节点只通过公开 Presenter API 装配和拆卸。
class RemoteBuffFixture
{
public:
    RemoteBuffFixture()
    {
        mugen::sim::WorldSetup setup;
        setup.mode = mugen::sim::WorldMode::Town;
        REQUIRE(m_world.init(setup));
        m_entity = mugen::sim::town::spawnTownPuppet(m_world, 101, {}, 1);
        REQUIRE(m_world.ecs().alive(m_entity));
        auto& list = m_world.ecs().get<mugen::sim::BuffListComponent>(m_entity);
        list.instances = {mugen::sim::BuffInstance{.serial = 11, .id = 58, .active = true}};
        m_presenter.setEntityLayer(m_root);
        m_presenter.setTownRemotePresentation(m_entity, {mugen::TownRemoteDetail::Full, true});
        present();
    }

    ~RemoteBuffFixture()
    {
        m_presenter.clear();
        m_root.removeAllChildren();
        presenter_fixture::pumpCancelledCallbacks();
    }

    void presentZero()
    {
        m_presenter.present(m_world, 1.0f, 0.0f);
        m_presenter.presentBuffSpines(0.0f);
    }

    void present()
    {
        m_presenter.present(m_world, 1.0f, 1.0f / 60.0f);
        m_presenter.presentBuffSpines(1.0f / 60.0f);
    }

    // 排空本 fixture 的真实资源加载，避免控制台退出时仍有解析线程向 Scheduler 回投。
    void settle()
    {
        REQUIRE_MESSAGE(presenter_fixture::waitForAppearances(m_root, [this] { presentZero(); }),
                        "Current fixture appearances did not become ready");
        REQUIRE(avatar());
        REQUIRE(avatar()->currentAppearanceReady());
    }

    ax::Node* anchor(const char* name)
    {
        for (auto* layer : m_root.getChildren())
            if (auto* node = layer->getChildByName(name))
                return node;
        return nullptr;
    }

    mugen::Avatar* avatar()
    {
        for (auto* layer : m_root.getChildren())
            for (auto* node : layer->getChildren())
                if (auto* avatar = dynamic_cast<mugen::Avatar*>(node))
                    return avatar;
        return nullptr;
    }

    mugen::Entity entity() const { return m_entity; }
    mugen::sim::World& world() { return m_world; }
    mugen::AvatarPresenter& presenter() { return m_presenter; }

private:
    ax::Node m_root;                      // 唯一的显示树父节点。
    mugen::sim::World m_world;            // 真实公开视图事实来源。
    mugen::Entity m_entity;               // 当前远端木偶句柄。
    mugen::AvatarPresenter m_presenter;   // 在显示树析构前释放所有借用的节点。
};

// 三条远端退出路径分别覆盖显式移除、隐藏缓存到期和不再进入可视列表。
enum class RemoteTeardown
{
    Clear,
    Hidden,
    NotLive,
};

void checkRemoteBuffTeardown(RemoteTeardown teardown)
{
    REQUIRE(ensureGraphics());
    REQUIRE(ensureConfig());
    auto* assets = mugen::AvatarAssetCache::getInstance();
    REQUIRE((assets->isLoaded() || assets->load("/mugen/config/avatar.bin")));
    int buffsDestroyed = 0;
    int anchorsDestroyed = 0;
    int avatarsDestroyed = 0;
    ax::AutoreleasePool framePool;
    RemoteBuffFixture fixture;
    fixture.settle();
    auto* front = fixture.anchor("buff_front");
    auto* back = fixture.anchor("buff_back");
    auto* avatar = fixture.avatar();
    REQUIRE(front);
    REQUIRE(back);
    REQUIRE(avatar);
    REQUIRE(avatar->currentAppearanceReady());
    REQUIRE_EQ(front->getChildrenCount(), 1U);
    REQUIRE_EQ(back->getChildrenCount(), 0U);
    auto* buff = dynamic_cast<mugen::MgSkeletonAnimation*>(front->getChildren().at(0));
    REQUIRE(buff);
    REQUIRE(static_cast<bool>(buff->findAnimation("appear")));
    observeRelease(*buff, buffsDestroyed);
    observeRelease(*front, anchorsDestroyed);
    observeRelease(*back, anchorsDestroyed);
    observeRelease(*avatar, avatarsDestroyed);

    // 重复公开事实与同一 serial 的事件均保留原实例及其动画进度。
    fixture.present();
    fixture.presenter().consumeVisualEffect(buffEvent(fixture.entity().value, 11, 2));
    REQUIRE_EQ(front->getChildrenCount(), 1U);
    CHECK(front->getChildren().at(0) == buff);
    framePool.clear();
    REQUIRE_EQ(buff->getReferenceCount(), 1U);
    REQUIRE_EQ(front->getReferenceCount(), 1U);
    REQUIRE_EQ(back->getReferenceCount(), 1U);
    REQUIRE_EQ(avatar->getReferenceCount(), 1U);
    REQUIRE_FALSE(framePool.contains(buff));
    REQUIRE_FALSE(framePool.contains(front));

    switch (teardown)
    {
    case RemoteTeardown::Clear:
        mugen::sim::town::destroyTownEntity(fixture.world(), fixture.entity());
        fixture.presenter().clearTownRemotePresentation(fixture.entity());
        break;
    case RemoteTeardown::Hidden:
        fixture.presenter().setTownRemotePresentation(fixture.entity(), {mugen::TownRemoteDetail::Hidden, false});
        CHECK_EQ(buffsDestroyed, 1);
        CHECK_EQ(anchorsDestroyed, 2);
        CHECK(fixture.anchor("buff_front") == nullptr);
        CHECK(fixture.anchor("buff_back") == nullptr);
        CHECK_EQ(avatarsDestroyed, 0);
        fixture.presenter().present(fixture.world(), 1.0f, 3.0f);
        break;
    case RemoteTeardown::NotLive:
        fixture.world().ecs().add(fixture.entity(), mugen::sim::InactiveComponent{});
        fixture.present();
        break;
    }
    CHECK_EQ(buffsDestroyed, 1);
    CHECK_EQ(anchorsDestroyed, 2);
    CHECK_EQ(avatarsDestroyed, 1);
    CHECK(fixture.anchor("buff_front") == nullptr);
    CHECK(fixture.anchor("buff_back") == nullptr);
    framePool.clear();

    // 再下一帧推进 Buff 时，管理器不能再访问已真实析构的 host 或骨架。
    fixture.presenter().presentBuffSpines(1.0f / 60.0f);
    fixture.present();
    framePool.clear();
    if (teardown != RemoteTeardown::Clear)
    {
        if (teardown == RemoteTeardown::NotLive)
            fixture.world().ecs().remove<mugen::sim::InactiveComponent>(fixture.entity());
        fixture.presenter().setTownRemotePresentation(fixture.entity(), {mugen::TownRemoteDetail::Full, true});
        fixture.present();
        fixture.settle();
        auto* restored = fixture.anchor("buff_front");
        REQUIRE(restored);
        REQUIRE_EQ(restored->getChildrenCount(), 1U);
        auto* restoredBuff = dynamic_cast<mugen::MgSkeletonAnimation*>(restored->getChildren().at(0));
        REQUIRE(restoredBuff);
        observeRelease(*restoredBuff, buffsDestroyed);
        fixture.present();
        REQUIRE_EQ(restored->getChildrenCount(), 1U);
        CHECK(restored->getChildren().at(0) == restoredBuff);
        framePool.clear();
        CHECK_EQ(restoredBuff->getReferenceCount(), 1U);
    }
    fixture.presenter().clear();
    framePool.clear();
    CHECK_EQ(buffsDestroyed, teardown == RemoteTeardown::Clear ? 1 : 2);
    fixture.presenter().presentBuffSpines(1.0f / 60.0f);
    fixture.presenter().clear();
}

}  // namespace

TEST_SUITE("BuffSpinePresenter")
{
    TEST_CASE("remote clear releases buff instances before anchors across frame pools")
    {
        checkRemoteBuffTeardown(RemoteTeardown::Clear);
    }

    TEST_CASE("remote hidden releases cached body and buff instances across frame pools")
    {
        checkRemoteBuffTeardown(RemoteTeardown::Hidden);
    }

    TEST_CASE("remote no longer live releases buff instances and restores without duplicates")
    {
        checkRemoteBuffTeardown(RemoteTeardown::NotLive);
    }

    TEST_CASE("keeps serial instances independent and follows authored animation stages")
    {
        REQUIRE(ensureGraphics());
        REQUIRE(ensureConfig());
        ax::AutoreleasePool pool;

        auto* root = ax::Node::create();
        REQUIRE(root);
        root->retain();
        auto* front = ax::Node::create();
        auto* back = ax::Node::create();
        REQUIRE(front);
        REQUIRE(back);
        root->addChild(back);
        root->addChild(front);

        mugen::BuffSpinePresenter presenter;
        auto first = buffEvent(0x10001, 11, 1);
        presenter.consume(first, 101, front, back);
        REQUIRE_EQ(front->getChildrenCount(), 1U);
        auto* firstNode = dynamic_cast<mugen::MgSkeletonAnimation*>(front->getChildren().at(0));
        REQUIRE(firstNode);
        REQUIRE(static_cast<bool>(firstNode->findAnimation("appear")));
        CHECK_EQ(std::string(firstNode->getCurrent().animationName()), "appear");

        const float appearDuration = firstNode->findAnimation("appear").duration();
        presenter.present(appearDuration + 0.02f);
        CHECK_EQ(std::string(firstNode->getCurrent().animationName()), "continue");

        presenter.consume(first, 101, front, back);
        CHECK_EQ(front->getChildrenCount(), 1U);
        auto second = buffEvent(0x10001, 12, 1);
        presenter.consume(second, 101, front, back);
        REQUIRE_EQ(front->getChildrenCount(), 2U);

        auto removed = buffEvent(0x10001, 12, 3);
        presenter.consume(removed, 101, front, back);
        CHECK_EQ(std::string(dynamic_cast<mugen::MgSkeletonAnimation*>(front->getChildren().at(1))
                                 ->getCurrent().animationName()),
                 "disappear");
        auto immediateRemoval = buffEvent(0x10001, 12, 0);
        presenter.consume(immediateRemoval, 101, front, back);
        CHECK_EQ(front->getChildrenCount(), 1U);

        mugen::sim::PresentationEvent despawn;
        despawn.entity = first.entity;
        despawn.payload = mugen::sim::EntityDespawned{};
        presenter.consume(despawn, 101, front, back);
        CHECK_EQ(front->getChildrenCount(), 0U);

        auto missingConfig = buffEvent(0x10002, 13, 1);
        std::get<mugen::sim::BuffSpine>(missingConfig.payload).buffId = -1;
        presenter.consume(missingConfig, 101, front, back);
        CHECK_EQ(front->getChildrenCount(), 0U);
        auto missingSpine = buffEvent(0x10002, 14, 1);
        std::get<mugen::sim::BuffSpine>(missingSpine.payload).spineId = -1;
        presenter.consume(missingSpine, 101, front, back);
        CHECK_EQ(front->getChildrenCount(), 0U);

        auto beforeClear = buffEvent(0x10003, 15, 1);
        presenter.consume(beforeClear, 101, front, back);
        REQUIRE_EQ(front->getChildrenCount(), 1U);
        presenter.clear();
        CHECK_EQ(front->getChildrenCount(), 0U);
        root->release();
    }
}

#endif
