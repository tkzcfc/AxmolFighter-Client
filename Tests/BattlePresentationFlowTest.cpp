#include "doctest/doctest.h"

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "GhostRenderScene.h"
#    include "PresenterFixtureReady.h"
#    include "WidgetTestContext.h"
#    include "../TestsHeadless/support/AdmittedTransfer.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/avatar/render/SpineBody.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/sim/World.h"
#    include "mugen/sim/intent/IntentComponents.h"
#    include "mugen/sim/motion/MapRegion.h"
#    include "mugen/sim/present/PresentationEvent.h"
#    include "mugen/sim/view/AutoPortalView.h"
#    include "ui/battle/LocalBattleMode.h"
#    include "ui/battle/LocalLoadout.h"
#    include "ui/battle/LocalPresentationBatch.h"

#    include <algorithm>
#    include <chrono>
#    include <cstdio>
#    include <thread>

namespace gameui
{
class LocalBattleFrameTestAccess
{
public:
    static bool update(LocalBattleMode& mode, float delta) { return mode.updateFrame(delta); }
};
}  // namespace gameui

namespace
{
using gameui::LocalPresentationBatch;
using gameui::PresentationAck;
using gameui::gameplayFrozenAfterPublish;
using mugen::sim::PresentationEvent;
using mugen::sim::PresentationEvents;
using mugen::sim::Sound;
using mugen::sim::World;

constexpr int32_t kBattleRoom = 2010101;

void ensureBattleResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("BattlePresentationFlow", ax::Rect(0, 0, 1136, 640));
        REQUIRE(view);
        director->setRenderView(view);
        view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    }
    auto& config = mugen::conf::Config::instance();
    REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
    REQUIRE(config.find<mugen::conf::RoomConfig>(kBattleRoom));
    auto& assets = *mugen::AvatarAssetCache::getInstance();
    REQUIRE((assets.isLoaded() || assets.load("/mugen/config/avatar.bin")));
}

// 同一用例内的各局先退订并释放表现资源，最后才销毁上下文和共享骨架缓存。
class LocalBattleContext
{
public:
    LocalBattleContext()
    {
        REQUIRE_FALSE(AppContext::exists());
        m_context.create();
        REQUIRE(AppContext::exists());
        m_scene = ax::Scene::create();
        REQUIRE(m_scene.get());
        AppContext::get().init(m_scene.get());
        REQUIRE(AppContext::get().eventDispatcher());
        m_scene->onEnter();
    }

    ~LocalBattleContext() { m_scene->onExit(); }
    ax::Scene& scene() { return *m_scene; }

private:
    ghost_render_test::SceneScope m_running;
    ax::RefPtr<ax::Scene> m_scene;
    gameui::test::WidgetTestContext m_context;
};

class LocalFrameFixture
{
public:
    explicit LocalFrameFixture(int32_t target)
        : LocalFrameFixture(gameui::LocalBattleParams{
              .roomId = kBattleRoom, .roleId = 101, .petId = 17102, .autotestFrames = target})
    {}

    explicit LocalFrameFixture(gameui::LocalBattleParams params) : m_mode(std::move(params)) {}

    ~LocalFrameFixture()
    {
        ax::Director::getInstance()->getRenderer()->render();
        m_mode.onExit();
        m_pool.clear();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do
        {
            presenter_fixture::pumpCancelledCallbacks();
        } while (mugen::SpineBody::pendingResourceRequests() && std::chrono::steady_clock::now() < deadline);
        CHECK_EQ(mugen::SpineBody::pendingResourceRequests(), 0U);
    }

    void start(ax::Scene& scene)
    {
        REQUIRE(m_mode.init(scene));
        REQUIRE_EQ(m_mode.world().frame(), 0U);
    }

    gameui::LocalBattleMode& mode() { return m_mode; }

    void waitForPublication()
    {
        const auto frame = m_mode.world().frame();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (m_mode.lastPresentationAck() == PresentationAck::Preparing && std::chrono::steady_clock::now() < deadline)
        {
            ax::AutoreleasePool callbacks("BattlePresentationFlow.prepare");
            ax::Director::getInstance()->getScheduler()->update(0.0f);
            m_mode.onUpdate(0.0f);
            std::this_thread::yield();
        }
        REQUIRE(m_mode.lastPresentationAck() == PresentationAck::Presented);
        CHECK(m_mode.world().frame() == frame);
        CHECK(m_mode.hudWorld().hash() == m_mode.world().hash());
        CHECK(m_mode.hudLocalPlayer() == m_mode.localPlayer());
        CHECK(m_mode.delivery().awaitingReveal);
        CHECK(m_mode.gameplayControlsFrozen());
    }

