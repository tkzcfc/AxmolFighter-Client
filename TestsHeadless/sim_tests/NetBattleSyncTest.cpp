#include "InputTestSupport.h"
#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/net/LockstepAuthority.h"
#include "mugen/sim/net/NetBattleSync.h"
#include "mugen/sim/net/NetCodec.h"
#include "mugen/render/battle/PoseTrack.h"
#include <array>
#include <cstdint>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::sim::net;
using namespace mugen::sim::rollback;

namespace
{
constexpr int32_t kDuelRoom  = 30002;  // 纯 PvP 竞技场，无怪物、无警告。
constexpr uint64_t kTestSeed = 20261;

// 挂载 VFS 并加载配置（幂等）。
void loadAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
}

// 单帧全部槽位的脚本输入。
using FrameScript = std::array<PlayerInput, kMaxBattlePlayers>;

// 生成确定性、可复现的逐帧逐槽位输入脚本。
std::vector<FrameScript> makeScript(uint64_t frames, int playerCount, uint64_t seed)
{
    std::mt19937 rng(static_cast<uint32_t>(seed));
    std::vector<FrameScript> script(frames);
    for (uint64_t frame = 1; frame <= frames; ++frame)
    {
        for (int slot = 0; slot < playerCount; ++slot)
        {
            const PlayerInput& last = frame == 1 ? PlayerInput{} : script[frame - 2][slot];
            PlayerInput& input      = script[frame - 1][slot];
            input                   = inputtest::randomNextInput(rng, last);
            input.slot              = static_cast<uint32_t>(slot);
        }
    }
    return script;
}

// 构建 PVP 决斗世界配置：槽位 0 与其余槽位互为敌对阵营。
WorldSetup duelSetup(int playerCount, uint64_t seed)
{
    loadAssets();
    WorldSetup setup;
    setup.seed      = seed;
    setup.mode      = WorldMode::Battle;
    setup.roomId    = kDuelRoom;
    setup.pvp       = true;
    setup.aiEnabled = false;
    const auto* room = conf::Config::instance().find<conf::RoomConfig>(kDuelRoom);
    REQUIRE(room != nullptr);
    for (int slot = 0; slot < playerCount; ++slot)
    {
        PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
        player.slot   = static_cast<uint32_t>(slot);
        player.level  = 1;
        player.camp   = slot == 0 ? 2 : 8;
        player.isAi   = false;
        setup.players.push_back(player);
    }
    return setup;
}

// 通过统一引导构建客户端世界，保证与权威世界初始状态一致。
World buildWorld(const WorldSetup& setup)
{
    World world;
    const auto heroes = bootstrapBattle(world, setup);
    if (heroes.empty())
        throw std::runtime_error("Cannot bootstrap duel world");
    return world;
}

// 确定性模拟延迟：槽位 0 通常准时、偶发迟到；其余槽位通常迟到一帧、偶发准时。
uint64_t deliveryLag(uint32_t slot, uint64_t frame)
{
    if (slot == 0)
        return frame % 47 == 0 ? 2 : 0;
    if (frame % (53 + slot) == 0)
        return 2;
    return frame % (31 + slot) == 0 ? 0 : 1;
}

// 运行权威世界并按延迟投递输入，返回每帧确认输入。
std::vector<FrameInput> runAuthority(LockstepAuthority& authority,
                                     const std::vector<FrameScript>& script,
                                     int playerCount,
                                     uint64_t frames)
{
    std::map<uint64_t, std::vector<std::pair<uint32_t, uint64_t>>> deliveries;
    for (uint64_t frame = 1; frame <= frames; ++frame)
        for (uint32_t slot = 0; slot < static_cast<uint32_t>(playerCount); ++slot)
            deliveries[frame + deliveryLag(slot, frame)].emplace_back(slot, frame);

    std::vector<FrameInput> confirmed(frames + 1);
    for (uint64_t frame = 1; frame <= frames; ++frame)
    {
        for (const auto& [slot, f] : deliveries[frame])
            authority.submitInput(slot, f, script[f - 1][slot]);
        confirmed[frame] = authority.step();
    }
    return confirmed;
}

// 以广播延迟消费确认输入，并领先预测本地槽位。
void driveClient(NetBattleSync& sync,
                 uint32_t localSlot,
                 const std::vector<FrameScript>& script,
                 const std::vector<FrameInput>& confirmed,
                 int playerCount,
                 uint64_t frames,
                 uint64_t bcastLag,
                 uint64_t lead)
{
    for (uint64_t step = 1; step <= frames + bcastLag; ++step)
    {
        const uint64_t f = step >= bcastLag + 1 ? step - bcastLag : 0;
        if (f >= 1 && f <= frames)
            for (uint32_t slot = 0; slot < static_cast<uint32_t>(playerCount); ++slot)
                sync.confirmInput(f, slot, confirmed[f].players[slot]);
        const uint64_t target = std::min<uint64_t>(step + lead, frames);
        if (step + lead <= frames)
            sync.submitLocalInput(target, script[target - 1][localSlot]);
        sync.session().advanceTo(target);
    }
    if (sync.session().currentFrame() == frames)
        sync.session().tick();
}
}  // namespace

TEST_CASE("Public command admission rejects reserved tags without queuing or rollback")
{
    const auto setup = duelSetup(2, kTestSeed);
    NetBattleSync sync(0, 2);
    sync.start(buildWorld(setup), 1000, 1000);
    LockstepAuthority authority(setup), reference(setup);
    REQUIRE(sync.session().tick());
    const auto hash = sync.session().hash();
    const auto stats = sync.session().stats();
    const auto authorityHash = authority.world().hash();
    for (const auto& command : std::vector<SystemCommand>{PauseCommand{}, SlowMotionCommand{}, StoryBeginCommand{0}})
    {
        CHECK_FALSE(sync.confirmSystem(1, command));
        CHECK_FALSE(sync.session().addConfirmedSystem(2, command));
        CHECK_FALSE(authority.submitSystem(1, command));
    }
    REQUIRE(sync.flushRollback());
    CHECK(sync.session().hash() == hash);
    CHECK(sync.session().stats().rollbacks == stats.rollbacks);
    CHECK(sync.session().stats().maxDepth == stats.maxDepth);
    CHECK(sync.session().stats().resimFrames == stats.resimFrames);
    CHECK(sync.session().stats().stalls == stats.stalls);
    CHECK(sync.session().stats().mispredictions == stats.mispredictions);
    CHECK(sync.session().stats().localMispredictions == stats.localMispredictions);
    CHECK(sync.session().stats().remoteMispredictions == stats.remoteMispredictions);
    CHECK(authority.world().hash() == authorityHash);
    REQUIRE(authority.submitSystem(1, StoryResumeCommand{}));
    REQUIRE(reference.submitSystem(1, StoryResumeCommand{}));
    const auto confirmed = authority.step();
    CHECK(encodeFrameInput(confirmed) == encodeFrameInput(reference.step()));
    CHECK(authority.world().hash() == reference.world().hash());
    REQUIRE(sync.confirmSystem(1, StoryResumeCommand{}));
    for (const auto& player : confirmed.players)
        sync.confirmInput(1, player.slot, player);
    REQUIRE(sync.flushRollback());
    CHECK(sync.session().hash() == authority.world().hash());
    REQUIRE(sync.session().tick());
    CHECK(sync.session().world().frame() == 2);
}

