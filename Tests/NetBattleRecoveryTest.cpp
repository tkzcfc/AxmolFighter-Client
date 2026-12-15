#include "mugen/core/StdC.h"

#if defined(RUNTIME_IN_AXMOL) && _AX_TESTS

#include "GhostRenderScene.h"
#include "WidgetTestContext.h"
#include "../TestsHeadless/support/AdmittedTransfer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/avatar/render/SpineBody.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/MapTables.h"
#include "mugen/core/io/FileUtils.h"
#include "mugen/core/serialize/ByteBuffer.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Singletons.h"
#include "mugen/sim/intent/IntentComponents.h"
#include "mugen/sim/motion/MapRegion.h"
#include "mugen/sim/net/LockstepAuthority.h"
#include "mugen/sim/net/NetCodec.h"
#include "mugen/sim/view/WorldView.h"
#include "net/NetAgent.h"
#include "ui/battle/LocalRoleUtils.h"
#include "ui/battle/NetBattleMode.h"
#include "vfs/VirtualFileSystem.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <thread>

namespace gameui
{
class NetBattleRecoveryTestAccess
{
public:
    static auto& sync(NetBattleMode& mode) { return *mode.m_sync; }
    static auto sent(const NetBattleMode& mode) { return mode.m_sentInputPushes; }
    static auto& inbound(const NetBattleMode& mode) { return mode.m_inbound; }
    static auto& outbound(const NetBattleMode& mode) { return mode.m_outbound; }
    static bool left(const NetBattleMode& mode) { return mode.m_leaveSent; }
    static void delay(NetBattleMode& mode, int up, int down)
    {
        mode.m_sim.upMs = up;
        mode.m_sim.downMs = down;
    }
    static void flush(NetBattleMode& mode) { mode.flushSimulatedMessages(std::numeric_limits<int64_t>::max()); }
};

namespace
{
using Access = NetBattleRecoveryTestAccess;
using Stage = BattleEndingFlow::Stage;
using namespace mugen::sim;
constexpr uint32_t kBattle = 71;
constexpr int64_t kSelf = 1001;
constexpr uint64_t kStartMs = 100000;
// 长帧使同一次 update 不跨越时钟边界，推进由显式校时决定。
constexpr uint32_t kFrameMs = 10000;
constexpr int kDelayMs = 60000;

class PushAgent final : public ::net::NetAgent
{
public:
    template <typename Push>
    void receive(const Push& push)
    {
        std::string bytes;
        REQUIRE(push.SerializeToString(&bytes));
        dispatchPush(static_cast<uint16_t>(Push::Id), bytes);
    }
};

class BattleFixture
{
public:
    BattleFixture()
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("NetBattleRecovery", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        m_running.emplace();
        m_context.create();
        m_scene = ax::Scene::create();
        AppContext::get().init(m_scene.get());
        m_scene->onEnter();
        auto& config = mugen::conf::Config::instance();
        REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
        auto* assets = mugen::AvatarAssetCache::getInstance();
        REQUIRE((assets->isLoaded() || assets->load("/mugen/config/avatar.bin")));
        auto& session = *AppContext::get().gameSession();
        session.account.playerID = kSelf;
        session.selectedCharacterID = 99;
        session.selectedCharacter.characterID = 99;
        session.selectedCharacter.classID = 1;
        session.selectedCharacter.level = 1;
        m_params.rejoinIdentity = session.party.begin(PartyPlayerId{kSelf}, 99);
        m_params.battleId = kBattle;
        m_params.roomId = 30002;
        m_setup.roomId = m_params.roomId;
        m_setup.pvp = true;
        m_setup.aiEnabled = false;
        for (int classId : {2, 1})
        {
            auto player = resolveClassPlayerSetup(classId);
            REQUIRE(player.has_value());
            m_params.players.push_back(*player);
            player->slot = static_cast<uint32_t>(m_setup.players.size());
            player->camp = player->slot == 0 ? 2 : 8;
            m_setup.players.push_back(*player);
        }
        m_agent.emplace();
    }

    ~BattleFixture()
    {
        if (m_mode)
            m_mode->onExit();
        m_mode.reset();
        m_agent.reset();
        m_scene->onExit();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (mugen::SpineBody::pendingResourceRequests() && std::chrono::steady_clock::now() < deadline)
            pump();
        CHECK(mugen::SpineBody::pendingResourceRequests() == 0);
    }

    NetBattleMode& ready(bool rejoin = true)
    {
        if (!rejoin)
            m_params.rejoinIdentity.reset();
        auto& mode = m_mode.emplace(m_params, *m_agent);
        REQUIRE(mode.init(*m_scene));
        REQUIRE(mode.currentParticipation());
        CHECK_FALSE(mode.hasReceivedStart());
        checkClosed();
        return mode;
    }

    template <typename Push>
    void receive(const Push& push) { m_agent->receive(push); }

    PB::Battle::BattleStartPush start(bool resume = true) const
    {
        PB::Battle::BattleStartPush push;
        push.set_battle_id(kBattle);
        push.set_setup(mugen::sim::net::encodeWorldSetup(m_setup));
        push.set_local_slot(1);
        push.set_slot_count(2);
        push.set_frame_ms(kFrameMs);
        push.set_input_delay_frames(2);
        push.set_start_server_time_ms(kStartMs);
        push.set_resume(resume);
        for (uint32_t slot : {0u, 1u})
        {
            auto* player = push.add_players();
            player->set_slot(slot);
            player->set_class_id(slot == 1 ? 1 : 2);
            player->set_player_id(slot == 1 ? kSelf : 1002);
            player->set_name(slot == 1 ? "Self" : "Opponent");
        }
        return push;
    }