    uint64_t update(float delta, uint64_t expectedFrame, bool expectedExit)
    {
        const bool exitDue = gameui::LocalBattleFrameTestAccess::update(m_mode, delta);
        const auto frame = m_mode.world().frame();
        const auto hash = m_mode.world().hash();
        std::printf("LocalBattleMode target=%d frame=%llu hash=%016llx exit=%d\n", m_mode.autotestFrames(),
                    static_cast<unsigned long long>(frame), static_cast<unsigned long long>(hash), exitDue);
        CHECK_EQ(frame, expectedFrame);
        CHECK_EQ(exitDue, expectedExit);
        return hash;
    }

private:
    ax::AutoreleasePool m_pool{"BattlePresentationFlow.local"};
    gameui::LocalBattleMode m_mode;
};

// 只布置已准入的传送请求，换房与输入采样仍走 LocalBattleMode 的完整调度。
int32_t requestTransfer(gameui::LocalBattleMode& mode, bool sameKey)
{
    using namespace mugen;
    using namespace mugen::sim;
    auto& world = const_cast<World&>(mode.world());
    const auto initial = view::readMapPresentation(world);
    const auto& rooms = conf::Config::instance().table<conf::RoomConfig>();
    const auto target = std::find_if(rooms.begin(), rooms.end(), [&](const auto& room) {
        return room.id != initial.roomId && !room.mapKey.empty() && (room.mapKey == initial.mapKey) == sameKey;
    });
    REQUIRE(target != rooms.end());
    MapRegion region;
    region.mapKey = target->mapKey;
    REQUIRE(region.load(region.mapKey.ends_with(".layer") ? region.mapKey : "/mugen/map/" + region.mapKey + ".layer"));
    std::vector<room::rules::PlayerRoomSpawn> spawns;
    std::string error;
    for (const auto& range : region.moveRanges)
    {
        const FixedVec3 center{range.x + range.width / Fixed::fromInt(2), {}, range.y + range.height / Fixed::fromInt(2)};
        if (room::rules::queryTransferPlayerSpawns(world, region, center, 1, spawns, error))
        {
            mugen::test::admitTransferRequest(world, target->id, center, 1);
            return target->id;
        }
    }
    FAIL("No admissible transfer spawn: " << error);
    return 0;
}