TEST_CASE("NetBattleSync timing extraction preserves lifecycle and exact feedback boundaries")
{
    const auto setup = duelSetup(2, kTestSeed);
    SUBCASE("raw constructor values and calibration occupancy")
    {
        NetBattleSyncConfig config;
        config.rollbackDepth = 0;
        config.localDelayMode = LocalDelayMode::Forced;
        config.localDelayForcedFrames = 99;
        NetBattleSync sync(0, 2, config);
        CHECK(sync.localDelayForcedFrames() == 99);
        sync.start(buildWorld(setup), 1000, 100);
        CHECK(sync.targetFrame(100) == 0);  // 原始深度仍用于目标上限。
        CHECK_FALSE(sync.inputReady(1599, 1));
        CHECK(sync.inputReady(1600, 1));
        sync.submitLocalInput(1, PlayerInput{});
        CHECK_FALSE(sync.inputReady(1600, 1));
        sync.setLocalDelayMode(LocalDelayMode::Forced, 99);
        CHECK(sync.localDelayForcedFrames() == config.localDelayDebugMaxFrames);
        CHECK(sync.localInputDelayFrames() == 0);
    }
    SUBCASE("echo ordering and automatic delay interval boundaries")
    {
        NetBattleSyncConfig config;
        config.frameMs = 10;
        config.localDelayRttThresholdMs = 100;
        config.localDelayLowerMarginMs = 0;
        config.localDelayLowerHoldMs = 200;
        NetBattleSync sync(0, 2, config);
        sync.start(buildWorld(setup), 1000, 0);
        ServerInputFeedback feedback;
        feedback.lateInputs = (uint64_t{1} << 32) + 7;
        sync.onServerFeedback(feedback, 99);
        CHECK(sync.rttMs() == 0);
        CHECK(sync.serverLateInputs() == feedback.lateInputs);
        CHECK(sync.lateInputs() == 7);
        feedback.echoClientTimeMs = 100;
        sync.onServerFeedback(feedback, 99);  // 未来回显无效。
        CHECK(sync.rttMs() == 0);
        feedback.echoClientTimeMs = 1;
        sync.onServerFeedback(feedback, 101);  // 阈值等号不启用 D。
        CHECK(sync.rttMs() == 100);
        CHECK(sync.rttJitterMs() == 50);
        CHECK(sync.localInputDelayFrames() == 0);
        feedback.echoClientTimeMs = 2;
        sync.onServerFeedback(feedback, 110);  // 旧 RTT 先计算偏差，再更新 RTT。
        CHECK(sync.rttMs() == 101);
        CHECK(sync.rttJitterMs() == 40);
        CHECK(sync.localInputDelayFrames() == 1);
        feedback.echoClientTimeMs = 0;
        sync.setLocalDelayMode(LocalDelayMode::Forced, 3);
        sync.onServerFeedback(feedback, 209);
        CHECK(sync.localInputDelayFrames() == 1);
        sync.onServerFeedback(feedback, 210);
        CHECK(sync.localInputDelayFrames() == 2);
        sync.onServerFeedback(feedback, 210);
        CHECK(sync.localInputDelayFrames() == 2);
        sync.setLocalDelayMode(LocalDelayMode::Auto, 0);
        sync.onServerFeedback(feedback, 300);
        sync.onServerFeedback(feedback, 499);
        CHECK(sync.localInputDelayFrames() == 2);
        sync.onServerFeedback(feedback, 500);
        CHECK(sync.localInputDelayFrames() == 1);
    }
    SUBCASE("automatic lowering retains the zero timestamp sentinel")
    {
        NetBattleSyncConfig config;
        config.localDelayMode = LocalDelayMode::Forced;
        config.localDelayForcedFrames = 1;
        config.localDelayRaiseIntervalMs = 0;
        config.localDelayLowerHoldMs = 200;
        NetBattleSync sync(0, 2, config);
        sync.start(buildWorld(setup), 1000, 0);
        sync.onServerFeedback({}, 0);
        REQUIRE(sync.localInputDelayFrames() == 1);
        sync.setLocalDelayMode(LocalDelayMode::Auto, 0);
        sync.onServerFeedback({}, 0);
        sync.onServerFeedback({}, 1);
        sync.onServerFeedback({}, 200);
        CHECK(sync.localInputDelayFrames() == 1);
        sync.onServerFeedback({}, 201);
        CHECK(sync.localInputDelayFrames() == 0);
    }
    SUBCASE("effective frontier and shrink span include exact boundaries")
    {
        NetBattleSyncConfig config;
        config.inputDelayFrames = 12;
        config.localDelayMode = LocalDelayMode::Off;
        config.shrinkWindowFrames = 3;
        NetBattleSync sync(0, 2, config);
        sync.start(buildWorld(setup), 1000, 1000);
        sync.submitLocalInput(20, PlayerInput{});
        sync.resetClock(1000, 1000);  // 有效起点恰为 21。
        ServerInputFeedback feedback;
        feedback.slackSamples = 1;
        feedback.slackMin = -1;
        feedback.slackFrame = 20;
        sync.onServerFeedback(feedback, 1000);
        CHECK(sync.inputLeadFrames() == 12);
        CHECK(sync.lastSlackFrames() == -1);
        feedback.slackFrame = 21;
        sync.onServerFeedback(feedback, 1000);
        CHECK(sync.inputLeadFrames() == 15);
        feedback.slackMin = 4;
        sync.onServerFeedback(feedback, 1000);
        feedback.slackFrame = 23;
        sync.onServerFeedback(feedback, 1000);
        CHECK(sync.inputLeadFrames() == 15);
        feedback.slackFrame = 24;
        sync.onServerFeedback(feedback, 1000);
        CHECK(sync.inputLeadFrames() == 14);
    }
    SUBCASE("resync and repeated start expose staged timestamp with old state")
    {
        NetBattleSync sync(0, 2, {});
        sync.start(buildWorld(setup), 1000, 1000);
        sync.setLocalDelayMode(LocalDelayMode::Forced, 3);
        ServerInputFeedback feedback;
        feedback.echoClientTimeMs = 1900;
        feedback.lateInputs = 9;
        sync.onServerFeedback(feedback, 2200);
        sync.submitLocalInput(1, PlayerInput{});
        const uint64_t initialHash = sync.session().hashAt(0);
        REQUIRE(initialHash != 0);
        CHECK_FALSE(sync.reportHashCheck(0, initialHash));
        CHECK(sync.reportHashCheck(0, initialHash ^ 1));
        const auto lead = sync.inputLeadFrames();
        const auto delay = sync.localInputDelayFrames();
        const auto frontier = sync.scheduledThroughFrame();
        InputSampler sampler;
        ByteBuffer invalid;
        invalid.writeByte(0);
        invalid.writeFinish();
        CHECK_FALSE(sync.resync(0, invalid, sampler));
        CHECK(sync.scheduledThroughFrame() == frontier);
        ByteBuffer snapshot;
        sync.session().world().serialize(snapshot);
        REQUIRE(sync.resync(0, snapshot, sampler));
        CHECK(sync.scheduledThroughFrame() == 0);
        CHECK(sync.inputLeadFrames() == lead);
        CHECK(sync.localInputDelayFrames() == delay);
        CHECK(sync.rttMs() == 300);
        sync.submitLocalInput(4, PlayerInput{});
        sync.resetClock(1200, 1000);
        CHECK(sync.clockOffsetMs() == 200);
        CHECK(sync.rttMs() == 300);
        // 探针同时观察新开始时间及旧偏移、D、安排和对账记录。
        struct ProbeState
        {
            NetBattleSync* sync;
            uint32_t lead;
            uint32_t delay;
            uint64_t frontier;
            std::vector<bool> phases;
        } probe{&sync, lead, delay, sync.scheduledThroughFrame(), {}};
        sync.session().setSnapshotProbe(&probe, [](void* context, bool begin) {
            auto& state = *static_cast<ProbeState*>(context);
            auto& observed = *state.sync;
            state.phases.push_back(begin);
            CHECK(observed.estimatedServerFrame(3000) == 36);  // (3000 + 200 - 2000) / 33。
            CHECK(observed.clockOffsetMs() == 200);
            CHECK(observed.inputLeadFrames() == state.lead);
            CHECK(observed.localInputDelayFrames() == state.delay);
            CHECK(observed.rttMs() == 300);
            CHECK(observed.rttJitterMs() == 150);
            CHECK(observed.serverLateInputs() == 9);
            CHECK(observed.scheduledThroughFrame() == state.frontier);
            CHECK(observed.hashMatchCount() == 1);
            CHECK(observed.desynced());
            CHECK(observed.localDelayMode() == LocalDelayMode::Forced);
            CHECK(observed.localDelayForcedFrames() == 3);
        });
        sync.start(buildWorld(setup), 2000, 3000);
        sync.session().setSnapshotProbe(nullptr, nullptr);
        REQUIRE(probe.phases.size() == 2);
        CHECK(probe.phases[0]);
        CHECK_FALSE(probe.phases[1]);
        CHECK(sync.clockOffsetMs() == -1000);
        CHECK(sync.localInputDelayFrames() == 0);
        CHECK(sync.rttMs() == 0);
        CHECK(sync.scheduledThroughFrame() == 0);
        CHECK(sync.hashMatchCount() == 0);
        CHECK_FALSE(sync.desynced());
        CHECK(sync.localDelayForcedFrames() == 3);
        CHECK_FALSE(sync.inputReady(4499, 1));
        CHECK(sync.inputReady(4500, 1));
        sync.start(buildWorld(setup), 0, 10);
        CHECK(sync.estimatedServerFrame(10000) == 0);
        CHECK(sync.estimatedServerNowMs(0) == 0);
    }
}

TEST_CASE("NetBattleSync estimates server frame from clock offset")
{
    NetBattleSync sync(0, 2, {});
    sync.start(buildWorld(duelSetup(2, kTestSeed)), 1000, 1000);

    CHECK(sync.estimatedServerFrame(1000) == 0);
    CHECK(sync.estimatedServerFrame(1000 + 33 * 5) == 5);
    CHECK(sync.estimatedServerFrame(1000 + 33 * 5 + 10) == 5);  // 尚未到第 6 帧。

    // 目标帧 = 服务器帧 + 输入延迟（默认 4）。
    CHECK(sync.targetFrame(1000) == 4);
    CHECK(sync.targetFrame(1000 + 33 * 5) == 9);

    // 时钟偏移 EMA 平滑：首个样本为 0，后续样本按 1/8 逼近。
    CHECK(sync.clockOffsetMs() == 0);
    sync.onServerClock(10, 1330, 1400);  // 样本 = -70。
    CHECK(sync.clockOffsetMs() == -8);
}

TEST_CASE("NetBattleSync reconciles confirmed inputs and hashes against authority")
{
    constexpr int playerCount = 2;
    constexpr uint64_t frames = 300;
    const auto setup  = duelSetup(playerCount, kTestSeed);
    const auto script = makeScript(frames, playerCount, kTestSeed);

    LockstepAuthority authority(setup);
    const auto confirmed = runAuthority(authority, script, playerCount, frames);

    NetBattleSync sync(0, playerCount, {});
    sync.start(buildWorld(setup), 0, 0);
    driveClient(sync, 0, script, confirmed, playerCount, frames, 2, 5);

    // 确认输入触发的回滚应发生。
    CHECK(sync.session().stats().rollbacks > 0);
    const uint64_t confirmedFrame = sync.session().confirmedFrame();
    CHECK(confirmedFrame >= frames);

    // 对账哈希帧不触发重同步。
    for (uint64_t h = kHashInterval; h <= confirmedFrame; h += kHashInterval)
        CHECK_FALSE(sync.reportHashCheck(h, authority.hashAt(h)));

    // 收集的客户端哈希与权威一致。
    std::vector<std::pair<uint64_t, uint64_t>> clientHashes;
    sync.collectClientHashes(clientHashes);
    CHECK(!clientHashes.empty());
    for (const auto& [frame, hash] : clientHashes)
    {
        INFO("hash frame " << frame);
        CHECK(hash == authority.hashAt(frame));
    }
}

TEST_CASE("NetBattleSync flushRollback corrects hash before reconciliation")
{
    constexpr int playerCount = 2;
    constexpr uint64_t frames = 60;
    const auto setup  = duelSetup(playerCount, kTestSeed);
    const auto script = makeScript(frames, playerCount, kTestSeed);

    LockstepAuthority authority(setup);
    const auto confirmed = runAuthority(authority, script, playerCount, frames);

    NetBattleSync sync(0, playerCount, {});
    sync.start(buildWorld(setup), 0, 0);

    // 先只预测本地槽位，不确认任何输入。
    for (uint64_t frame = 1; frame <= frames; ++frame)
    {
        sync.submitLocalInput(frame, script[frame - 1][0]);
        sync.session().advanceTo(frame);
    }
    // 一次性确认全部帧：远端槽位与迟到替换会产生待回滚。
    for (uint64_t frame = 1; frame <= frames; ++frame)
        for (uint32_t slot = 0; slot < playerCount; ++slot)
            sync.confirmInput(frame, slot, confirmed[frame].players[slot]);
    CHECK(sync.session().stats().mispredictions > 0);

    // 刷新待回滚后，确认帧哈希与权威一致。
    sync.flushRollback();
    const uint64_t c = sync.session().confirmedFrame();
    CHECK(c >= frames);
    CHECK(sync.session().hashAt(c) == authority.hashAt(c));
}

TEST_CASE("NetBattleSync resync recovers a desynced client")
{
    constexpr int playerCount = 2;
    constexpr uint64_t frames = 200;
    const auto setup  = duelSetup(playerCount, kTestSeed);
    const auto script = makeScript(frames, playerCount, kTestSeed);

    LockstepAuthority authority(setup);
    const auto confirmed = runAuthority(authority, script, playerCount, frames);

    NetBattleSync sync(0, playerCount, {});
    sync.start(buildWorld(setup), 0, 0);
    driveClient(sync, 0, script, confirmed, playerCount, frames, 2, 5);
    CHECK(sync.session().hashAt(frames) == authority.hashAt(frames));

    // 制造失步：篡改角色位置。
    sync.session().world().ecs().each<TransformComponent>(
        [](Entity, TransformComponent& t) { t.position.x = t.position.x + Fixed::fromInt(1); });
    CHECK(sync.session().hash() != authority.hashAt(frames));

    // 采用权威当前快照复位。
    std::string snapshot;
    authority.serializeWorld(snapshot);
    ByteBuffer buffer;
    for (uint8_t b : snapshot)
        buffer.writeByte(b);
    buffer.writeFinish();
    InputSampler sampler;
    CHECK(sync.resync(frames, buffer, sampler));
    CHECK(sync.session().hash() == authority.hashAt(frames));
}