    World snapshotWorld(uint32_t frame, bool attack = false) const
    {
        World authority;
        REQUIRE(bootstrapBattle(authority, m_setup).size() == 2);
        for (uint32_t i = 1; i <= frame; ++i)
        {
            FrameInput input{.frame = i};
            if (attack && i == frame)
                input.players.push_back(PlayerInput{.slot = 1, .held = InputKey::Attack, .pressed = InputKey::Attack});
            REQUIRE(authority.tick(input));
        }
        return authority;
    }

    PB::Battle::BattleSnapshotPush snapshot(uint32_t frame = 5) const { return snapshot(snapshotWorld(frame)); }

    PB::Battle::BattleSnapshotPush snapshot(const World& authority) const
    {
        const auto frame = static_cast<uint32_t>(authority.frame());
        mugen::ByteBuffer bytes;
        authority.serialize(bytes);
        PB::Battle::BattleSnapshotPush push;
        push.set_battle_id(kBattle);
        push.set_frame(frame);
        push.set_server_time_ms(kStartMs + frame * kFrameMs);
        push.set_world(reinterpret_cast<const char*>(bytes.data()), bytes.len());
        return push;
    }

    PB::Battle::BattleEndPush end(int reason, uint32_t frame = 5) const
    {
        PB::Battle::BattleEndPush push;
        push.set_battle_id(kBattle);
        push.set_reason(reason);
        push.set_end_frame(frame);
        auto* result = push.add_players();
        result->set_player_id(kSelf);
        result->set_slot(1);
        return push;
    }

    void checkClosed()
    {
        CHECK_FALSE(m_mode->canSubmitInput());
        CHECK(Access::sent(*m_mode) == 0);
        CHECK(Access::outbound(*m_mode).empty());
        CHECK_FALSE(Access::left(*m_mode));
        if (m_mode->isStarted())
            CHECK(pending().empty());
    }

    auto pending() -> std::vector<std::pair<uint64_t, PlayerInput>>
    {
        std::vector<std::pair<uint64_t, PlayerInput>> inputs;
        Access::sync(*m_mode).collectPendingInputs(inputs);
        return inputs;
    }

    void advance(uint64_t count = 1)
    {
        auto& sync = Access::sync(*m_mode);
        const auto target = sync.session().currentFrame() + count;
        const auto now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
        // 提供一次回显，避免等待采样校准超时。确保本次确实有可提交帧。
        sync.onServerFeedback(mugen::sim::net::ServerInputFeedback{.echoClientTimeMs = now}, now);
        REQUIRE(target >= sync.inputLeadFrames());
        sync.resetClock(kStartMs + (target - sync.inputLeadFrames()) * kFrameMs, now);
        REQUIRE(sync.targetFrame(now) == target);
        REQUIRE(sync.inputReady(now, target));
        m_mode->onUpdate(0);
        REQUIRE(sync.session().currentFrame() == target);
    }

    void publish()
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!m_mode->presentationReady() && !m_mode->recoveryFailed() &&
               m_mode->lastPresentationAck() != PresentationAck::Failed && std::chrono::steady_clock::now() < deadline)
        {
            pump();
            m_mode->onUpdate(0);
        }
        REQUIRE_FALSE(m_mode->recoveryFailed());
        REQUIRE(m_mode->presentationReady());
        REQUIRE(m_mode->hasPublishedPresentation());
        REQUIRE(m_mode->lastPresentationAck() == PresentationAck::Presented);
        checkClosed();
    }

    bool initWithOriginalIdentity()
    {
        return m_mode.emplace(m_params, *m_agent).init(*m_scene);
    }

    NetBattleMode& open()
    {
        auto& mode = ready();
        receive(start());
        receive(snapshot());
        REQUIRE(mode.isStarted());
        publish();
        mode.onLoadingRevealed();
        REQUIRE(mode.canSubmitInput());
        return mode;
    }

    NetBattleMode& openParty()
    {
        const auto& config = mugen::conf::Config::instance();
        m_params.kind = NetBattleKind::PartyDungeon;
        m_params.partyDungeonId = 9001;
        m_params.copyId = 101;
        const auto stage = config.get<mugen::conf::CopyConfig>(m_params.copyId).stageId;
        m_params.roomId = config.get<mugen::conf::StageConfig>(stage).roomId;
        m_setup.pvp = false;
        m_setup.roomId = m_params.roomId;
        m_setup.copyId = m_params.copyId;
        for (auto& player : m_setup.players)
            player.camp = 2;
        auto& party = AppContext::get().gameSession()->party;
        REQUIRE(party.startDungeon(party.identity(), kBattle, m_params.partyDungeonId, m_params.copyId));
        auto& mode = ready(false);
        receive(start(false));
        REQUIRE(mode.isStarted());
        publish();
        mode.onLoadingRevealed();
        REQUIRE(mode.canSubmitInput());
        return mode;
    }

    static void pump()
    {
        ax::AutoreleasePool callbacks("NetBattleRecovery.callbacks");
        ax::Director::getInstance()->getScheduler()->update(0);
        std::this_thread::yield();
    }

private:
    std::optional<ghost_render_test::SceneScope> m_running;
    ax::RefPtr<ax::Scene> m_scene;
    test::WidgetTestContext m_context;
    NetBattleParams m_params;
    WorldSetup m_setup;
    std::optional<PushAgent> m_agent;
    std::optional<NetBattleMode> m_mode;
};