void checkLocalTransfer(bool sameKey, bool failMap)
{
    using namespace mugen::sim;
    ensureBattleResources();
    LocalBattleContext context;
    LocalFrameFixture fixture(0);
    fixture.start(context.scene());
    auto& mode = fixture.mode();
    CHECK(mode.gameplayControlsFrozen());
    mode.onUpdate(0.0f);
    fixture.waitForPublication();
    mode.onLoadingRevealed();
    REQUIRE_FALSE(mode.gameplayControlsFrozen());
    mode.setDirectionKey(DirectionKey::Right, true, InputSource::Keyboard, 1);
    mode.setKey(InputKey::Attack, true, InputSource::Keyboard, 2);
    mode.onUpdate(1.0f / 30.0f);
    const auto input = [&]() -> const PlayerInputStateComponent& {
        return mode.world().ecs().get<PlayerInputStateComponent>(mode.localPlayer());
    };
    REQUIRE(input().held == InputKey::Attack);
    REQUIRE(input().direction == InputDirection::Right);
    const auto published = mode.delivery();
    REQUIRE(published.ack == PresentationAck::Presented);
    const auto hudHash = mode.hudWorld().hash();
    const auto player = mode.hudLocalPlayer();
    const auto generation = mode.touchInput().generation();
    const auto target = requestTransfer(mode, sameKey);
    mode.onUpdate(1.0f / 30.0f);
    REQUIRE(view::readMapPresentation(mode.world()).roomId == target);
    REQUIRE(mode.lastPresentationAck() == PresentationAck::Preparing);
    const auto pending = mode.delivery();
    CHECK(pending.candidate != published.candidate);
    CHECK(mode.touchInput().generation() == generation + 1);
    CHECK(mode.gameplayControlsFrozen());
    CHECK_FALSE(mode.sampler().hasChange());
    if (failMap)
    {
        // 逻辑地图已由 P12 验证并进入，单独让待发布的地图资源路径不可读。
        const_cast<World&>(mode.world()).ecs().singleton<MapRegion>().mapKey = "missing_battle_delivery_fixture";
    }
    mode.setKey(InputKey::Jump, true, InputSource::Keyboard, 3);
    mode.onUpdate(0.0f);
    CHECK(mode.world().frame() == pending.frame);
    CHECK(mode.lastPresentationAck() == (failMap ? PresentationAck::Failed : PresentationAck::Preparing));
    CHECK(mode.hudWorld().hash() == hudHash);
    CHECK(mode.hudLocalPlayer() == player);
    CHECK(view::readMapPresentation(mode.hudWorld()) == published.map);
    CHECK(mode.touchInput().generation() == generation + 1);
    CHECK_FALSE(mode.sampler().hasChange());
    mode.onUpdate(1.0f / 30.0f);
    CHECK(mode.world().frame() == pending.frame + 1);
    CHECK(input().held == InputKey::None);
    CHECK(input().direction == InputDirection::Neutral);
    CHECK(mode.touchInput().generation() == generation + 1);
    CHECK(mode.gameplayControlsFrozen());
    if (failMap)
    {
        CHECK(mode.delivery().mapFailure);
        CHECK(mode.delivery().retryable);
        CHECK_FALSE(mode.retryPresentation(pending.candidate));
        CHECK(mode.hudWorld().hash() == hudHash);
        return;
    }
    fixture.waitForPublication();
    REQUIRE(view::readMapPresentation(mode.hudWorld()).roomId == target);
    const auto current = mode.delivery();
    mode.acknowledgeReveal(published.batch);
    CHECK(mode.gameplayControlsFrozen());
    mode.acknowledgeReveal(current.batch);
    REQUIRE_FALSE(mode.gameplayControlsFrozen());
    mode.acknowledgeReveal(current.batch);
    mode.onUpdate(1.0f / 30.0f);
    CHECK(input().held == InputKey::None);
    CHECK(input().direction == InputDirection::Neutral);
    CHECK(mode.hudWorld().frame() == current.frame + 1);
    CHECK(mode.hudWorld().hash() == mode.world().hash());
}

PresentationEvent makeEvent(uint64_t frame, uint64_t seq)
{
    PresentationEvent event;
    event.frame = frame;
    event.seq   = seq;
    event.payload = Sound{.id = 1};
    return event;
}

mugen::Entity addRole(World& world, mugen::EntityRoleType type)
{
    const auto entity = world.ecs().create();
    mugen::sim::IdentityComponent identity;
    identity.kind = mugen::sim::SpawnKind::Role;
    identity.roleType = type;
    world.ecs().add(entity, identity);
    return entity;
}

PresentationEvent hurt(uint64_t frame, mugen::Entity target)
{
    PresentationEvent event;
    event.frame = frame;
    event.entity = target;
    event.payload = mugen::sim::HurtNumber{};
    return event;
}
}  // namespace