TEST_CASE("NetBattleSync rejoin from a far-ahead snapshot realigns clock and frame target")
{
    constexpr int playerCount = 2;
    constexpr uint64_t frames = 200;
    const auto setup  = duelSetup(playerCount, kTestSeed);
    const auto script = makeScript(frames, playerCount, kTestSeed);

    LockstepAuthority authority(setup);
    const auto confirmed = runAuthority(authority, script, playerCount, frames);
    (void)confirmed;

    // 重连：世界按开始参数引导（帧 0），时钟基于帧 0 时间戳，估计服务器帧停在 0 附近。
    constexpr uint64_t kStartServerMs = 100000;
    constexpr uint64_t kLocalNowMs    = 5000;
    NetBattleSync sync(1, playerCount, {});
    sync.start(buildWorld(setup), kStartServerMs, kLocalNowMs);
    CHECK(sync.estimatedServerFrame(kLocalNowMs) == 0);

    // 快照在帧 200，服务器此刻时间 = 帧 0 时间戳 + 200 帧。
    std::string snapshot;
    authority.serializeWorld(snapshot);
    ByteBuffer buffer;
    for (uint8_t b : snapshot)
        buffer.writeByte(b);
    buffer.writeFinish();
    InputSampler sampler;
    REQUIRE(sync.resync(frames, buffer, sampler));
    sync.resetClock(kStartServerMs + frames * 33, kLocalNowMs);

    CHECK(sync.session().currentFrame() == frames);
    CHECK(sync.session().confirmedFrame() == frames);
    CHECK(sync.estimatedServerFrame(kLocalNowMs) == frames);
    // 目标帧立即位于快照帧之后（服务器帧 + 输入延迟），无需等待 EMA 收敛。
    CHECK(sync.targetFrame(kLocalNowMs) == frames + 4);
    CHECK(sync.session().hash() == authority.hashAt(frames));
}

TEST_CASE("LockstepAuthority releaseSlot drops queued input and idles the slot")
{
    const auto setup = duelSetup(2, kTestSeed);
    LockstepAuthority authority(setup);

    // 槽位 1 在帧 1 按住普攻并向右跑，帧 3、4 的输入已排队。
    PlayerInput hold = inputtest::dirInput(1, InputDirection::Right);
    hold.held        = InputKey::Attack;
    hold.pressed     = InputKey::Attack;
    CHECK(authority.submitInput(1, 1, hold));
    authority.step();
    auto release = inputtest::dirInput(1, InputDirection::Left);
    release.released = InputKey::Attack;
    CHECK(authority.submitInput(1, 3, release));
    CHECK(authority.submitInput(1, 4, inputtest::dirInput(1, InputDirection::Left)));

    authority.releaseSlot(1);

    // releaseSlot 注入“全部松开 + Neutral”。
    const auto f2 = authority.step();
    REQUIRE(f2.players.size() == 2);
    CHECK(f2.players[1].direction == InputDirection::Neutral);
    CHECK(f2.players[1].held == InputKey::None);
    CHECK(f2.players[1].released == InputKey::Attack);
    // 已排队的跑动输入被丢弃，其后缺失输入按状态不变填帧。
    const auto f3 = authority.step();
    CHECK(f3.players[1].direction == InputDirection::Neutral);
    CHECK(f3.players[1].held == InputKey::None);
    CHECK(f3.players[1].released == InputKey::None);
    const auto f4 = authority.step();
    CHECK(f4.players[1].direction == InputDirection::Neutral);
}

namespace
{
// 构造一条首次到达输入的反馈样本。
ServerInputFeedback slackSample(int64_t slack, uint64_t frame, uint64_t echoMs = 0, uint64_t late = 0)
{
    ServerInputFeedback fb;
    fb.slackMin           = slack;
    fb.slackFrame         = frame;
    fb.slackSamples       = 2;
    fb.echoClientTimeMs   = echoMs;
    fb.lateInputs         = late;
    return fb;
}

PlayerInput atkInput(uint32_t slot)
{
    return inputtest::tapInput(slot, InputKey::Attack);
}

PlayerInput runInput(uint32_t slot)
{
    return inputtest::dirInput(slot, InputDirection::Right);
}
}  // namespace

TEST_CASE("NetBattleSync measures RTT from the echoed client timestamp")
{
    NetBattleSync sync(0, 2, {});
    sync.start(buildWorld(duelSetup(2, kTestSeed)), 1000, 1000);
    CHECK(sync.rttMs() == 0);

    sync.onServerFeedback(slackSample(5, 10, /*echo*/ 2000), 2080);  // 首个样本 80ms。
    CHECK(sync.rttMs() == 80);
    CHECK(sync.rttJitterMs() == 40);
    sync.onServerFeedback(slackSample(5, 12, /*echo*/ 3000), 3160);  // 160ms：EMA 1/8 逼近。
    CHECK(sync.rttMs() == 90);
    // 无回显或回显时间在未来的样本被忽略。
    sync.onServerFeedback(slackSample(5, 14, 0), 4000);
    sync.onServerFeedback(slackSample(5, 16, 9000), 4000);
    CHECK(sync.rttMs() == 90);
}

TEST_CASE("NetBattleSync grows the input lead fast and ignores stale feedback")
{
    NetBattleSyncConfig config;
    config.inputDelayFrames = 4;
    NetBattleSync sync(0, 2, config);
    sync.start(buildWorld(duelSetup(2, kTestSeed)), 1000, 1000);
    CHECK(sync.inputLeadFrames() == 4);
    CHECK(sync.targetFrame(1000) == 4);

    // 富余充足：不变。
    sync.onServerFeedback(slackSample(3, 5), 1100);
    CHECK(sync.inputLeadFrames() == 4);

    // 迟到 3 帧（富余 -3）：一次补足缺口 = 目标富余 2 - (-3) = 5。
    sync.onServerFeedback(slackSample(-3, 6, 0, 7), 1200);
    CHECK(sync.inputLeadFrames() == 9);
    CHECK(sync.serverLateInputs() == 7);
    CHECK(sync.lastSlackMin() == -3);
    CHECK(sync.targetFrame(1000) == 9);

    // 领先量变化前发出的帧（帧号小于生效帧 1）已无参考价值；用推进过的会话模拟：先推进 20 帧再变化。
    for (uint64_t f = 1; f <= 20; ++f)
    {
        sync.submitLocalInput(f, PlayerInput{});
        sync.session().advanceTo(f);
    }
    sync.onServerFeedback(slackSample(-10, 30), 1300);  // 帧 30 ≥ 生效帧 1：采纳；单次最多 +8。
    CHECK(sync.inputLeadFrames() == 17);
    // 新领先量下的生效帧 = max(当前帧 + 1, 估计服务器帧 + 新领先量 - 目标富余) = 9 + 17 - 2 = 24：
    // 途中仍在迟到的旧帧与追帧期间的帧（帧号 < 24）被忽略，避免连续超调。
    sync.onServerFeedback(slackSample(-10, 21), 1400);
    CHECK(sync.inputLeadFrames() == 17);
    sync.onServerFeedback(slackSample(-10, 24), 1500);
    CHECK(sync.inputLeadFrames() == 25);
    // 受上限封顶：回滚窗口 120 与服务器接受上限 90 之内，且不超过配置的 30。
    sync.onServerFeedback(slackSample(-30, 40), 1600);
    sync.onServerFeedback(slackSample(-30, 50), 1700);
    CHECK(sync.inputLeadFrames() == config.maxLeadFrames);
}

TEST_CASE("NetBattleSync shrinks the input lead slowly with hysteresis and an RTT floor")
{
    NetBattleSyncConfig config;
    config.inputDelayFrames = 12;
    const auto setup          = duelSetup(2, kTestSeed);

    // 富余在滞回带内（目标 2 + 余量 2 = 4 以下）：不缩小。
    {
        NetBattleSync sync(0, 2, config);
        sync.start(buildWorld(setup), 1000, 1000);
        CHECK(sync.inputLeadFrames() == 12);
        for (uint64_t f = 1; f <= 200; f += 5)
            sync.onServerFeedback(slackSample(3, f), 1000);
        CHECK(sync.inputLeadFrames() == 12);
    }
    // 窗口内最小富余 = 4：满足滞回，每个窗口（30 帧）只缩小 1 帧。
    {
        NetBattleSync sync(0, 2, config);
        sync.start(buildWorld(setup), 1000, 1000);
        for (uint64_t f = 1; f <= 36; f += 5)  // 恰好一个窗口。
            sync.onServerFeedback(slackSample(4, f), 1000);
        CHECK(sync.inputLeadFrames() == 11);
        for (uint64_t f = 41; f <= 200; f += 5)
            sync.onServerFeedback(slackSample(4, f), 1000);
        CHECK(sync.inputLeadFrames() < 11);
        CHECK(sync.inputLeadFrames() >= 12 - 5);  // 160 帧至多 5 个窗口，每窗口 1 帧。
    }
    // 富余很大时缩得更快（约三分之一的富余），但仍不低于配置下限。
    {
        NetBattleSync slow(0, 2, config);
        NetBattleSync fast(0, 2, config);
        slow.start(buildWorld(setup), 1000, 1000);
        fast.start(buildWorld(setup), 1000, 1000);
        for (uint64_t f = 1; f <= 36; f += 5)
        {
            slow.onServerFeedback(slackSample(4, f), 1000);
            fast.onServerFeedback(slackSample(16, f), 1000);
        }
        CHECK(slow.inputLeadFrames() == 11);
        CHECK(fast.inputLeadFrames() < slow.inputLeadFrames());
        for (uint64_t f = 41; f <= 600; f += 5)
            fast.onServerFeedback(slackSample(100, f), 1000);
        CHECK(fast.inputLeadFrames() == config.minLeadFrames);
    }
    // 窗口内只要反复出现低于滞回线的样本，就不缩小。
    {
        NetBattleSync sync(0, 2, config);
        sync.start(buildWorld(setup), 1000, 1000);
        for (uint64_t f = 1; f <= 400; f += 5)
            sync.onServerFeedback(slackSample(f % 10 == 1 ? 3 : 20, f), 1000);
        CHECK(sync.inputLeadFrames() == 12);
    }
    // RTT 下限：测得 300ms RTT（含抖动约 19 帧）后，不会缩到该帧数以下；无 RTT 时则可缩到最小。
    {
        NetBattleSyncConfig high = config;
        high.inputDelayFrames  = 24;
        NetBattleSync withRtt(0, 2, high);
        NetBattleSync noRtt(0, 2, high);
        withRtt.start(buildWorld(setup), 1000, 1000);
        noRtt.start(buildWorld(setup), 1000, 1000);
        withRtt.onServerFeedback(slackSample(20, 1, 2000), 2300);  // RTT 300ms，偏差 150ms。
        for (uint64_t f = 2; f <= 800; f += 5)
        {
            withRtt.onServerFeedback(slackSample(20, f), 2300);
            noRtt.onServerFeedback(slackSample(20, f), 2300);
        }
        // 300ms 的 RTT 触发 1 帧本地输入延迟 D，领先量只需覆盖其余部分：领先量 + D 恒不低于 RTT 所需帧数。
        CHECK(withRtt.localInputDelayFrames() == 1);
        CHECK(withRtt.inputLeadFrames() + withRtt.localInputDelayFrames() == 19);  // ceil((300 + 2 * 150) / 33)
        CHECK(noRtt.inputLeadFrames() == high.minLeadFrames);

        // 关闭本地输入延迟时领先量自己覆盖整个 RTT。
        NetBattleSyncConfig off = high;
        off.localDelayMode    = LocalDelayMode::Off;
        NetBattleSync noDelay(0, 2, off);
        noDelay.start(buildWorld(setup), 1000, 1000);
        noDelay.onServerFeedback(slackSample(20, 1, 2000), 2300);
        for (uint64_t f = 2; f <= 800; f += 5)
            noDelay.onServerFeedback(slackSample(20, f), 2300);
        CHECK(noDelay.localInputDelayFrames() == 0);
        CHECK(noDelay.inputLeadFrames() == 19);
    }
}