TEST_SUITE("NetBattleRecovery")
{
TEST_CASE("rewind behind reveal delivers the new press and held continuation to authority")
{
    BattleFixture f;
    auto& mode = f.open();
    const auto revealed = mode.world().frame();
    REQUIRE(revealed >= 3);
    REQUIRE(revealed <= 10);
    mode.setKey(InputKey::Attack, true, InputSource::Keyboard, 1);
    f.advance();
    REQUIRE(Access::sent(mode) == 1);

    mugen::sim::net::LockstepAuthority authority(mode.world().setup());
    REQUIRE(authority.bootstrapped());
    for (uint64_t i = 1; i < revealed; ++i)
        authority.step();
    authority.rebaseSlot(mode.localSlot());
    f.receive(f.snapshot(authority.world()));
    REQUIRE(mode.world().frame() == revealed - 1);
    REQUIRE(f.pending().empty());
    REQUIRE(mode.canSubmitInput());
    Access::delay(mode, kDelayMs, 0);
    // 同一次追帧内验证按下和持续按住。快照后的首次表现会重建角色，Preparing 会冻结输入。
    f.advance(2);
    REQUIRE(mode.lastPresentationAck() == PresentationAck::Preparing);
    REQUIRE(mode.gameplayControlsFrozen());
    f.advance();
    const auto& packets = Access::outbound(mode);
    REQUIRE(packets.size() == 2);
    // 第二包重发前两帧并追加冻结产生的松开。权威端只接纳尚未处理的帧。
    const auto& first = packets.front().push;
    const auto& second = packets.back().push;
    CHECK(first.inputs_size() == 2);
    REQUIRE(second.inputs_size() == first.inputs_size() + 1);
    for (int i = 0; i < first.inputs_size(); ++i)
    {
        CHECK(second.inputs(i).frame() == first.inputs(i).frame());
        CHECK(second.inputs(i).input() == first.inputs(i).input());
    }
    for (size_t i = 0; i < packets.size(); ++i)
    {
        const auto& push = packets[i].push;
        CHECK(push.battle_id() == kBattle);
        uint64_t fresh = 0;
        for (const auto& entry : push.inputs())
        {
            if (!authority.needsInput(mode.localSlot(), entry.frame()))
                continue;
            PlayerInput input;
            REQUIRE(mugen::sim::net::decodePlayerInput(entry.input(), input));
            CHECK(input.slot == mode.localSlot());
            if (i == 0)
            {
                CHECK(entry.frame() == revealed + fresh);
                CHECK(input.pressed == (fresh == 0 ? InputKey::Attack : InputKey::None));
                CHECK(input.held == InputKey::Attack);
                CHECK(input.released == InputKey::None);
            }
            else
            {
                CHECK(entry.frame() == revealed + 2);
                CHECK(input.direction == InputDirection::Neutral);
                CHECK(input.pressed == InputKey::None);
                CHECK(input.held == InputKey::None);
                CHECK(input.released == InputKey::Attack);
            }
            CHECK(authority.submitInput(mode.localSlot(), entry.frame(), input));
            ++fresh;
        }
        CHECK(fresh == (i == 0 ? 2u : 1u));
    }
    Access::flush(mode);
    CHECK(Access::sent(mode) == 3);
}

TEST_CASE("an otherwise valid resume Start with no clock fails before bootstrap and stays closed")
{
    BattleFixture f;
    auto& mode = f.ready();
    auto start = f.start();
    start.set_start_server_time_ms(0);
    f.receive(start);
    CHECK(mode.recoveryFailed());
    CHECK_FALSE(mode.hasReceivedStart());
    f.checkClosed();
    f.receive(f.snapshot(9));
    mode.onUpdate(16);
    mode.onLoadingRevealed();
    CHECK(mode.recoveryFailed());
    CHECK_FALSE(mode.isStarted());
    CHECK_FALSE(mode.hasPublishedPresentation());
    CHECK_FALSE(mode.hasEnded());
    f.checkClosed();
}

TEST_CASE("only a correlated authoritative End supersedes a rejected recovery snapshot")
{
    BattleFixture f;
    auto& mode = f.ready();
    f.receive(f.start());
    REQUIRE(mode.isAwaitingSnapshot());
    auto bad = f.snapshot();
    bad.set_world("invalid");
    f.receive(bad);
    REQUIRE(mode.recoveryFailed());
    auto wrongBattle = f.end(3);
    wrongBattle.set_battle_id(kBattle + 1);
    f.receive(wrongBattle);
    auto wrongPlayer = f.end(3);
    wrongPlayer.mutable_players(0)->set_player_id(1002);
    f.receive(wrongPlayer);
    auto wrongSlot = f.end(3);
    wrongSlot.mutable_players(0)->set_slot(0);
    f.receive(wrongSlot);
    f.receive(f.start());
    f.receive(f.snapshot());
    REQUIRE(mode.recoveryFailed());
    REQUIRE_FALSE(mode.hasEnded());
    REQUIRE_FALSE(mode.isStarted());
    f.checkClosed();

    SUBCASE("same player in a new generation")
    {
        AppContext::get().gameSession()->party.begin(PartyPlayerId{kSelf}, 99);
        f.receive(f.end(3));
        CHECK_FALSE(mode.hasEnded());
        f.checkClosed();
    }
    const auto checkEnd = [&](int reason) {
        f.receive(f.end(reason));
        mode.onUpdate(0);
        CHECK_FALSE(mode.recoveryFailed());
        CHECK(mode.ending().stage() == (reason >= 2 ? Stage::Immediate : Stage::Failed));
        f.receive(f.start());
        f.receive(f.snapshot());
        mode.onLoadingRevealed();
        CHECK_FALSE(mode.isStarted());
        CHECK_FALSE(mode.hasPublishedPresentation());
        f.checkClosed();
    };
    SUBCASE("disconnect") { checkEnd(3); }
    SUBCASE("surrender") { checkEnd(2); }
    SUBCASE("KO without authoritative history") { checkEnd(0); }
    SUBCASE("timeout without authoritative history") { checkEnd(1); }
}

TEST_CASE("only the current published batch can reveal controls and a blocked confirmation cannot reopen them")
{
    BattleFixture f;
    auto& mode = f.ready();
    f.receive(f.start());
    f.receive(f.snapshot());
    f.publish();
    const auto first = mode.delivery();
    REQUIRE(first.ack == PresentationAck::Presented);
    REQUIRE(first.awaitingReveal);
    REQUIRE(first.batch != 0);
    REQUIRE(first.candidate != 0);
    REQUIRE(first.frame == mode.hudWorld().frame());
    REQUIRE(first.map == view::readMapPresentation(mode.hudWorld()));
    f.advance();
    const auto current = mode.delivery();
    REQUIRE(current.ack == PresentationAck::Presented);
    REQUIRE(current.scene == first.scene);
    REQUIRE(current.branch == first.branch);
    REQUIRE(current.map == first.map);
    REQUIRE(current.frame == first.frame + 1);
    REQUIRE(current.batch != first.batch);
    REQUIRE(mode.hudWorld().hash() == mode.world().hash());
    REQUIRE(mode.hudLocalPlayer() == view::playerEntity(mode.hudWorld(), mode.localSlot()));
    mode.acknowledgeReveal(first.batch);
    REQUIRE(mode.delivery().awaitingReveal);
    REQUIRE_FALSE(mode.textPresentationRevealed());
    f.checkClosed();
    mode.setControlsBlocked(true);
    mode.acknowledgeReveal(current.batch);
    REQUIRE_FALSE(mode.delivery().awaitingReveal);
    REQUIRE_FALSE(mode.canSubmitInput());
    mode.setKey(InputKey::Attack, true, InputSource::Keyboard, 1);
    mode.setControlsBlocked(false);
    REQUIRE(mode.canSubmitInput());
    f.advance();
    const auto pending = f.pending();
    REQUIRE_FALSE(pending.empty());
    CHECK(pending.back().second.held == InputKey::None);
    CHECK(pending.back().second.pressed == InputKey::None);
}

TEST_CASE("party resync freezes a new occurrence before catch-up and preserves same-room holds")
{
    BattleFixture f;
    auto& mode = f.openParty();
    mode.setKey(InputKey::Attack, true, InputSource::Keyboard, 1);
    f.advance();
    const auto submitted = f.pending();
    REQUIRE_FALSE(submitted.empty());
    REQUIRE(submitted.back().second.held == InputKey::Attack);
    const auto published = mugen::sim::view::readMapPresentation(mode.hudWorld());
    const auto old = mode.delivery();
    REQUIRE(old.ack == PresentationAck::Presented);
    REQUIRE_FALSE(old.awaitingReveal);
    auto world = f.snapshotWorld(9, true);
    const auto actor = mugen::sim::view::playerEntity(world, mode.localSlot());
    REQUIRE(world.ecs().get<PlayerInputStateComponent>(actor).held == InputKey::Attack);
    REQUIRE(mugen::sim::view::readMapPresentation(world) == published);
    bool changed = false;
    SUBCASE("same map and same entry") {}
    SUBCASE("same map entered again")
    {
        world.ecs().singleton<MapRegion>().enteredFrame = world.frame();
        changed = true;
    }
    const auto targetMap = view::readMapPresentation(world);
    REQUIRE((targetMap != published) == changed);
    f.receive(f.snapshot(world));
    REQUIRE(mode.world().frame() == 9);
    REQUIRE(mugen::sim::view::readMapPresentation(mode.hudWorld()) == published);
    REQUIRE(mugen::sim::view::readMapPresentation(mode.world()) == mugen::sim::view::readMapPresentation(world));
    CHECK(mode.canSubmitInput() == !changed);
    Access::delay(mode, kDelayMs, 0);
    mode.setKey(InputKey::Jump, true, InputSource::Keyboard, 2);
    // 两帧都在下一次表现确认之前。只允许首帧携带一次松开。
    f.advance(2);
    const auto& packets = Access::outbound(mode);
    REQUIRE(packets.size() == 1);
    const auto& push = packets.front().push;
    REQUIRE(push.inputs_size() == 2);
    for (int i = 0; i < push.inputs_size(); ++i)
    {
        const auto& entry = push.inputs(i);
        CHECK(entry.frame() == 10u + i);
        PlayerInput input;
        REQUIRE(mugen::sim::net::decodePlayerInput(entry.input(), input));
        CHECK(input.slot == mode.localSlot());
        CHECK(input.direction == InputDirection::Neutral);
        CHECK(input.lateSteps.empty());
        if (changed)
        {
            CHECK(input.held == InputKey::None);
            CHECK(input.pressed == InputKey::None);
            CHECK(input.released == (i == 0 ? InputKey::Attack : InputKey::None));
        }
        else
        {
            CHECK(input.held == (InputKey::Attack | InputKey::Jump));
            CHECK(input.pressed == (i == 0 ? InputKey::Jump : InputKey::None));
            CHECK(input.released == InputKey::None);
        }
    }
    Access::flush(mode);
    CHECK(Access::sent(mode) == 2);
    const auto corrected = mode.delivery();
    REQUIRE(corrected.scene == old.scene);
    REQUIRE(corrected.branch != old.branch);
    REQUIRE(corrected.batch != old.batch);
    REQUIRE(corrected.candidate != old.candidate);
    REQUIRE(view::readMapPresentation(mode.world()) == targetMap);
    REQUIRE(corrected.map == targetMap);
    CHECK(corrected.frame == 11);
    CHECK_FALSE(mode.retryPresentation(old.candidate));
    // 追帧前的候选失效不代表出现遮盖。同入口只有实际交付经历 Preparing 才需再次揭盖。
    const bool preparing = corrected.ack == PresentationAck::Preparing;
    const bool needsReveal = targetMap != published || preparing;
    if (!preparing)
        REQUIRE(corrected.ack == PresentationAck::Presented);
    // 保持目标帧不动，允许异步资源在零逻辑步更新中完成。
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (mode.delivery().ack == PresentationAck::Preparing && std::chrono::steady_clock::now() < deadline)
    {
        REQUIRE_FALSE(mode.canSubmitInput());
        CHECK(view::readMapPresentation(mode.hudWorld()) == published);
        BattleFixture::pump();
        mode.onUpdate(0);
        REQUIRE(mode.world().frame() == 11);
    }
    const auto delivered = mode.delivery();
    REQUIRE(delivered.ack == PresentationAck::Presented);
    REQUIRE(delivered.map == targetMap);
    REQUIRE(delivered.awaitingReveal == needsReveal);
    REQUIRE(mode.canSubmitInput() == !needsReveal);
    REQUIRE(mode.hudWorld().hash() == mode.world().hash());
    REQUIRE(mode.hudLocalPlayer() == view::playerEntity(mode.hudWorld(), mode.localSlot()));
    mode.acknowledgeReveal(old.batch);
    CHECK(mode.delivery().awaitingReveal == needsReveal);
    CHECK(mode.canSubmitInput() == !needsReveal);
    if (preparing)
    {
        REQUIRE(delivered.batch != corrected.batch);
        mode.acknowledgeReveal(corrected.batch);
        CHECK(mode.delivery().awaitingReveal);
        CHECK_FALSE(mode.canSubmitInput());
    }
    mode.acknowledgeReveal(delivered.batch);
    CHECK_FALSE(mode.delivery().awaitingReveal);
    CHECK(mode.canSubmitInput());
}

TEST_CASE("same entry snapshot preserves only the unused map rebuild and invalidates stale callbacks")
{
    BattleFixture f;
    auto& mode = f.openParty();
    const auto published = mode.delivery();
    const auto hudHash = mode.hudWorld().hash();
    // 让权威世界先完成异图换房，避免初始地图预载或同图复用绕过地图读取。
    auto authority = f.snapshotWorld(5);
    const auto& rooms = mugen::conf::Config::instance().table<mugen::conf::RoomConfig>();
    const auto target = std::find_if(rooms.begin(), rooms.end(), [&](const auto& room) {
        return room.id != published.map.roomId && !room.mapKey.empty() && room.mapKey != published.map.mapKey;
    });
    REQUIRE(target != rooms.end());
    const auto path = target->mapKey.ends_with(".layer") ? target->mapKey : "/mugen/map/" + target->mapKey + ".layer";
    MapRegion region;
    region.mapKey = target->mapKey;
    REQUIRE(region.load(path));
    std::vector<room::rules::PlayerRoomSpawn> spawns;
    std::string error;
    for (const auto& range : region.moveRanges)
    {
        const mugen::FixedVec3 center{range.x + range.width / mugen::Fixed::fromInt(2), {},
                                      range.y + range.height / mugen::Fixed::fromInt(2)};
        if (!room::rules::queryTransferPlayerSpawns(authority, region, center, 1, spawns, error))
            continue;
        mugen::test::admitTransferRequest(authority, target->id, center, 1);
        break;
    }
    REQUIRE(authority.tick(FrameInput{.frame = 6}));
    const auto destination = view::readMapPresentation(authority);
    REQUIRE(destination.roomId == target->id);
    REQUIRE(destination.mapKey == target->mapKey);
    const auto snapshot = f.snapshot(authority);
    f.receive(snapshot);
    REQUIRE(view::readMapPresentation(mode.world()) == destination);

    bool spent = false;
    SUBCASE("unused rebuild survives correction") {}
    SUBCASE("spent rebuild stays spent after correction") { spent = true; }
    BattleDelivery first;
    BattleDelivery failed;
    {
        // 只遮住渲染器要读的这一份文件，退出作用域后恢复真实资源，包括断言失败路径。
        class HiddenLayer final
        {
        public:
            explicit HiddenLayer(const std::string& file)
            {
                m_mount = mugen::io::vfs()->mountMemory(file, {100, vfs::MountFlags::ReadOnly | vfs::MountFlags::Opaque});
                REQUIRE(m_mount != 0);
            }
            ~HiddenLayer() { CHECK(mugen::io::vfs()->unmount(m_mount) == vfs::Error::OK); }

        private:
            vfs::MountId m_mount = 0;
        } hidden(path);
        REQUIRE(mugen::io::vfs()->fileSize(path) < 0);
        mode.onUpdate(0);
        first = mode.delivery();
        REQUIRE(first.map == destination);
        REQUIRE(first.ack == PresentationAck::Failed);
        REQUIRE(first.mapFailure);
        REQUIRE(first.retryable);
        if (spent)
        {
            REQUIRE(mode.retryPresentation(first.candidate));
            mode.onUpdate(0);
            REQUIRE(mode.delivery().candidate != first.candidate);
        }
        failed = mode.delivery();
        REQUIRE(failed.ack == PresentationAck::Failed);
        REQUIRE(failed.mapFailure);
        REQUIRE(failed.retryable == !spent);
    }
    REQUIRE(mugen::io::vfs()->fileSize(path) > 0);
    // 同一份序列化快照必须真正进入 onSnapshot，不能靠资源恢复自动重建。
    f.receive(snapshot);
    REQUIRE(mode.delivery().branch != failed.branch);
    CHECK_FALSE(mode.retryPresentation(failed.candidate));
    mode.onUpdate(0);
    const auto corrected = mode.delivery();
    REQUIRE(corrected.scene == failed.scene);
    REQUIRE(corrected.map == destination);
    REQUIRE(corrected.candidate != 0);
    REQUIRE(corrected.candidate != failed.candidate);
    REQUIRE(corrected.ack == PresentationAck::Failed);
    REQUIRE(corrected.mapFailure);
    CHECK(mode.hudWorld().hash() == hudHash);
    CHECK_FALSE(mode.retryPresentation(first.candidate));
    CHECK_FALSE(mode.retryPresentation(failed.candidate));
    mode.acknowledgeReveal(failed.batch);
    CHECK_FALSE(mode.canSubmitInput());
    CHECK(corrected.retryable == !spent);
    if (spent)
    {
        CHECK_FALSE(mode.retryPresentation(corrected.candidate));
        mode.onUpdate(0);
        CHECK(mode.delivery().ack == PresentationAck::Failed);
        CHECK(mode.hudWorld().hash() == hudHash);
        return;
    }
    REQUIRE(mode.retryPresentation(corrected.candidate));
    REQUIRE(mode.delivery().candidate != corrected.candidate);
    CHECK_FALSE(mode.retryPresentation(corrected.candidate));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (mode.delivery().ack == PresentationAck::Preparing && std::chrono::steady_clock::now() < deadline)
    {
        BattleFixture::pump();
        mode.onUpdate(0);
    }
    const auto rebuilt = mode.delivery();
    REQUIRE(rebuilt.ack == PresentationAck::Presented);
    REQUIRE(mode.presentationReady());
    REQUIRE(rebuilt.map == destination);
    REQUIRE(rebuilt.awaitingReveal);
    CHECK(mode.hudWorld().hash() == mode.world().hash());
    mode.acknowledgeReveal(published.batch);
    mode.acknowledgeReveal(failed.batch);
    CHECK(mode.delivery().awaitingReveal);
    CHECK_FALSE(mode.canSubmitInput());
    mode.acknowledgeReveal(rebuilt.batch);
    CHECK(mode.canSubmitInput());
}

TEST_CASE("serialized resume snapshot must preserve the admitted slot to actor bindings")
{
    BattleFixture f;
    auto& mode = f.ready();
    f.receive(f.start());
    REQUIRE(mode.isAwaitingSnapshot());
    auto world = f.snapshotWorld(5);
    auto& slots = world.ecs().singleton<PlayerSlots>().entities;
    REQUIRE(slots.size() == 2);
    const auto local = slots.at(1);
    REQUIRE(local != slots.at(0));
    SUBCASE("original bindings publish")
    {
        f.receive(f.snapshot(world));
        REQUIRE(mode.isStarted());
        REQUIRE(mode.localPlayer() == local);
        f.publish();
        CHECK(mode.hudLocalPlayer() == local);
    }
    SUBCASE("exchanged live bindings fail before replacement")
    {
        std::swap(slots.at(0), slots.at(1));
        f.receive(f.snapshot(world));
        CHECK(mode.recoveryFailed());
        CHECK_FALSE(mode.isStarted());
        CHECK(Access::sync(mode).session().currentFrame() == 0);
        CHECK_FALSE(mode.hasPublishedPresentation());
        f.checkClosed();
    }
}

TEST_CASE("Ready ignores unrelated starts and shares one recovery budget across Start and snapshot")
{
    BattleFixture f;
    auto& mode = f.ready();
    auto stale = f.start();
    stale.set_battle_id(kBattle + 1);
    stale.clear_setup();
    f.receive(stale);
    mode.onUpdate(10);
    CHECK_FALSE(mode.hasReceivedStart());
    CHECK_FALSE(mode.recoveryFailed());
    SUBCASE("no start") {}
    SUBCASE("start after ten seconds")
    {
        f.receive(f.start());
        REQUIRE(mode.isAwaitingSnapshot());
    }
    mode.onUpdate(4);
    CHECK_FALSE(mode.recoveryFailed());
    mode.onUpdate(1);
    REQUIRE(mode.recoveryFailed());
    f.receive(f.start());
    f.receive(f.snapshot());
    CHECK_FALSE(mode.isStarted());
    CHECK_FALSE(mode.hasEnded());
    f.checkClosed();
}

TEST_CASE("matching invalid Start locks recovery before bootstrap")
{
    BattleFixture f;
    auto& mode = f.ready();
    auto push = f.start();
    WorldSetup setup;
    REQUIRE(mugen::sim::net::decodeWorldSetup(push.setup(), setup));
    SUBCASE("broken setup") { push.set_setup("invalid"); }
    SUBCASE("different room")
    {
        setup.roomId = 2010101;
        push.set_setup(mugen::sim::net::encodeWorldSetup(setup));
    }
    SUBCASE("swapped classes")
    {
        std::swap(setup.players[0], setup.players[1]);
        std::swap(setup.players[0].slot, setup.players[1].slot);
        push.set_setup(mugen::sim::net::encodeWorldSetup(setup));
    }
    SUBCASE("duplicate roster slot") { push.mutable_players(0)->set_slot(1); }
    SUBCASE("wrong roster class") { push.mutable_players(0)->set_class_id(1); }
    SUBCASE("missing roster") { push.clear_players(); }
    SUBCASE("duplicate identity") { push.mutable_players(0)->set_player_id(kSelf); }
    SUBCASE("wrong self slot") { push.set_local_slot(0); }
    SUBCASE("wrong slot count") { push.set_slot_count(3); }
    f.receive(push);
    REQUIRE(mode.recoveryFailed());
    f.receive(f.start());
    CHECK_FALSE(mode.hasReceivedStart());
    CHECK_FALSE(mode.hasEnded());
    f.checkClosed();
}

TEST_CASE("rejoin cannot open from a frame zero start alone")
{
    BattleFixture f;
    auto& mode = f.ready();
    f.receive(f.start(false));
    CHECK(mode.recoveryFailed());
    CHECK_FALSE(mode.isStarted());
    mode.onUpdate(15);
    CHECK(mode.recoveryFailed());
    f.checkClosed();
}

TEST_CASE("rejected snapshot cannot publish bootstrap or recover through a later packet")
{
    BattleFixture f;
    auto& mode = f.ready();
    f.receive(f.start());
    REQUIRE(mode.isAwaitingSnapshot());
    auto bad = f.snapshot();
    SUBCASE("invalid archive") { bad.set_world("invalid"); }
    SUBCASE("frame mismatch") { bad.set_frame(bad.frame() + 1); }
    f.receive(bad);
    REQUIRE(mode.recoveryFailed());
    f.receive(f.snapshot());
    mode.onUpdate(0);
    CHECK_FALSE(mode.isStarted());
    CHECK_FALSE(mode.hasPublishedPresentation());
    CHECK_FALSE(mode.hasEnded());
    f.checkClosed();
}

TEST_CASE("delayed recovery and covered catch-up submit nothing until publication and actual reveal")
{
    BattleFixture f;
    auto& mode = f.ready();
    f.receive(f.start());
    REQUIRE(mode.isAwaitingSnapshot());
    REQUIRE(mode.localSlot() == 1);
    auto stale = f.snapshot();
    stale.set_battle_id(kBattle + 1);
    stale.clear_world();
    f.receive(stale);
    Access::delay(mode, kDelayMs, kDelayMs);
    f.receive(f.snapshot());
    REQUIRE(Access::inbound(mode).size() == 1);
    mode.onUpdate(1);
    CHECK(mode.isAwaitingSnapshot());
    CHECK_FALSE(mode.hasPublishedPresentation());
    f.checkClosed();
    Access::flush(mode);
    REQUIRE(mode.isStarted());
    REQUIRE(mode.world().frame() == 5);
    CHECK_FALSE(mode.hasPublishedPresentation());
    mode.onLoadingRevealed();
    CHECK_FALSE(mode.textPresentationRevealed());
    f.checkClosed();
    mode.sampler().setKey(InputKey::Jump, true);
    f.advance(4);
    CHECK(mode.sampler().hasChange());
    f.checkClosed();
    f.publish();
    Access::delay(mode, 0, 0);
    f.advance();
    f.checkClosed();
    const auto covered = mode.world().frame();
    Access::delay(mode, kDelayMs, 0);
    mode.sampler().setDirectionKey(DirectionKey::Left, true);
    mode.onLoadingRevealed();
    REQUIRE(mode.canSubmitInput());
    mode.setKey(InputKey::Attack, true, InputSource::Keyboard, 1);
    f.advance();
    REQUIRE(Access::outbound(mode).size() == 1);
    const auto& push = Access::outbound(mode).front().push;
    REQUIRE(push.inputs_size() > 0);
    for (const auto& entry : push.inputs())
        CHECK(entry.frame() > covered);
    PlayerInput wire;
    REQUIRE(mugen::sim::net::decodePlayerInput(push.inputs(push.inputs_size() - 1).input(), wire));
    CHECK(wire.pressed == InputKey::Attack);
    CHECK(wire.held == InputKey::Attack);
    CHECK(wire.direction == InputDirection::Neutral);
    Access::flush(mode);
    REQUIRE(Access::sent(mode) == 1);
    const auto pending = f.pending();
    REQUIRE_FALSE(pending.empty());
    const auto& input = pending.back().second;
    CHECK(pending.back().first > covered);
    CHECK(input.slot == 1);
    CHECK(input.pressed == InputKey::Attack);
    CHECK(input.held == InputKey::Attack);
    CHECK(input.released == InputKey::None);
    CHECK(input.direction == InputDirection::Neutral);
}

TEST_CASE("authoritative disconnect wins while waiting for recovery")
{
    BattleFixture f;
    auto& mode = f.ready();
    SUBCASE("before Start") {}
    SUBCASE("snapshot in transit")
    {
        f.receive(f.start());
        Access::delay(mode, 0, kDelayMs);
        f.receive(f.snapshot());
        REQUIRE_FALSE(Access::inbound(mode).empty());
    }
    f.receive(f.end(3));
    f.receive(f.start());
    mode.onUpdate(16);
    CHECK(mode.ending().stage() == Stage::Immediate);
    CHECK(Access::inbound(mode).empty());
    CHECK_FALSE(mode.recoveryFailed());
    f.checkClosed();
}

TEST_CASE("missing final history preserves the published HUD and rejects rebuild and late reveal")
{
    BattleFixture f;
    auto& mode = f.open();
    const auto prior = mode.delivery();
    REQUIRE(prior.ack == PresentationAck::Presented);
    REQUIRE(prior.candidate != 0);
    const auto hash = mode.hudWorld().hash();
    const auto player = mode.hudLocalPlayer();
    const auto frame = static_cast<uint32_t>(prior.frame + 1);
    REQUIRE(Access::sync(mode).authoritativeThrough() < frame);
    mode.setControlsBlocked(true);
    f.receive(f.end(1, frame));
    REQUIRE(mode.ending().stage() == Stage::Draining);
    mode.requestLeave();
    mode.setControlsBlocked(false);
    mode.acknowledgeReveal(prior.batch);
    mode.onUpdate(0);
    REQUIRE(mode.ending().stage() == Stage::Failed);
    REQUIRE(mode.ending().dialog() == "战斗已结束，无法展示终局画面");
    CHECK_FALSE(mode.delivery().retryable);
    CHECK_FALSE(mode.retryPresentation(prior.candidate));
    CHECK_FALSE(mode.retryPresentation(mode.delivery().candidate));
    f.receive(f.snapshot(frame));
    f.receive(f.end(2, frame));
    mode.onUpdate(0);
    CHECK(mode.ending().stage() == Stage::Failed);
    CHECK(mode.hudWorld().hash() == hash);
    CHECK(mode.hudLocalPlayer() == player);
    CHECK_FALSE(mode.recoveryFailed());
    f.checkClosed();
}

TEST_CASE("KO drains the delayed snapshot and requires the exact authoritative end frame")
{
    BattleFixture f;
    auto& mode = f.ready();
    f.receive(f.start());
    Access::delay(mode, 0, kDelayMs);
    f.receive(f.snapshot());
    bool exact = true;
    SUBCASE("complete") {}
    SUBCASE("missing last frame") { exact = false; }
    f.receive(f.end(0, exact ? 5 : 6));
    mode.onUpdate(16);
    REQUIRE(mode.ending().stage() == Stage::Draining);
    Access::flush(mode);
    mode.onUpdate(0);
    if (exact)
    {
        f.publish();
        REQUIRE(mode.ending().stage() == Stage::Presented);
        CHECK(mode.hudWorld().frame() == 5);
    }
    else
    {
        CHECK(mode.ending().stage() == Stage::Failed);
        CHECK(mode.ending().dialog() == "战斗已结束，无法展示终局画面");
        CHECK_FALSE(mode.delivery().retryable);
        CHECK_FALSE(mode.retryPresentation(mode.delivery().candidate));
        CHECK_FALSE(mode.hasPublishedPresentation());
    }
    CHECK_FALSE(mode.recoveryFailed());
    f.checkClosed();
}

TEST_CASE("reselecting the same character rejects a stale rejoin before Ready")
{
    BattleFixture f;
    AppContext::get().gameSession()->party.begin(PartyPlayerId{kSelf}, 99);
    CHECK_FALSE(f.initWithOriginalIdentity());
    f.checkClosed();
}

TEST_CASE("reselecting the same character invalidates the old Ready callbacks")
{
    BattleFixture f;
    auto& mode = f.ready();
    AppContext::get().gameSession()->party.begin(PartyPlayerId{kSelf}, 99);
    CHECK_FALSE(mode.currentParticipation());
    f.receive(f.start());
    f.receive(f.end(3));
    CHECK_FALSE(mode.hasReceivedStart());
    CHECK_FALSE(mode.hasEnded());
    f.checkClosed();
}

TEST_CASE("queued input rechecks participation at dispatch and disconnect cancels both directions")
{
    BattleFixture f;
    auto& mode = f.open();
    Access::delay(mode, kDelayMs, kDelayMs);
    mode.setKey(InputKey::Jump, true, InputSource::Keyboard, 2);
    f.advance();
    REQUIRE(Access::outbound(mode).size() == 1);
    REQUIRE(Access::outbound(mode).front().push.inputs_size() > 0);
    REQUIRE(Access::sent(mode) == 0);
    SUBCASE("current generation delivers")
    {
        Access::flush(mode);
        CHECK(Access::sent(mode) == 1);
        return;
    }
    SUBCASE("generation changed before delivery")
    {
        AppContext::get().gameSession()->party.begin(PartyPlayerId{kSelf}, 99);
    }
    SUBCASE("explicit invalidation")
    {
        f.receive(f.snapshot(9));
        REQUIRE_FALSE(Access::inbound(mode).empty());
        mode.invalidateSession();
        CHECK(Access::inbound(mode).empty());
        CHECK(Access::outbound(mode).empty());
        auto sampler = mode.sampler();
        CHECK(sampler.sample(1).held == InputKey::None);
    }
    Access::flush(mode);
    f.receive(f.end(3));
    mode.onUpdate(1);
    CHECK_FALSE(mode.currentParticipation());
    CHECK_FALSE(mode.canSubmitInput());
    CHECK_FALSE(mode.hasEnded());
    CHECK_FALSE(Access::left(mode));
    CHECK(Access::sent(mode) == 0);
}

TEST_CASE("ordinary battle has no rejoin deadline and successful resync preserves physical holds")
{
    BattleFixture f;
    auto& mode = f.ready(false);
    mode.onUpdate(16);
    REQUIRE_FALSE(mode.recoveryFailed());
    f.receive(f.start(false));
    REQUIRE(mode.isStarted());
    f.publish();
    mode.onLoadingRevealed();
    REQUIRE(mode.canSubmitInput());
    mode.setKey(InputKey::Attack, true, InputSource::Keyboard, 1);
    f.advance();
    REQUIRE(Access::sent(mode) == 1);
    REQUIRE_FALSE(f.pending().empty());
    f.receive(f.snapshot(9));
    REQUIRE(mode.world().frame() == 9);
    CHECK(f.pending().empty());
    f.advance();
    REQUIRE(Access::sent(mode) == 2);
    const auto pending = f.pending();
    REQUIRE_FALSE(pending.empty());
    CHECK(pending.back().second.held == InputKey::Attack);
    CHECK(pending.back().second.pressed == InputKey::Attack);
}
}
}  // namespace
}  // namespace gameui

#endif