TEST_SUITE("BattlePresentationFlow")
{
TEST_CASE("LocalBattleMode explicit mine room publishes the player hostiles and ore as terminal local PvE")
{
    using namespace mugen;
    using namespace mugen::sim;
    ensureBattleResources();
    const auto& room = conf::Config::instance().get<conf::RoomConfig>(44001);
    REQUIRE(room.mapKey == "battle_mine_left1");
    const auto defaultPlayer = gameui::makeExplicitOfflinePlayerSetup(101);
    REQUIRE(defaultPlayer.has_value());
    REQUIRE_FALSE(defaultPlayer->hotbarLeafIds.empty());

    LocalBattleContext context;
    // 显式房间仅启用普通本地 PvE；没有副本、活动或离线对手装配。
    LocalFrameFixture fixture(gameui::LocalBattleParams{.roomId = room.id, .roleId = 101, .offlinePractice = false});
    fixture.start(context.scene());
    auto& mode = fixture.mode();
    const auto& setup = mode.world().setup();
    REQUIRE_FALSE(setup.pvp);
    REQUIRE(setup.aiEnabled);
    REQUIRE_EQ(setup.copyId, 0);
    REQUIRE_EQ(setup.players.size(), 1U);
    CHECK_EQ(setup.players.front().roleId, defaultPlayer->roleId);
    CHECK(setup.players.front().professionId == defaultPlayer->professionId);
    CHECK(setup.players.front().hotbarLeafIds == defaultPlayer->hotbarLeafIds);
    CHECK(mode.isAutoFightSupported());
    CHECK_FALSE(mode.isAutoFightEnabled());

    mode.onUpdate(0.0f);
    fixture.waitForPublication();
    REQUIRE(mode.presentationReady());
    size_t bodies = 0;
    REQUIRE(presenter_fixture::appearancesReady(context.scene(), bodies));
    REQUIRE_GE(bodies, 6U);
    const auto published = view::readMapPresentation(mode.hudWorld());
    CHECK_EQ(published.roomId, room.id);
    CHECK(published.mapKey == room.mapKey);
    CHECK_EQ(published.enteredFrame, 0U);

    const auto checkPublishedRoles = [&] {
        const auto& world = mode.hudWorld();
        std::vector<VisualEntityView> visuals;
        view::collectVisualEntities(world, visuals, mode.hudLocalPlayer());
        std::vector<int32_t> roles;
        size_t hostiles = 0;
        size_t ores = 0;
        for (const auto& visual : visuals)
        {
            if (visual.kind != VisualEntityKind::Role)
                continue;
            roles.push_back(visual.configId);
            if (visual.configId == 301260)
            {
                ++ores;
                CHECK(view::readEntityRoleInfo(world, visual.entity).roleType == EntityRoleType::kCopperOre);
            }
            else if (visual.entity != mode.hudLocalPlayer())
            {
                CHECK(visual.hostileToViewer == std::optional<bool>{true});
                ++hostiles;
            }
        }
        std::sort(roles.begin(), roles.end());
        const std::vector<int32_t> expected{101, 301260, 330000, 330000, 330010, 330010};
        CHECK(roles == expected);
        CHECK_EQ(hostiles, 4U);
        CHECK_EQ(ores, 1U);
        const auto player = view::readPlayerHud(world, mode.hudLocalPlayer());
        REQUIRE(player.valid);
        CHECK_EQ(player.roleId, 101);
        CHECK(player.maxHp > Fixed{});
        const auto hotbar = view::hotbarRows(world, mode.hudLocalPlayer());
        REQUIRE_EQ(hotbar.size(), defaultPlayer->hotbarLeafIds.size());
        for (size_t i = 0; i < hotbar.size(); ++i)
            CHECK(hotbar[i].leafId == defaultPlayer->hotbarLeafIds[i]);
    };
    checkPublishedRoles();
    mode.onLoadingRevealed();
    REQUIRE_FALSE(mode.gameplayControlsFrozen());

    // 真正推进仿真和表现，不能用初始化成功代替矿场资源发布与单房间流程验证。
    for (uint64_t frame = 1; frame <= 90; ++frame)
    {
        ax::AutoreleasePool callbacks("BattlePresentationFlow.mine");
        ax::Director::getInstance()->getScheduler()->update(0.0f);
        CHECK_FALSE(gameui::LocalBattleFrameTestAccess::update(mode, 1.0f / 30.0f));
        REQUIRE_EQ(mode.world().frame(), frame);
        REQUIRE(mode.lastPresentationAck() == PresentationAck::Presented);
        CHECK(mode.presentationReady());
        CHECK(view::readMapPresentation(mode.hudWorld()) == published);
        CHECK_EQ(mode.hudWorld().frame(), frame);
        const auto state = view::readBattleRoom(mode.hudWorld(), mode.hudLocalPlayer());
        CHECK(state.enabled);
        CHECK_EQ(state.roomId, room.id);
        CHECK_FALSE(state.hasNextRoom);
        CHECK_FALSE(state.returnToTown);
        CHECK_FALSE(view::hasRoomExit(mode.world()));
        CHECK_FALSE(view::readAutoPortal(mode.world(), mode.localPlayer()).has_value());
        ax::Director::getInstance()->getRenderer()->render();
    }
    // pending 是房间导演的状态队列；入场阶段允许 Ready/Enter 等正常过渡。
    const auto settled = view::readBattleRoom(mode.hudWorld(), mode.hudLocalPlayer());
    CHECK(settled.state == mugen::RoomState::Process);
    CHECK(settled.pendingEmpty);
    CHECK_FALSE(settled.failure);
    checkPublishedRoles();
    bodies = 0;
    CHECK(presenter_fixture::appearancesReady(context.scene(), bodies));
    CHECK_GE(bodies, 6U);
    std::printf("LocalBattleMode mine room=%d map=%s frame=%llu bodies=%zu pvp=%d nextRoom=%d\n", room.id,
                published.mapKey.c_str(), static_cast<unsigned long long>(mode.hudWorld().frame()), bodies, setup.pvp,
                view::hasRoomExit(mode.world()));
}

TEST_CASE("LocalBattleMode same-map transfer retains HUD and neutralizes submitted holds before reveal")
{
    checkLocalTransfer(true, false);
}

TEST_CASE("LocalBattleMode different-map transfer retains HUD and neutralizes submitted holds before reveal")
{
    checkLocalTransfer(false, false);
}

TEST_CASE("LocalBattleMode failed map keeps the last HUD and neutralizes held input without reveal")
{
    checkLocalTransfer(false, true);
}

TEST_CASE("LocalBattleMode catch-up stops at autotest frame 5 with the single-step world hash")
{
    ensureBattleResources();
    LocalBattleContext context;
    // 三局均使用默认手动控制且不按键，只有帧目标和渲染更新间隔不同。
    uint64_t referenceHash = 0;
    {
        LocalFrameFixture reference(0);
        reference.start(context.scene());
        for (uint64_t frame = 1; frame <= 5; ++frame)
            referenceHash = reference.update(1.0f / 30.0f, frame, false);
    }
    LocalFrameFixture limited(5);
    limited.start(context.scene());
    limited.update(4.0f / 30.0f, 4, false);
    const auto actualHash = limited.update(4.0f / 30.0f, 5, true);
    CHECK_EQ(actualHash, referenceHash);
}

TEST_CASE("LocalBattleMode autotest target zero allows both four-tick updates")
{
    ensureBattleResources();
    LocalBattleContext context;
    LocalFrameFixture unlimited(0);
    unlimited.start(context.scene());
    unlimited.update(4.0f / 30.0f, 4, false);
    unlimited.update(4.0f / 30.0f, 8, false);
}

TEST_CASE("bootstrap collect retains order and clears only on Presented")
{
    World world;
    auto& queue = world.ecs().singleton<PresentationEvents>();
    queue.events.push_back(makeEvent(0, 0));
    queue.events.push_back(makeEvent(0, 1));

    LocalPresentationBatch batch;
    batch.collect(world);
    REQUIRE(batch.events().size() == 2);
    CHECK(batch.events()[0].seq == 0);
    CHECK(batch.events()[1].seq == 1);

    batch.consumeIfPresented(PresentationAck::Preparing);
    REQUIRE(batch.events().size() == 2);
    batch.consumeIfPresented(PresentationAck::Failed);
    REQUIRE(batch.events().size() == 2);

    queue.events.clear();
    queue.events.push_back(makeEvent(1, 2));
    batch.collect(world);
    REQUIRE(batch.events().size() == 3);
    CHECK(batch.events()[2].frame == 1);

    batch.consumeIfPresented(PresentationAck::Presented);
    CHECK(batch.events().empty());
}

TEST_CASE("zero-tick retry does not recollect a cleared world queue")
{
    World world;
    auto& queue = world.ecs().singleton<PresentationEvents>();
    queue.events.push_back(makeEvent(0, 0));

    LocalPresentationBatch batch;
    batch.collect(world);
    queue.events.clear();
    batch.consumeIfPresented(PresentationAck::Preparing);
    REQUIRE(batch.events().size() == 1);
    CHECK(batch.events()[0].seq == 0);
    batch.consumeIfPresented(PresentationAck::Presented);
    CHECK(batch.events().empty());
    batch.consumeIfPresented(PresentationAck::Preparing);
    CHECK(batch.events().empty());
}

TEST_CASE("Town-style retain: init collect plus successful ticks, clear only Presented")
{
    World world;
    auto& queue = world.ecs().singleton<PresentationEvents>();
    LocalPresentationBatch batch;

    queue.events.push_back(makeEvent(0, 0));
    batch.collect(world);
    queue.events.clear();

    queue.events.push_back(makeEvent(1, 1));
    batch.collect(world);
    queue.events.clear();
    CHECK(batch.events().size() == 2);

    batch.consumeIfPresented(PresentationAck::Preparing);
    CHECK(batch.events().size() == 2);
    batch.consumeIfPresented(PresentationAck::Presented);
    CHECK(batch.events().empty());
}

TEST_CASE("gameplay freeze only after a published room leaves Presented")
{
    CHECK_FALSE(gameplayFrozenAfterPublish(false, PresentationAck::Preparing));
    CHECK_FALSE(gameplayFrozenAfterPublish(false, PresentationAck::Failed));
    CHECK_FALSE(gameplayFrozenAfterPublish(true, PresentationAck::Presented));
    CHECK(gameplayFrozenAfterPublish(true, PresentationAck::Preparing));
    CHECK(gameplayFrozenAfterPublish(true, PresentationAck::Failed));
}

TEST_CASE("hurt target follows the acknowledged HUD clone and retained batch across zero-tick retries")
{
    World world;
    const auto first = addRole(world, mugen::EntityRoleType::kMonster);
    const auto next = addRole(world, mugen::EntityRoleType::kMonster);
    const auto player = addRole(world, mugen::EntityRoleType::kHero);
    gameui::BattleHudPublication hud;
    LocalPresentationBatch batch;
    auto& events = world.ecs().singleton<PresentationEvents>().events;
    events = {hurt(0, first)};
    batch.collect(world);
    CHECK_FALSE(hud.apply(PresentationAck::Preparing, 0, world, player, batch.events()));
    CHECK_FALSE(hud.published());
    CHECK(hud.lastHurtTarget().value == 0);
    hud.apply(PresentationAck::Presented, 1, world, player, batch.events());
    batch.consumeIfPresented(hud.lastAck());
    REQUIRE(hud.lastHurtTarget() == first);

    world.ecs().singleton<mugen::sim::WorldClock>().frame = 2;
    events = {hurt(1, first), hurt(2, next), hurt(2, player), hurt(2, {}), hurt(3, first)};
    batch.collect(world);
    events.clear();
    CHECK(hud.apply(PresentationAck::Preparing, 1, world, {}, batch.events()));
    CHECK_FALSE(hud.apply(PresentationAck::Failed, 1, world, {}, batch.events()));
    CHECK(hud.frozen());
    CHECK(hud.lastHurtTarget() == first);
    CHECK(hud.world().frame() == 0);
    CHECK(hud.player() == player);
    hud.apply(PresentationAck::Presented, 1, world, {}, batch.events());
    batch.consumeIfPresented(hud.lastAck());
    CHECK(batch.events().empty());
    CHECK_FALSE(hud.frozen());
    CHECK(hud.lastHurtTarget() == next);
    CHECK(hud.world().frame() == 2);
    CHECK(hud.player().value == 0);
    hud.apply(PresentationAck::Presented, 1, world, {}, batch.events());
    CHECK(hud.lastHurtTarget() == next);
}

TEST_CASE("P12 entry excludes the departing room and a same-frame reset drops a still-valid target")
{
    World world;
    const auto oldTarget = addRole(world, mugen::EntityRoleType::kMonster);
    const auto newTarget = addRole(world, mugen::EntityRoleType::kMonster);
    gameui::BattleHudPublication hud;
    hud.apply(PresentationAck::Presented, 1, world, {}, {hurt(0, oldTarget)});
    world.ecs().singleton<mugen::sim::WorldClock>().frame = 8;
    world.ecs().singleton<mugen::sim::MapRegion>().enteredFrame = 7;
    const std::vector<PresentationEvent> departed{hurt(6, oldTarget), hurt(7, newTarget)};
    CHECK(hud.apply(PresentationAck::Failed, 2, world, {}, departed));
    CHECK(hud.lastHurtTarget() == oldTarget);
    hud.apply(PresentationAck::Presented, 2, world, {}, departed);
    CHECK(hud.lastHurtTarget().value == 0);
    hud.apply(PresentationAck::Presented, 2, world, {}, {hurt(8, newTarget), hurt(7, oldTarget)});
    CHECK(hud.lastHurtTarget() == newTarget);
    hud.apply(PresentationAck::Preparing, 3, world, {}, {});
    CHECK(hud.lastHurtTarget() == newTarget);
    hud.apply(PresentationAck::Presented, 3, world, {}, {});
    CHECK(hud.lastHurtTarget().value == 0);
    hud.apply(PresentationAck::Presented, 3, world, {}, {hurt(8, newTarget)});
    world.ecs().get<mugen::sim::IdentityComponent>(newTarget).roleType = mugen::EntityRoleType::kHero;
    hud.apply(PresentationAck::Presented, 3, world, {}, {});
    CHECK(hud.lastHurtTarget().value == 0);
}

TEST_CASE("freeze discards unsampled taps and releases only previously submitted holds once")
{
    using namespace mugen::sim;
    InputSampler sampler;
    gameui::BattleTouchInput touch(sampler);
    gameui::BattleInputBoundary boundary;
    sampler.setKey(InputKey::Attack, true);
    sampler.setDirectionKey(DirectionKey::Left, true);
    boundary.submitted(sampler.sample(3));
    sampler.setKey(InputKey::Attack, false);
    sampler.setKey(InputKey::Attack, true);
    sampler.setKey(InputKey::Jump, true);
    sampler.setKey(InputKey::Jump, false);
    gameui::BattleTouchInput::ButtonTouch owner;
    REQUIRE(touch.beginButton(owner, InputKey::Dodge, 7));
    const auto generation = touch.generation();
    boundary.freeze(sampler, touch);
    CHECK(touch.generation() == generation + 1);
    CHECK_FALSE(touch.endButton(owner, 7));
    CHECK_FALSE(sampler.hasChange());
    REQUIRE(boundary.pendingNeutral(3).has_value());
    const auto release = *boundary.pendingNeutral(3);
    CHECK(release.slot == 3);
    CHECK(release.pressed == InputKey::None);
    CHECK(release.released == InputKey::Attack);
    CHECK(release.held == InputKey::None);
    CHECK(release.direction == InputDirection::Neutral);
    CHECK(release.lateSteps.empty());
    CHECK(isValidPlayerInput(release));
    // 解冻后先到达的新按下不能与尚未准入的松开合并。
    sampler.setKey(InputKey::Attack, true);
    boundary.submitted(release);
    CHECK_FALSE(boundary.pendingNeutral(3).has_value());
    const auto fresh = sampler.sample(3);
    CHECK(fresh.pressed == InputKey::Attack);
    CHECK(fresh.released == InputKey::None);
}

TEST_CASE("an unsent press needs no release and direction-only movement needs explicit Neutral")
{
    using namespace mugen::sim;
    InputSampler sampler;
    gameui::BattleTouchInput touch(sampler);
    gameui::BattleInputBoundary boundary;
    sampler.setKey(InputKey::Attack, true);
    touch.setKey(InputKey::Jump, true);
    boundary.freeze(sampler, touch);
    CHECK_FALSE(boundary.pendingNeutral(0).has_value());
    CHECK_FALSE(sampler.hasChange());
    sampler.setDirectionKey(DirectionKey::Right, true);
    boundary.submitted(sampler.sample(0));
    boundary.freeze(sampler, touch);
    const auto neutral = boundary.pendingNeutral(0);
    REQUIRE(neutral.has_value());
    CHECK(neutral->direction == InputDirection::Neutral);
    CHECK(neutral->pressed == InputKey::None);
    CHECK(neutral->released == InputKey::None);
    boundary.submitted(*neutral);
    CHECK_FALSE(boundary.pendingNeutral(0).has_value());
}

TEST_CASE("resync replaces the submitted baseline before and during freeze without consuming physical input")
{
    using namespace mugen::sim;
    InputSampler sampler;
    gameui::BattleTouchInput touch(sampler);
    gameui::BattleInputBoundary boundary;
    sampler.setKey(InputKey::Attack, true);
    sampler.setKey(InputKey::Dodge, true);
    sampler.resetBaseline(InputDirection::Right, InputKey::Attack | InputKey::Jump);
    boundary.resynced(sampler, false);
    auto probe = sampler;
    const auto physical = probe.sample(1);
    CHECK(physical.pressed == InputKey::Dodge);
    CHECK(physical.released == InputKey::Jump);
    boundary.freeze(sampler, touch);
    const auto pending = boundary.pendingNeutral(1);
    REQUIRE(pending.has_value());
    CHECK(pending->released == (InputKey::Attack | InputKey::Jump));
    sampler.resetBaseline(InputDirection::Left, InputKey::Skill);
    boundary.resynced(sampler, true);
    const auto corrected = boundary.pendingNeutral(1);
    REQUIRE(corrected.has_value());
    CHECK(corrected->direction == InputDirection::Neutral);
    CHECK(corrected->pressed == InputKey::None);
    CHECK(corrected->released == InputKey::Skill);
    boundary.submitted(*corrected);
    CHECK_FALSE(sampler.hasChange());
    CHECK_FALSE(boundary.pendingNeutral(1).has_value());
}
}

#endif