TEST_CASE("NetBattleSync lead changes never skip or rewrite local input frames")
{
    NetBattleSyncConfig config;
    config.inputDelayFrames = 4;
    config.rollbackDepth    = 120;
    NetBattleSync sync(0, 2, config);
    sync.start(buildWorld(duelSetup(2, kTestSeed)), 1000, 1000);

    std::map<uint64_t, std::string> sent;
    uint64_t nextEdge = 0;
    // 与 NetBattleMode::onUpdate 一致的推进循环：只在 当前帧 < 目标帧 时前进一帧，每帧号只生成一次输入。
    auto runClock = [&](uint64_t fromMs, uint64_t toMs) {
        for (uint64_t now = fromMs; now <= toMs; now += 16)
        {
            const uint64_t target = sync.targetFrame(now);
            uint32_t catchUp      = 0;
            while (sync.session().currentFrame() < target && catchUp < 4 && sync.session().admitAdvance())
            {
                const uint64_t frame = sync.session().currentFrame() + 1;
                PlayerInput in;
                in.slot = 0;
                if (frame % 3 == 0)
                    in = atkInput(0);
                sync.submitLocalInput(frame, in);
                REQUIRE(sync.session().tick());
                CHECK(sync.session().currentFrame() == frame);
                std::vector<std::pair<uint64_t, PlayerInput>> pending;
                sync.collectPendingInputs(pending);
                for (const auto& [f, input] : pending)
                {
                    const std::string key = std::to_string(static_cast<uint32_t>(input.pressed));
                    const auto [it, inserted] = sent.emplace(f, key);
                    CHECK((inserted || it->second == key));
                }
                nextEdge = frame;
                ++catchUp;
            }
        }
    };

    runClock(1000, 1000 + 33 * 40);
    const uint64_t frameBefore = sync.session().currentFrame();
    CHECK(frameBefore >= 40);

    // 增大领先量：多追几帧，帧号连续不跳。
    sync.onServerFeedback(slackSample(-6, frameBefore + 1), 2000);
    const uint32_t raised = sync.inputLeadFrames();
    CHECK(raised > 4);
    runClock(2000, 2000 + 33 * 10);
    CHECK(sync.session().currentFrame() >= frameBefore + (raised - 4));

    // 缩小领先量：目标帧回落，客户端等待（不再前进、不重发不同内容），直到目标帧重新追上。
    const uint64_t frameHigh = sync.session().currentFrame();
    for (uint64_t f = frameHigh + 1; f <= frameHigh + 200; f += 5)
        sync.onServerFeedback(slackSample(30, f), 3000);
    CHECK(sync.inputLeadFrames() < raised);
    const uint64_t target = sync.targetFrame(3000 + 33 * 10);
    runClock(3000 + 33 * 10, 3000 + 33 * 10);
    CHECK(sync.session().currentFrame() >= frameHigh);
    CHECK((target > frameHigh || sync.session().currentFrame() == frameHigh));
    (void)nextEdge;
}

TEST_CASE("LockstepAuthority carries a late non-empty input into the next frame")
{
    LockstepAuthority authority(duelSetup(2, kTestSeed));
    for (int i = 0; i < 5; ++i)
        authority.step();  // 已 tick 到帧 5。
    REQUIRE(authority.currentFrame() == 5);

    // 帧 3 的攻击迟到：边沿并入帧 6，方向与按住取帧 6 自身（跑动）。
    CHECK(authority.needsInput(1, 3));
    CHECK(authority.submitInput(1, 3, atkInput(1)));
    CHECK_FALSE(authority.needsInput(1, 3));  // 已收到过，重发被跳过。
    CHECK_FALSE(authority.submitInput(1, 3, atkInput(1)));  // 重复提交被拒绝，不重复顺延。
    CHECK(authority.submitInput(1, 6, runInput(1)));

    const auto& stats = authority.inputStats(1);
    CHECK(stats.lateInputs == 1);
    CHECK(stats.carriedInputs == 1);
    CHECK(stats.droppedInputs == 0);
    CHECK(stats.windowSamples == 2);
    CHECK(stats.windowMinSlack == -3);  // 3 - 5 - 1
    CHECK(stats.windowMinFrame == 3);

    const auto f6 = authority.step();
    REQUIRE(f6.players[1].lateSteps.size() == 1);
    CHECK(f6.players[1].lateSteps[0].pressed == InputKey::Attack);
    CHECK(f6.players[1].lateSteps[0].released == InputKey::Attack);
    CHECK(f6.players[1].pressed == InputKey::None);
    CHECK(f6.players[1].direction == InputDirection::Right);
    // 顺延只发生一次；之后缺失输入保持状态、无边沿。
    const auto f7 = authority.step();
    CHECK(f7.players[1].pressed == InputKey::None);
    CHECK(f7.players[1].lateSteps.empty());
    CHECK(f7.players[1].direction == InputDirection::Right);

    // 槽位 0 完全不受影响。
    CHECK(authority.inputStats(0).lateInputs == 0);
}

TEST_CASE("LockstepAuthority drops stale late input, counts empty late input and tracks slack")
{
    LockstepAuthority authority(duelSetup(2, kTestSeed));
    for (int i = 0; i < 40; ++i)
        authority.step();

    // 迟到 kMaxLateCarryFrames 帧及以上：边沿丢弃。
    CHECK(authority.submitInput(0, 40 - kMaxLateCarryFrames, atkInput(0)));
    CHECK(authority.inputStats(0).droppedInputs == 1);
    CHECK(authority.inputStats(0).carriedInputs == 0);
    // 迟到但仍在上限内：顺延。
    CHECK(authority.submitInput(0, 40 - kMaxLateCarryFrames + 1, atkInput(0)));
    CHECK(authority.inputStats(0).carriedInputs == 1);
    // 无边沿的输入迟到只计数，不算顺延也不算丢弃。
    CHECK(authority.submitInput(0, 39, PlayerInput{}));
    CHECK(authority.inputStats(0).lateInputs == 3);
    CHECK(authority.inputStats(0).droppedInputs == 1);
    CHECK(authority.inputStats(0).carriedInputs == 1);

    // 准时输入：富余 = 帧号 - 已 tick 帧 - 1；窗口记最小值，重置后清零而累计计数保留。
    CHECK(authority.submitInput(1, 41, atkInput(1)));  // 富余 0
    CHECK(authority.submitInput(1, 43, atkInput(1)));  // 富余 2
    CHECK(authority.inputStats(1).windowMinSlack == 0);
    CHECK(authority.inputStats(1).windowMinFrame == 41);
    CHECK(authority.inputStats(1).windowSamples == 2);
    authority.resetSlackWindow(1);
    CHECK(authority.inputStats(1).windowSamples == 0);
    CHECK(authority.inputStats(1).lateInputs == 0);

    // 断线清掉排队输入，并把提交基线重置到已推进帧；之后的新客户端从下一帧接续。
    authority.releaseSlot(0);
    CHECK(authority.needsInput(0, 41));
}

TEST_CASE("LockstepAuthority keeps direction and held keys of a stale input but drops its edges")
{
    LockstepAuthority authority(duelSetup(2, kTestSeed));
    for (int i = 0; i < 40; ++i)
        authority.step();

    // 迟到超过上限的输入：按下/松开边沿丢弃；方向与按住是电平状态，并入下一帧，角色不会永久停在旧状态。
    PlayerInput stale = inputtest::dirInput(0, InputDirection::UpRight);
    stale.held        = InputKey::Hotbar1;
    stale.pressed     = InputKey::Hotbar1 | InputKey::Attack;
    stale.released    = InputKey::Attack;
    CHECK(authority.submitInput(0, 40 - kMaxLateCarryFrames, stale));
    CHECK(authority.inputStats(0).droppedInputs == 1);
    const auto frame = authority.step();
    CHECK(frame.players[0].direction == InputDirection::UpRight);
    CHECK(frame.players[0].held == InputKey::Hotbar1);
    CHECK(frame.players[0].pressed == InputKey::None);
    CHECK(frame.players[0].released == InputKey::None);
}

TEST_CASE("LockstepAuthority rejects inputs that violate the edge invariants")
{
    LockstepAuthority authority(duelSetup(2, kTestSeed));
    PlayerInput pressedNotHeld = inputtest::dirInput(0, InputDirection::Neutral);
    pressedNotHeld.pressed     = InputKey::Attack;
    CHECK_FALSE(authority.submitInput(0, 1, pressedNotHeld));
    PlayerInput releasedButHeld = inputtest::dirInput(0, InputDirection::Neutral);
    releasedButHeld.held        = InputKey::Attack;
    releasedButHeld.released    = InputKey::Attack;
    CHECK_FALSE(authority.submitInput(0, 1, releasedButHeld));
    PlayerInput unknownBit = inputtest::dirInput(0, InputDirection::Neutral);
    unknownBit.held        = static_cast<InputKey>(1u << 30);
    CHECK_FALSE(authority.submitInput(0, 1, unknownBit));
    CHECK(authority.needsInput(0, 1));  // 被拒绝的输入不占用帧号。
}

TEST_CASE("LockstepAuthority preserves late press order, double taps and press-release-press")
{
    const auto setup = duelSetup(2, kTestSeed);
    LockstepAuthority authority(setup);
    for (int i = 0; i < 5; ++i)
        authority.step();
    PlayerInput first = inputtest::tapInput(0, InputKey::Attack, InputDirection::Down);
    PlayerInput middle = inputtest::dirInput(0, InputDirection::Neutral);
    PlayerInput last = inputtest::tapInput(0, InputKey::Attack, InputDirection::Right);
    SUBCASE("two taps") {}
    SUBCASE("press-release-press")
    {
        first.held = InputKey::Attack;
        first.released = InputKey::None;
        middle.released = InputKey::Attack;
        last.held = InputKey::Attack;
        last.released = InputKey::None;
    }
    REQUIRE(authority.submitInput(0, 2, first));
    REQUIRE(authority.submitInput(0, 3, middle));
    REQUIRE(authority.submitInput(0, 4, last));
    const auto frame = authority.step();
    const auto& player = frame.players[0];
    REQUIRE(player.lateSteps.size() == 3);
    CHECK(player.lateSteps[0].direction == InputDirection::Down);
    CHECK(player.lateSteps[1].direction == InputDirection::Neutral);
    CHECK(player.lateSteps[2].direction == InputDirection::Right);
    CHECK(player.held == last.held);
    CHECK(isValidFrameInput(frame));
    FrameInput decoded;
    REQUIRE(decodeFrameInput(encodeFrameInput(frame), decoded));

    World frozen = buildWorld(setup);
    for (uint64_t f = 1; f < frame.frame; ++f)
    {
        FrameInput empty;
        empty.frame = f;
        frozen.tick(empty);
    }
    const auto entity = frozen.ecs().singleton<PlayerSlots>().entities.at(0);
    frozen.tick(decoded);
    const auto& state = frozen.ecs().get<PlayerInputStateComponent>(entity);
    std::vector<ButtonIntent> presses;
    for (const auto& request : frozen.ecs().get<IntentComponent>(entity).buttons)
        if (request.key == InputKey::Attack && request.edge == KeyEdge::Pressed)
            presses.push_back(request);
    REQUIRE(presses.size() == 2);
    CHECK(presses[0].historySerial < presses[1].historySerial);
    CHECK(state.held == last.held);
    for (uint32_t i = 0; i < state.historyCount; ++i)
        CHECK(state.history[i].frame == frame.frame);
    CHECK(authority.step().players[0].lateSteps.empty());
}

TEST_CASE("LockstepAuthority compresses only identical edgeless steps and bounds the carry window")
{
    LockstepAuthority authority(duelSetup(2, kTestSeed));
    for (int i = 0; i < 40; ++i)
        authority.step();
    for (uint64_t frame = 29; frame <= 40; ++frame)
        REQUIRE(authority.submitInput(0, frame, inputtest::tapInput(0, InputKey::Skill)));
    for (uint64_t frame = 38; frame <= 40; ++frame)
        REQUIRE(authority.submitInput(1, frame, inputtest::dirInput(1, InputDirection::Down)));
    const auto frame = authority.step();
    CHECK(frame.players[0].lateSteps.size() == kMaxLateCarryFrames);
    CHECK(frame.players[1].lateSteps.size() == 1);
    CHECK(isValidFrameInput(frame));
}

TEST_CASE("LockstepAuthority rejects client supplied late steps without consuming the source frame")
{
    LockstepAuthority authority(duelSetup(2, kTestSeed));
    PlayerInput input;
    input.lateSteps = {{InputDirection::Down, InputKey::None, InputKey::None}};
    CHECK_FALSE(authority.submitInput(0, 1, input));
    input.lateSteps.resize(kMaxLateCarryFrames + 1);
    CHECK_FALSE(authority.submitInput(0, 1, input));
    input.lateSteps = {{InputDirection::Down, InputKey::Attack, InputKey::None}};
    CHECK_FALSE(authority.submitInput(0, 1, input));
    CHECK(authority.needsInput(0, 1));
}

TEST_CASE("LockstepAuthority rejects non-monotonic submissions without changing authoritative frames")
{
    const auto setup = duelSetup(2, kTestSeed);
    LockstepAuthority authority(setup);
    LockstepAuthority reference(setup);
    authority.step();
    reference.step();
    PlayerInput hold = inputtest::dirInput(0, InputDirection::Right);
    hold.pressed = InputKey::Attack;
    hold.held = InputKey::Attack;
    REQUIRE(authority.submitInput(0, 2, hold));
    REQUIRE(reference.submitInput(0, 2, hold));
    authority.step();
    reference.step();
    const auto hash = authority.world().hash();
    const auto samples = authority.inputStats(0).windowSamples;
    auto release = inputtest::dirInput(0, InputDirection::Left);
    release.released = InputKey::Attack;
    CHECK_FALSE(authority.submitInput(0, 1, release));
    CHECK_FALSE(authority.submitInput(0, 2, release));
    CHECK(authority.world().hash() == hash);
    CHECK(authority.inputStats(0).windowSamples == samples);
    CHECK(authority.inputStats(0).lateInputs == 0);
    CHECK_FALSE(authority.needsInput(0, 1));
    CHECK_FALSE(authority.needsInput(0, 2));
    REQUIRE(authority.submitInput(0, 4, release));
    REQUIRE(reference.submitInput(0, 4, release));
    CHECK_FALSE(authority.submitInput(0, 3, hold));
    for (int i = 0; i < 2; ++i)
    {
        CHECK(encodeFrameInput(authority.step()) == encodeFrameInput(reference.step()));
        CHECK(authority.world().hash() == reference.world().hash());
    }
}

TEST_CASE("LockstepAuthority rejects edges inconsistent with the last accepted submission")
{
    LockstepAuthority authority(duelSetup(2, kTestSeed));
    auto release = inputtest::dirInput(0, InputDirection::Neutral);
    release.released = InputKey::Attack;
    CHECK_FALSE(authority.submitInput(0, 1, release));
    auto press = inputtest::dirInput(0, InputDirection::Neutral);
    press.held = InputKey::Attack;
    press.pressed = InputKey::Attack;
    REQUIRE(authority.submitInput(0, 1, press));
    CHECK_FALSE(authority.submitInput(0, 2, press));
    CHECK(authority.needsInput(0, 2));
    REQUIRE(authority.submitInput(0, 2, release));
    CHECK_FALSE(authority.submitInput(0, 3, release));
    CHECK(authority.needsInput(0, 3));
}

TEST_CASE("LockstepAuthority accepts a mixed-age batch without replaying edges against a missing baseline")
{
    LockstepAuthority authority(duelSetup(2, kTestSeed));
    for (int i = 0; i < 20; ++i)
        authority.step();
    auto press = inputtest::dirInput(0, InputDirection::Right);
    press.held = InputKey::Attack;
    press.pressed = InputKey::Attack;
    REQUIRE(authority.submitInput(0, 7, press));
    auto release = inputtest::dirInput(0, InputDirection::Right);
    release.released = InputKey::Attack;
    REQUIRE(authority.submitInput(0, 10, release));
    CHECK_FALSE(authority.needsInput(0, 10));
    const auto releaseFrame = authority.step();
    CHECK(isValidFrameInput(releaseFrame));
    CHECK(releaseFrame.players[0].lateSteps.empty());
    CHECK(releaseFrame.players[0].held == InputKey::None);
    CHECK(releaseFrame.players[0].direction == InputDirection::Right);
    CHECK(authority.inputStats(0).droppedInputs == 2);
    CHECK(authority.inputStats(0).carriedInputs == 0);
    REQUIRE(authority.submitInput(0, 21, press));
    const auto continued = authority.step();
    REQUIRE(continued.players[0].lateSteps.size() == 1);
    CHECK(continued.players[0].lateSteps[0].pressed == InputKey::Attack);
    CHECK(continued.players[0].held == InputKey::Attack);
}

TEST_CASE("LockstepAuthority retains the client chain outside the receive statistics window")
{
    LockstepAuthority authority(duelSetup(2, kTestSeed));
    for (int i = 0; i < 100; ++i)
        authority.step();
    auto press = inputtest::dirInput(0, InputDirection::Right);
    press.held = InputKey::Attack;
    press.pressed = InputKey::Attack;
    REQUIRE(authority.needsInput(0, 100 - kReceivedWindowFrames));
    REQUIRE(authority.submitInput(0, 100 - kReceivedWindowFrames, press));
    CHECK_FALSE(authority.needsInput(0, 100 - kReceivedWindowFrames));
    CHECK(authority.inputStats(0).windowSamples == 0);
    CHECK(authority.inputStats(0).lateInputs == 0);
    SUBCASE("state is applied")
    {
        const auto frame = authority.step();
        CHECK(frame.players[0].held == InputKey::Attack);
        CHECK(frame.players[0].lateSteps.empty());
    }
    SUBCASE("later release in the same batch is accepted")
    {
        auto release = inputtest::dirInput(0, InputDirection::Left);
        release.released = InputKey::Attack;
        REQUIRE(authority.submitInput(0, 99, release));
        const auto frame = authority.step();
        CHECK(frame.players[0].held == InputKey::None);
        CHECK(frame.players[0].lateSteps.empty());
        CHECK(frame.players[0].direction == InputDirection::Left);
        CHECK(authority.inputStats(0).droppedInputs == 1);
    }
}

TEST_CASE("LockstepAuthority omits late inputs with unchanged direction and no edges")
{
    LockstepAuthority authority(duelSetup(2, kTestSeed));
    for (int i = 0; i < 5; ++i)
        authority.step();
    REQUIRE(authority.submitInput(0, 1, PlayerInput{}));
    REQUIRE(authority.submitInput(0, 2, PlayerInput{}));
    CHECK(authority.step().players[0].lateSteps.empty());
    REQUIRE(authority.submitInput(0, 7, inputtest::dirInput(0, InputDirection::Right)));
    authority.step();
    authority.step();
    REQUIRE(authority.submitInput(0, 8, inputtest::dirInput(0, InputDirection::Right)));
    CHECK(authority.step().players[0].lateSteps.empty());
}

TEST_CASE("LockstepAuthority releaseSlot resets a future submission watermark")
{
    LockstepAuthority authority(duelSetup(2, kTestSeed));
    REQUIRE(authority.submitInput(0, 20, inputtest::tapInput(0, InputKey::Attack)));
    authority.releaseSlot(0);
    CHECK(authority.needsInput(0, 1));
    authority.step();
    REQUIRE(authority.submitInput(0, 2, inputtest::tapInput(0, InputKey::Attack)));
    CHECK(authority.step().players[0].pressed == InputKey::Attack);
}

TEST_CASE("LockstepAuthority recognises a command delivered entirely late")
{
    auto setup = duelSetup(2, kTestSeed);
    setup.pvp = false;
    setup.players[0].professionId = static_cast<conf::ProfessionId>(11);
    LockstepAuthority authority(setup);
    for (int i = 0; i < 5; ++i)
        authority.step();
    REQUIRE(authority.submitInput(0, 1, inputtest::dirInput(0, InputDirection::Left)));
    REQUIRE(authority.submitInput(0, 2, inputtest::dirInput(0, InputDirection::Down)));
    REQUIRE(authority.submitInput(0, 3, inputtest::dirInput(0, InputDirection::Right)));
    REQUIRE(authority.submitInput(0, 4, inputtest::tapInput(0, InputKey::Skill, InputDirection::Right)));
    const auto frame = authority.step();
    REQUIRE(frame.players[0].lateSteps.size() == 4);
    const auto& ecs = authority.world().ecs();
    const auto entity = ecs.singleton<PlayerSlots>().entities.at(0);
    const auto& cast = ecs.get<SkillCastComponent>(entity);
    REQUIRE(cast.skill != kNoSkill);
    CHECK(ecs.get<SkillBookComponent>(entity).skills[cast.skill].leafId == mugen::conf::SkillLeafId{11012});
}

TEST_CASE("NetBattleSync reconnect drops pending inputs and resamples physically held keys")
{
    const auto setup = duelSetup(2, kTestSeed);
    LockstepAuthority authority(setup);
    NetBattleSync local(0, 2, {});
    NetBattleSync peer(1, 2, {});
    local.start(buildWorld(setup), 1000, 1000);
    peer.start(buildWorld(setup), 1000, 1000);
    InputSampler sampler;
    sampler.setDirectionKey(DirectionKey::Right, true);
    sampler.setKey(InputKey::Attack, true);
    const auto hold = sampler.sample(0);
    REQUIRE(authority.submitInput(0, 1, hold));
    authority.step();
    local.submitLocalInput(20, hold);
    authority.releaseSlot(0);
    authority.step();
    ByteBuffer snapshot;
    authority.world().serialize(snapshot);
    snapshot.resetPosition();
    REQUIRE(local.resync(2, snapshot, sampler));
    InputSampler peerSampler;
    snapshot.resetPosition();
    REQUIRE(peer.resync(2, snapshot, peerSampler));
    std::vector<std::pair<uint64_t, PlayerInput>> pending;
    local.collectPendingInputs(pending);
    CHECK(pending.empty());
    CHECK(local.scheduledThroughFrame() == 2);
    const auto resumed = sampler.sample(0);
    CHECK(resumed.direction == InputDirection::Right);
    CHECK(resumed.pressed == InputKey::Attack);
    REQUIRE(authority.submitInput(0, 3, resumed));
    local.submitLocalInput(3, resumed);
    const auto frame = authority.step();
    for (const auto& player : frame.players)
    {
        local.confirmInput(3, player.slot, player);
        peer.confirmInput(3, player.slot, player);
    }
    REQUIRE(local.session().advanceTo(3));
    REQUIRE(peer.session().advanceTo(3));
    CHECK(local.session().hash() == authority.world().hash());
    CHECK(peer.session().hash() == authority.world().hash());
    const auto entity = local.session().world().ecs().singleton<PlayerSlots>().entities.at(0);
    const auto& state = local.session().world().ecs().get<PlayerInputStateComponent>(entity);
    CHECK(state.direction == InputDirection::Right);
    CHECK(state.held == InputKey::Attack);
    CHECK(state.history[state.historyHead - 1].key == InputKey::Attack);
    CHECK(state.history[state.historyHead - 1].frame == 3);
}

TEST_CASE("NetBattleSync calibrates the lead from the first RTT sample and gates local input until then")
{
    NetBattleSyncConfig config;
    config.inputDelayFrames = 4;
    NetBattleSync sync(0, 2, config);
    sync.start(buildWorld(duelSetup(2, kTestSeed)), 1000, 1000);

    // 校准前不采样本地输入；超时后放行。
    CHECK_FALSE(sync.inputReady(1000, 5));
    CHECK_FALSE(sync.inputReady(1000 + config.calibrationTimeoutMs - 1, 5));
    CHECK(sync.inputReady(1000 + config.calibrationTimeoutMs, 5));

    // 首个 RTT 样本 400ms：领先量直接抬到覆盖 RTT（含四分之一余量与目标富余），而不是等迟到反馈逐轮补。
    sync.onServerFeedback(slackSample(5, 1, /*echo*/ 2000), 2400);
    CHECK(sync.rttMs() == 400);
    CHECK(sync.inputLeadFrames() >= (400 + 100) / 33);
    // 追帧中的帧（早已落后于估计服务器帧 + 领先量）不采样输入；追到位的帧才放行。
    const uint64_t serverFrame = sync.estimatedServerFrame(2400);
    CHECK_FALSE(sync.inputReady(2400, serverFrame + 1));
    CHECK(sync.inputReady(2400, serverFrame + sync.inputLeadFrames()));
}

TEST_CASE("PoseTrack turns a rollback position rewrite into a decaying offset instead of a snap")
{
    mugen::PoseTrack track;
    track.sample(10, {100.0f, 0.0f, 50.0f});
    track.sample(11, {110.0f, 0.0f, 50.0f});
    const float before = track.display(1.0f).x;
    CHECK(before == doctest::Approx(110.0f));
    // alpha 0 时调试框要退回上一逻辑帧，半程时偏移是步长的一半。
    CHECK(track.displayOffset(0.0f).x == doctest::Approx(-10.0f));
    CHECK(track.displayOffset(0.5f).x == doctest::Approx(-5.0f));
    CHECK(track.displayOffset(1.0f).x == doctest::Approx(0.0f));

    // 回滚把当前帧位置往回改写 40 单位：显示位置在应用纠正的那一刻不变。
    track.applyCorrection({-40.0f, 0.0f, 0.0f});
    CHECK(track.display(1.0f).x == doctest::Approx(before));
    CHECK(track.offsetLength() == doctest::Approx(40.0f));

    // 之后随渲染时间平滑衰减到模拟位置，不会反向跳。
    float last = track.display(1.0f).x;
    for (int i = 0; i < 60; ++i)
    {
        track.advance(1.0f / 60.0f);
        const float now = track.display(1.0f).x;
        CHECK(now <= last + 0.001f);
        last = now;
    }
    CHECK(last == doctest::Approx(70.0f).epsilon(0.02));

    // 跳帧过大（重同步）直接吸附并清掉偏移；追帧几帧仍平滑；回退帧号同样吸附。
    track.applyCorrection({-30.0f, 0.0f, 0.0f});
    track.sample(11 + mugen::PoseTrack::kMaxInterpolatedGap + 5, {500.0f, 0.0f, 50.0f});
    CHECK(track.offsetLength() == 0.0f);
    CHECK(track.display(0.0f).x == doctest::Approx(500.0f));

    // tick 进度从 tick 起算且停在 1。
    mugen::TickAlpha alpha;
    alpha.onRenderFrame(0.016f, true);
    CHECK(alpha.alpha(0.033f) == 0.0f);
    alpha.onRenderFrame(0.016f, false);
    CHECK(alpha.alpha(0.033f) == doctest::Approx(0.016f / 0.033f));
    for (int i = 0; i < 10; ++i)
        alpha.onRenderFrame(0.016f, false);
    CHECK(alpha.alpha(0.033f) == 1.0f);
}

TEST_CASE("PoseTrack remote profile glides large corrections and always decays to zero")
{
    using mugen::CorrectionProfile;
    using mugen::PoseTrack;

    // 本地档：超过 kMaxCorrection 的纠正直接吸附（偏移清零）；远端档同样大小仍然滑行。
    {
        PoseTrack local;
        local.sample(10, {100.0f, 0.0f, 0.0f});
        local.sample(11, {110.0f, 0.0f, 0.0f});
        local.applyCorrection({-450.0f, 0.0f, 0.0f});
        CHECK(local.offsetLength() == 0.0f);

        PoseTrack remote;
        remote.setProfile(CorrectionProfile::Remote);
        remote.sample(10, {100.0f, 0.0f, 0.0f});
        remote.sample(11, {110.0f, 0.0f, 0.0f});
        const float before = remote.display(1.0f).x;
        remote.applyCorrection({-450.0f, 0.0f, 0.0f});
        CHECK(remote.offsetLength() == doctest::Approx(450.0f));
        CHECK(remote.display(1.0f).x == doctest::Approx(before));  // 应用纠正的那一刻显示位置不变。
    }
    // 远端档的吸附阈值：900 以内滑行，超过才吸附。
    {
        PoseTrack remote;
        remote.setProfile(CorrectionProfile::Remote);
        remote.sample(10, {0.0f, 0.0f, 0.0f});
        remote.sample(11, {10.0f, 0.0f, 0.0f});
        remote.applyCorrection({-PoseTrack::kRemoteMaxCorrection + 1.0f, 0.0f, 0.0f});
        CHECK(remote.offsetLength() > 0.0f);
        remote.applyCorrection({-5.0f, 0.0f, 0.0f});
        CHECK(remote.offsetLength() == 0.0f);
    }
    // 时间常数随偏移增大：偏移大时更长，偏移衰减后回落到最小值。
    {
        PoseTrack small;
        PoseTrack large;
        small.setProfile(CorrectionProfile::Remote);
        large.setProfile(CorrectionProfile::Remote);
        small.sample(1, {0.0f, 0.0f, 0.0f});
        large.sample(1, {0.0f, 0.0f, 0.0f});
        small.applyCorrection({-20.0f, 0.0f, 0.0f});
        large.applyCorrection({-400.0f, 0.0f, 0.0f});
        CHECK(small.correctionTauSec() < large.correctionTauSec());
        CHECK(large.correctionTauSec() <= PoseTrack::kRemoteCorrectionTauMaxSec + 1e-6f);
        CHECK(small.correctionTauSec() >= PoseTrack::kRemoteCorrectionTauMinSec - 1e-6f);
        // 远端 400 单位的纠正比本地档同量级的 0.1s 常数慢得多：0.1s 后本地档只剩约 37%，远端档剩得更多。
        PoseTrack localSmall;
        localSmall.sample(1, {0.0f, 0.0f, 0.0f});
        localSmall.applyCorrection({-300.0f, 0.0f, 0.0f});
        PoseTrack remote300;
        remote300.setProfile(CorrectionProfile::Remote);
        remote300.sample(1, {0.0f, 0.0f, 0.0f});
        remote300.applyCorrection({-300.0f, 0.0f, 0.0f});
        for (int i = 0; i < 6; ++i)
        {
            localSmall.advance(1.0f / 60.0f);
            remote300.advance(1.0f / 60.0f);
        }
        CHECK(remote300.offsetLength() > localSmall.offsetLength());
    }
    // 偏移单调衰减且最终严格归零（远端静止时不留下漂移）。
    {
        PoseTrack remote;
        remote.setProfile(CorrectionProfile::Remote);
        remote.sample(1, {50.0f, 0.0f, 20.0f});
        remote.applyCorrection({-380.0f, 0.0f, 15.0f});
        float last = remote.offsetLength();
        int frames = 0;
        while (remote.offsetLength() > 0.0f && frames < 3000)
        {
            remote.advance(1.0f / 60.0f);
            CHECK(remote.offsetLength() <= last + 1e-4f);
            last = remote.offsetLength();
            ++frames;
        }
        CHECK(remote.offsetLength() == 0.0f);
        CHECK(frames < 600);  // 10 秒内必然归零（实际约 2 秒）。
        CHECK(remote.display(1.0f).x == doctest::Approx(50.0f - 380.0f));
    }
    // 重同步（跳帧 / 帧号回退）在远端档同样直接吸附并清掉偏移。
    {
        PoseTrack remote;
        remote.setProfile(CorrectionProfile::Remote);
        remote.sample(20, {0.0f, 0.0f, 0.0f});
        remote.sample(21, {5.0f, 0.0f, 0.0f});
        remote.applyCorrection({-200.0f, 0.0f, 0.0f});
        remote.sample(15, {0.0f, 0.0f, 0.0f});
        CHECK(remote.offsetLength() == 0.0f);
    }
}

namespace
{
// 一条不含 RTT 的空反馈（仅用于驱动本地输入延迟的调整）。
ServerInputFeedback emptyFeedback()
{
    return {};
}

// 喂入一个 RTT 样本：回显时间 = now - rtt。
void feedRtt(NetBattleSync& sync, uint64_t now, int64_t rtt, uint64_t slackFrame = 1)
{
    sync.onServerFeedback(slackSample(30, slackFrame, now - static_cast<uint64_t>(rtt)), now);
}
}  // namespace

TEST_CASE("NetBattleSync local input delay: threshold, ramp, cap")
{
    const auto setup = duelSetup(2, kTestSeed);

    // 不超过阈值（250ms）为 0；超过 1ms 即 1 帧。
    {
        NetBattleSync sync(0, 2, {});
        sync.start(buildWorld(setup), 1000, 1000);
        feedRtt(sync, 5000, 250);
        CHECK(sync.localInputDelayFrames() == 0);
    }
    {
        NetBattleSync sync(0, 2, {});
        sync.start(buildWorld(setup), 1000, 1000);
        feedRtt(sync, 5000, 251);
        CHECK(sync.localInputDelayFrames() == 1);
    }
    // 400ms：目标 ceil((400 - 250) / 2 / 33) = 3，每 100ms 升 1 帧（升得快、一次只升 1 帧）。
    {
        NetBattleSync sync(0, 2, {});
        sync.start(buildWorld(setup), 1000, 1000);
        feedRtt(sync, 5000, 400);
        CHECK(sync.localInputDelayFrames() == 1);
        feedRtt(sync, 5050, 400);
        CHECK(sync.localInputDelayFrames() == 1);  // 间隔不足。
        feedRtt(sync, 5100, 400);
        CHECK(sync.localInputDelayFrames() == 2);
        feedRtt(sync, 5200, 400);
        CHECK(sync.localInputDelayFrames() == 3);
        feedRtt(sync, 5300, 400);
        feedRtt(sync, 5400, 400);
        CHECK(sync.localInputDelayFrames() == 3);
        // 领先量 + D 守恒：首个样本把领先量抬到覆盖 RTT，之后 D 每升 1 帧领先量降 1 帧。
        CHECK(sync.inputLeadFrames() + sync.localInputDelayFrames() == (400 + 100 + 32) / 33 + 2);
    }
    // 极高 RTT 受上限封顶。
    {
        NetBattleSyncConfig config;
        NetBattleSync sync(0, 2, config);
        sync.start(buildWorld(setup), 1000, 1000);
        for (uint64_t i = 0; i < 20; ++i)
            feedRtt(sync, 5000 + i * 100, 1500, 1 + i);
        CHECK(sync.localInputDelayFrames() == config.localDelayMaxFrames);
    }
}

TEST_CASE("NetBattleSync local input delay lowers slowly with hysteresis, one frame at a time")
{
    const auto setup = duelSetup(2, kTestSeed);
    NetBattleSyncConfig config;

    // RTT 在阈值之下 30ms 的滞回带内：不降。
    {
        NetBattleSync sync(0, 2, config);
        sync.start(buildWorld(setup), 1000, 1000);
        feedRtt(sync, 5000, 270);
        CHECK(sync.localInputDelayFrames() == 1);
        uint64_t now = 5000;
        for (int i = 0; i < 400; ++i)
        {
            now += 33;
            feedRtt(sync, now, 245, 2 + i);  // 平滑 RTT 收敛到 245：低于阈值，但 245 + 30 仍高于阈值。
        }
        CHECK(sync.localInputDelayFrames() == 1);
        // RTT 真正下降到滞回带之外，持续 2 秒后才降到 0。
        const uint64_t lowStart = now;
        uint64_t loweredAt      = 0;
        for (int i = 0; i < 600 && loweredAt == 0; ++i)
        {
            now += 33;
            feedRtt(sync, now, 150, 1000 + i);
            if (sync.localInputDelayFrames() == 0)
                loweredAt = now;
        }
        CHECK(loweredAt != 0);
        CHECK(loweredAt - lowStart >= static_cast<uint64_t>(config.localDelayLowerHoldMs));
    }
    // 从 D = 3 逐帧下降：任意相邻两次反馈之间 D 至多变化 1，每次下降间隔不小于保持时长，最终稳定在 1。
    {
        NetBattleSync sync(0, 2, config);
        sync.start(buildWorld(setup), 1000, 1000);
        uint64_t now = 5000;
        for (int i = 0; i < 10; ++i)
        {
            feedRtt(sync, now, 400, 1 + i);
            now += 100;
        }
        CHECK(sync.localInputDelayFrames() == 3);
        uint32_t last        = 3;
        uint64_t lastDropAt  = 0;
        for (int i = 0; i < 1000; ++i)
        {
            now += 33;
            feedRtt(sync, now, 270, 100 + i);
            const uint32_t d = sync.localInputDelayFrames();
            CHECK(d <= last);
            CHECK(last - d <= 1);
            if (d < last && lastDropAt != 0)
                CHECK(now - lastDropAt >= static_cast<uint64_t>(config.localDelayLowerHoldMs));
            if (d < last)
                lastDropAt = now;
            last = d;
        }
        CHECK(last == 1);
    }
    // 强制 / 关闭模式：D 逐帧趋近目标。
    {
        NetBattleSync sync(0, 2, config);
        sync.start(buildWorld(setup), 1000, 1000);
        sync.setLocalDelayMode(LocalDelayMode::Forced, 4);
        uint64_t now = 2000;
        uint32_t last = 0;
        for (int i = 0; i < 12; ++i)
        {
            sync.onServerFeedback(emptyFeedback(), now);
            CHECK(sync.localInputDelayFrames() - last <= 1);
            last = sync.localInputDelayFrames();
            now += 100;
        }
        CHECK(sync.localInputDelayFrames() == 4);
        sync.setLocalDelayMode(LocalDelayMode::Off, 0);
        for (int i = 0; i < 12; ++i)
        {
            sync.onServerFeedback(emptyFeedback(), now);
            now += 100;
        }
        CHECK(sync.localInputDelayFrames() == 0);
    }
}

TEST_CASE("NetBattleSync local input delay never drops, duplicates or rewrites a local input frame")
{
    NetBattleSyncConfig config;
    config.rollbackDepth = 120;
    NetBattleSync sync(0, 2, config);
    sync.start(buildWorld(duelSetup(2, kTestSeed)), 1000, 1000);
    // 100ms RTT 校准后放行输入采样，D 由强制模式脚本驱动。
    sync.onServerFeedback(slackSample(20, 1, 1900), 2000);
    REQUIRE(sync.rttMs() == 100);

    // 与 NetBattleMode::onUpdate 一致的推进循环：每个采样都带点按边沿与轮换方向作为标记，
    // 被采样的标记必须按顺序在发出的输入里恰好出现一次；未采样的帧是无边沿的“状态不变”。
    std::map<uint64_t, PlayerInput> sent;
    std::vector<InputDirection> sampledIds;
    int32_t nextId     = 1;
    uint32_t skipTicks = 0;
    std::vector<uint32_t> delayTrace;
    uint32_t lastDelay = sync.localInputDelayFrames();
    auto drain = [&]() {
        std::vector<std::pair<uint64_t, PlayerInput>> pending;
        sync.collectPendingInputs(pending);
        for (const auto& [f, input] : pending)
        {
            const auto [it, inserted] = sent.emplace(f, input);
            if (!inserted)
            {
                // 冗余重发必须与首次发出逐字段一致。
                CHECK(it->second.direction == input.direction);
                CHECK(it->second.held == input.held);
                CHECK(it->second.pressed == input.pressed);
                CHECK(it->second.released == input.released);
            }
        }
    };
    uint64_t nextFeedbackAt = 0;
    auto runClock = [&](uint64_t fromMs, uint64_t toMs) {
        for (uint64_t now = fromMs; now <= toMs; now += 16)
        {
            if (now >= nextFeedbackAt)
            {
                nextFeedbackAt = now + 96;
                sync.onServerFeedback(emptyFeedback(), now);
                if (sync.localInputDelayFrames() != lastDelay)
                {
                    CHECK((sync.localInputDelayFrames() > lastDelay ? sync.localInputDelayFrames() - lastDelay
                                                                    : lastDelay - sync.localInputDelayFrames()) == 1);
                    lastDelay = sync.localInputDelayFrames();
                    delayTrace.push_back(lastDelay);
                }
            }
            const uint64_t target = sync.targetFrame(now);
            uint32_t catchUp      = 0;
            while (sync.session().currentFrame() < target && catchUp < 4 && sync.session().admitAdvance())
            {
                const uint64_t frame = sync.session().currentFrame() + 1;
                std::optional<PlayerInput> in;
                if (sync.inputReady(now, frame))
                {
                    const auto direction = static_cast<InputDirection>(1 + nextId % 8);
                    in                   = inputtest::tapInput(0, InputKey::Attack, direction);
                    sampledIds.push_back(direction);
                    ++nextId;
                }
                else
                    ++skipTicks;
                sync.submitLocalInput(frame, in);
                REQUIRE(sync.session().tick());
                drain();
                ++catchUp;
            }
        }
    };

    // 强制 D：0 -> 3（缓冲）-> 1（缩短，帧间不重不丢）-> 4 -> 0。
    uint64_t t = 2000;
    runClock(t, t + 800);
    sync.setLocalDelayMode(LocalDelayMode::Forced, 3);
    t += 800;
    runClock(t, t + 1500);
    CHECK(sync.localInputDelayFrames() == 3);
    sync.setLocalDelayMode(LocalDelayMode::Forced, 1);
    t += 1500;
    runClock(t, t + 1500);
    CHECK(sync.localInputDelayFrames() == 1);
    sync.setLocalDelayMode(LocalDelayMode::Forced, 4);
    t += 1500;
    runClock(t, t + 1500);
    CHECK(sync.localInputDelayFrames() == 4);
    sync.setLocalDelayMode(LocalDelayMode::Off, 0);
    t += 1500;
    runClock(t, t + 1500);
    CHECK(sync.localInputDelayFrames() == 0);
    CHECK(skipTicks > 0);  // D 减小时确实跳过了采样（而不是改写已安排的帧）。

    // D 的轨迹按 1 帧逐步变化。
    const std::vector<uint32_t> expectedTrace = {1, 2, 3, 2, 1, 2, 3, 4, 3, 2, 1, 0};
    CHECK(delayTrace == expectedTrace);

    // 发出的输入帧号连续无空洞，每个采样编号恰好出现一次，且按帧序递增。
    const uint64_t scheduled = sync.scheduledThroughFrame();
    REQUIRE(scheduled > 100);
    for (uint64_t f = 1; f <= scheduled; ++f)
        CHECK(sent.contains(f));
    std::vector<InputDirection> seen;
    for (const auto& [f, input] : sent)
        if (input.pressed != InputKey::None)
            seen.push_back(input.direction);
    CHECK(seen == sampledIds);

    // 本地英雄不被错误预测：服务器按发出的输入确认后，本地槽位没有任何错误预测与回滚。
    const uint64_t current = sync.session().currentFrame();
    for (uint64_t f = 1; f <= current; ++f)
    {
        sync.confirmInput(f, 0, sent.at(f));
        sync.confirmInput(f, 1, PlayerInput{});
    }
    sync.flushRollback();
    CHECK(sync.session().stats().localMispredictions == 0);
    // 远端槽位这里确认的恰好是空输入，没有任何改写。
    CHECK(sync.session().stats().rollbacks == 0);
}

TEST_CASE("NetBattleSync schedule extraction preserves bytes gaps retention and resets")
{
    const auto setup = duelSetup(2, kTestSeed);
    NetBattleSyncConfig config;
    config.redundantInputFrames = 2;
    NetBattleSync sync(1, 2, config);
    sync.start(buildWorld(setup), 1000, 1000);

    // 比较完整编码及顺序，哨兵保证收集只追加输出。
    const auto checkPending = [&](const std::vector<std::pair<uint64_t, PlayerInput>>& expected) {
        std::vector<std::pair<uint64_t, PlayerInput>> actual{{999, PlayerInput{}}};
        sync.collectPendingInputs(actual);
        REQUIRE(actual.size() == expected.size() + 1);
        CHECK(actual.front().first == 999);
        CHECK(encodePlayerInput(actual.front().second) == encodePlayerInput(PlayerInput{}));
        for (size_t i = 0; i < expected.size(); ++i)
        {
            CHECK(actual[i + 1].first == expected[i].first);
            CHECK(encodePlayerInput(actual[i + 1].second) == encodePlayerInput(expected[i].second));
        }
    };
    PlayerInput rich;
    rich.slot = 99;  // 安排时必须覆盖调用方槽位。
    rich.direction = InputDirection::Right;
    rich.held = InputKey::Attack;
    rich.pressed = InputKey::Attack;
    rich.lateSteps.push_back({InputDirection::Left, InputKey::Jump, InputKey::None});
    rich.lateSteps.push_back({InputDirection::Right, InputKey::None, InputKey::Jump});
    sync.submitLocalInput(1, rich);
    rich.slot = 1;
    checkPending({{1, rich}});
    PlayerInput levels;
    levels.slot = 1;
    levels.direction = InputDirection::Right;
    levels.held = InputKey::Attack;
    sync.setLocalDelayMode(LocalDelayMode::Forced, 2);
    sync.onServerFeedback(ServerInputFeedback{}, 2000);
    sync.onServerFeedback(ServerInputFeedback{}, 2100);
    REQUIRE(sync.localInputDelayFrames() == 2);
    sync.submitLocalInput(2, std::nullopt);
    CHECK(sync.scheduledThroughFrame() == 4);
    checkPending({{1, rich}, {2, levels}, {3, levels}, {4, levels}});
    sync.submitLocalInput(2, PlayerInput{});
    checkPending({{1, rich}, {2, levels}, {3, levels}, {4, levels}});
    sync.resetClock(5000, 2200);
    CHECK(sync.scheduledThroughFrame() == 4);
    checkPending({{1, rich}, {2, levels}, {3, levels}, {4, levels}});

    sync.setLocalDelayMode(LocalDelayMode::Forced, 1);
    sync.onServerFeedback(ServerInputFeedback{}, 2300);
    REQUIRE(sync.localInputDelayFrames() == 1);
    CHECK_FALSE(sync.inputReady(2300, 3));
    sync.submitLocalInput(3, PlayerInput{});
    checkPending({{1, rich}, {2, levels}, {3, levels}, {4, levels}});
    PlayerInput neutral;
    neutral.slot = 1;
    sync.submitLocalInput(4, PlayerInput{});
    checkPending({{3, levels}, {4, levels}, {5, neutral}});
    sync.submitLocalInput(5, std::nullopt);
    checkPending({{4, levels}, {5, neutral}, {6, neutral}});
    // 当前世界尚未推进，未来输入仍按数量保留；确认边界包含等号。
    CHECK(sync.session().currentFrame() == 0);
    for (uint64_t frame = 1; frame <= 4; ++frame)
    {
        sync.confirmInput(frame, 0, PlayerInput{});
        sync.confirmInput(frame, 1, frame == 1 ? rich : levels);
    }
    REQUIRE(sync.session().confirmedFrame() == 4);
    checkPending({{5, neutral}, {6, neutral}});
    REQUIRE(sync.session().advanceTo(6));
    // 世界字节同时约束会话收到的安排，避免仅检验重发历史。
    const auto checkWorld = [&](const World& expected) {
        ByteBuffer actualBytes;
        ByteBuffer expectedBytes;
        sync.session().world().serialize(actualBytes);
        expected.serialize(expectedBytes);
        CHECK(std::string(reinterpret_cast<const char*>(actualBytes.data()), actualBytes.len()) ==
              std::string(reinterpret_cast<const char*>(expectedBytes.data()), expectedBytes.len()));
    };
    World reference = buildWorld(setup);
    for (uint64_t f = 1; f <= 6; ++f)
    {
        FrameInput input;
        input.frame = f;
        PlayerInput remote;
        remote.slot = 0;
        input.players = {remote, f == 1 ? rich : f <= 4 ? levels : neutral};
        reference.tick(input);
    }
    checkWorld(reference);

    InputSampler sampler;
    sampler.setKey(InputKey::Attack, true);
    ByteBuffer invalid;
    const auto lead = sync.inputLeadFrames();
    const auto clock = sync.clockOffsetMs();
    CHECK_FALSE(sync.resync(1, invalid, sampler));
    CHECK(sync.scheduledThroughFrame() == 6);
    checkPending({{5, neutral}, {6, neutral}});
    PlayerInput physical;
    physical.slot = 1;
    physical.held = InputKey::Attack;
    physical.pressed = InputKey::Attack;
    CHECK(encodePlayerInput(sampler.sample(1)) == encodePlayerInput(physical));

    World restored = buildWorld(setup);
    PlayerInput baseline;
    baseline.slot = 1;
    baseline.direction = InputDirection::Left;
    baseline.held = InputKey::Jump;
    baseline.pressed = InputKey::Jump;
    FrameInput frame;
    frame.frame = 1;
    frame.players.push_back(baseline);
    restored.tick(frame);
    ByteBuffer snapshot;
    restored.serialize(snapshot);
    snapshot.resetPosition();
    REQUIRE(sync.resync(1, snapshot, sampler));
    checkWorld(restored);
    CHECK(sync.scheduledThroughFrame() == 1);
    CHECK(sync.localInputDelayFrames() == 1);
    CHECK(sync.inputLeadFrames() == lead);
    CHECK(sync.clockOffsetMs() == clock);
    checkPending({});
    physical.released = InputKey::Jump;
    CHECK(encodePlayerInput(sampler.sample(1)) == encodePlayerInput(physical));
    baseline.pressed = InputKey::None;
    sync.submitLocalInput(3, std::nullopt);
    CHECK(sync.scheduledThroughFrame() == 4);
    checkPending({{2, baseline}, {3, baseline}, {4, baseline}});
    REQUIRE(sync.session().advanceTo(4));
    for (uint64_t f = 2; f <= 4; ++f)
    {
        FrameInput input;
        input.frame = f;
        PlayerInput remote;
        remote.slot = 0;
        input.players = {remote, baseline};
        restored.tick(input);
    }
    checkWorld(restored);
    sync.start(buildWorld(setup), 6000, 3000);
    CHECK(sync.scheduledThroughFrame() == 0);
    CHECK(sync.localInputDelayFrames() == 0);
    checkPending({});
    sync.submitLocalInput(1, std::nullopt);
    checkPending({{1, neutral}});
}

TEST_CASE("NetBattleSync local input delay keeps lead plus delay and gates one tick when it shrinks")
{
    NetBattleSyncConfig config;
    NetBattleSync sync(0, 2, config);
    sync.start(buildWorld(duelSetup(2, kTestSeed)), 1000, 1000);
    sync.onServerFeedback(slackSample(20, 1, 1840), 2000);  // RTT 160。
    REQUIRE(sync.rttMs() == 160);
    const uint32_t leadBase = sync.inputLeadFrames();

    sync.setLocalDelayMode(LocalDelayMode::Forced, 3);
    uint64_t now = 2000;
    for (int i = 0; i < 4; ++i)
    {
        sync.onServerFeedback(emptyFeedback(), now);
        now += 100;
    }
    CHECK(sync.localInputDelayFrames() == 3);
    CHECK(sync.inputLeadFrames() + 3 == leadBase);

    // 推进到稳态（按真实循环：放行才采样，每帧提交一次），时钟停在估计服务器帧 60 附近。
    now = 1000 + 33 * 60;
    while (sync.session().currentFrame() < sync.targetFrame(now))
    {
        const uint64_t f = sync.session().currentFrame() + 1;
        PlayerInput in;
        in.slot = 0;
        if (sync.inputReady(now, f))
            in = atkInput(0);
        sync.submitLocalInput(f, in);
        REQUIRE(sync.session().tick());
    }
    const uint64_t frame = sync.session().currentFrame() + 1;
    // 稳态：输入帧领先推进帧恰好 D。
    CHECK(sync.scheduledThroughFrame() == sync.session().currentFrame() + 3);
    CHECK(sync.inputReady(now, frame));

    // D 从 3 降到 2（领先量同时 +1）：本帧的生效帧 frame + 2 已被占用，不放行也不改写；下一帧恢复放行。
    sync.setLocalDelayMode(LocalDelayMode::Forced, 2);
    sync.onServerFeedback(emptyFeedback(), now + 200);
    CHECK(sync.localInputDelayFrames() == 2);
    CHECK(sync.inputLeadFrames() + 2 == leadBase);
    CHECK_FALSE(sync.inputReady(now, frame));
    sync.submitLocalInput(frame, PlayerInput{});
    CHECK(sync.scheduledThroughFrame() == frame + 2);  // 没有新安排，也没有改写。
    CHECK(sync.inputReady(now, frame + 1));
}
