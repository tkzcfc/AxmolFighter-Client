#include "InputTestSupport.h"
#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/rollback/RollbackSession.h"
#include "mugen/sim/view/WorldView.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <cstdint>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::sim::rollback;

TEST_CASE("Rollback prediction preserves direction and held state without repeating a press")
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.seed = 31;
    setup.mode = WorldMode::Battle;
    setup.roomId = 30002;
    setup.aiEnabled = false;
    for (uint32_t slot = 0; slot < 2; ++slot)
    {
        auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
        player.slot = slot;
        player.camp = slot == 0 ? 2 : 8;
        setup.players.push_back(player);
    }
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    const auto remote = world.ecs().singleton<PlayerSlots>().entities.at(1);
    world.ecs().get<PauseComponent>(remote).freezeMs = Fixed::fromInt(1000000);
    RollbackSession session(0, 2);
    session.setWorld(std::move(world));
    PlayerInput press = inputtest::dirInput(1, InputDirection::Left);
    press.held = InputKey::Attack;
    press.pressed = InputKey::Attack;
    session.addConfirmedInput(1, 1, press);
    REQUIRE(session.advanceTo(4));
    const auto& ecs = session.world().ecs();
    const auto& state = ecs.get<PlayerInputStateComponent>(remote);
    CHECK(state.direction == InputDirection::Left);
    CHECK(state.held == InputKey::Attack);
    CHECK(state.historyCount == 2);
    const auto& control = ecs.get<PlayerControlComponent>(remote);
    CHECK(control.pending.key == InputKey::Attack);
    CHECK(control.pending.edge == KeyEdge::Pressed);
    CHECK(control.pendingReleases == InputKey::None);
    CHECK(control.requests.empty());
}

namespace
{
constexpr int32_t kDuelRoom  = 30002;  // 纯 PvP 竞技场，无怪物、无警告，不产生系统命令。
constexpr uint64_t kTestSeed = 12345;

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

// 生成确定性、随机但可复现的逐帧逐槽位输入脚本。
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

// 建立含 playerCount 个互相敌对玩家并进入房间的战斗世界。
World buildDuelWorld(int32_t roomId, uint64_t seed, int playerCount)
{
    loadAssets();
    WorldSetup setup;
    setup.seed      = seed;
    setup.mode      = WorldMode::Battle;
    setup.roomId    = roomId;
    setup.pvp       = true;
    setup.aiEnabled = false;
    const auto* room = conf::Config::instance().find<conf::RoomConfig>(roomId);
    if (!room)
        throw std::runtime_error("Room config not found: " + std::to_string(roomId));
    for (int slot = 0; slot < playerCount; ++slot)
    {
        PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
        player.slot   = static_cast<uint32_t>(slot);
        player.level  = 1;
        player.camp   = slot == 0 ? 2 : 8;
        player.isAi   = false;
        setup.players.push_back(player);
    }
    World world;
    if (bootstrapBattle(world, setup).empty())
        throw std::runtime_error("Cannot bootstrap duel world");
    return world;
}

FrameInput scriptInput(uint64_t frame, const std::vector<FrameScript>& script, int playerCount)
{
    FrameInput input;
    input.frame = frame;
    for (int slot = 0; slot < playerCount; ++slot)
        input.players.push_back(script[frame - 1][slot]);
    return input;
}

// 参考世界逐帧推进，记录每帧哈希；可选在 snapshotFrame 处输出快照。
std::vector<uint64_t> runReference(const std::vector<FrameScript>& script,
                                   int playerCount,
                                   int32_t roomId,
                                   uint64_t seed,
                                   uint64_t snapshotFrame,
                                   ByteBuffer* snapshot)
{
    World world = buildDuelWorld(roomId, seed, playerCount);
    std::vector<uint64_t> hashes(script.size());
    for (uint64_t frame = 1; frame <= script.size(); ++frame)
    {
        world.tick(scriptInput(frame, script, playerCount));
        hashes[frame - 1] = world.hash();
        if (snapshot && frame == snapshotFrame)
            world.serialize(*snapshot);
    }
    return hashes;
}

// 以每槽位不同确认延迟驱动会话：本地槽位预测并回显确认，远端槽位延迟确认。
// 在全部槽位均已确认的帧上校验哈希与参考一致；结束时校验最终确认帧哈希。
void driveSession(RollbackSession& session,
                  const std::vector<FrameScript>& script,
                  int playerCount,
                  const std::vector<uint64_t>& lag,
                  const std::vector<uint64_t>& referenceHashes,
                  uint64_t startFrame,
                  uint64_t endFrame)
{
    const uint32_t localSlot = session.localSlot();
    for (uint64_t frame = startFrame; frame <= endFrame; ++frame)
    {
        session.addLocalInput(frame, script[frame - 1][localSlot]);
        for (int slot = 0; slot < playerCount; ++slot)
        {
            const uint64_t confirmed = frame >= lag[slot] ? frame - lag[slot] : 0;
            if (confirmed >= startFrame)
                session.addConfirmedInput(confirmed, static_cast<uint32_t>(slot), script[confirmed - 1][slot]);
        }
        CHECK(session.advanceTo(frame));
        if (frame <= session.confirmedFrame())
        {
            INFO("frame " << frame << " local slot " << localSlot);
            CHECK(session.hash() == referenceHashes[frame - 1]);
        }
    }
    const uint64_t confirmed = session.confirmedFrame();
    CHECK(confirmed > 0);
    CHECK(session.hashAt(confirmed) == referenceHashes[confirmed - 1]);
}

// 事件稳定标识，与会话内部 eventKey 一致，用于去重校验。
uint64_t testEventKey(const PresentationEvent& event)
{
    ByteBuffer buffer;
    BinaryWriter writer(buffer);
    writer.write(event.frame);
    writer.write(event.entity);
    writer.write(event.ordinal);
    writer.write(hashCanonical(event.payload));
    writer.finish();
    return xxh64(buffer.data(), buffer.len());
}
}  // namespace

TEST_CASE("Presentation view reuse and snapshot probes preserve world bytes and hashes")
{
    World world = buildDuelWorld(kDuelRoom, kTestSeed, 2);
    RollbackSession baseline(0, 2);
    RollbackSession measured(0, 2);
    struct ProbeCounts
    {
        uint64_t begins = 0;
        uint64_t ends = 0;
    } counts;
    measured.setSnapshotProbe(&counts, [](void* context, bool begin) {
        auto& counts = *static_cast<ProbeCounts*>(context);
        if (begin)
            ++counts.begins;
        else
            ++counts.ends;
    });
    baseline.setWorld(world.clone());
    measured.setWorld(std::move(world));
    CHECK(counts.begins == 1);
    CHECK(counts.ends == counts.begins);
    std::vector<VisualEntityView> reused;
    for (uint64_t frame = 1; frame <= 12; ++frame)
    {
        REQUIRE(baseline.advanceTo(frame));
        REQUIRE(measured.advanceTo(frame));
        // 迟到方向确认必须覆盖重推期间的克隆探针。
        if (frame == 6)
        {
            const auto remote = inputtest::dirInput(1, InputDirection::Left);
            baseline.addConfirmedInput(3, 1, remote);
            measured.addConfirmedInput(3, 1, remote);
            baseline.flushPendingRollback();
            measured.flushPendingRollback();
        }
        ByteBuffer before;
        measured.world().serialize(before);
        const uint64_t hash = measured.hash();
        view::collectVisualEntities(measured.world(), reused);
        std::vector<VisualEntityView> fresh;
        view::collectVisualEntities(measured.world(), fresh);
        REQUIRE(reused.size() == fresh.size());
        for (size_t i = 0; i < fresh.size(); ++i)
        {
            CHECK(reused[i].entity == fresh[i].entity);
            CHECK(reused[i].motionFile == fresh[i].motionFile);
            CHECK(reused[i].motionName == fresh[i].motionName);
            CHECK(reused[i].entryId == fresh[i].entryId);
            CHECK(reused[i].timeMs == fresh[i].timeMs);
            CHECK(reused[i].actionScale == fresh[i].actionScale);
        }
        ByteBuffer after;
        measured.world().serialize(after);
        CHECK(measured.hash() == hash);
        REQUIRE(before.len() == after.len());
        CHECK(std::memcmp(before.data(), after.data(), before.len()) == 0);
        ByteBuffer expected;
        baseline.world().serialize(expected);
        REQUIRE(expected.len() == after.len());
        CHECK(std::memcmp(expected.data(), after.data(), after.len()) == 0);
        CHECK(measured.hash() == baseline.hash());
        CHECK(measured.hashAt(frame) == baseline.hashAt(frame));
    }
    REQUIRE(measured.stats().rollbacks > 0);
    CHECK(counts.begins == 1 + 12 + measured.stats().resimFrames);
    CHECK(counts.ends == counts.begins);
    ByteBuffer snapshot;
    measured.world().serialize(snapshot);
    const uint64_t clones = counts.begins;
    REQUIRE(measured.resync(12, snapshot));
    CHECK(counts.begins == clones + 1);
    CHECK(counts.ends == counts.begins);
    CHECK(measured.hash() == baseline.hash());
}

TEST_CASE("Rollback 2-player sessions match reference and roll back")
{
    constexpr int playerCount = 2;
    constexpr uint64_t frames = 200;
    const auto script         = makeScript(frames, playerCount, kTestSeed);
    const auto hashes         = runReference(script, playerCount, kDuelRoom, kTestSeed, 0, nullptr);

    const std::vector<std::vector<uint64_t>> lags = {{2, 6}, {7, 1}};
    uint64_t rollbackTotal                         = 0;
    for (uint32_t localSlot = 0; localSlot < static_cast<uint32_t>(playerCount); ++localSlot)
    {
        RollbackSession session(localSlot, playerCount);
        session.setWorld(buildDuelWorld(kDuelRoom, kTestSeed, playerCount));
        driveSession(session, script, playerCount, lags[localSlot], hashes, 1, frames);
        rollbackTotal += session.stats().rollbacks;
    }
    CHECK(rollbackTotal > 0);
}

TEST_CASE("Rollback 4-player sessions match reference")
{
    constexpr int playerCount = 4;
    constexpr uint64_t frames = 120;
    const auto script         = makeScript(frames, playerCount, kTestSeed);
    const auto hashes         = runReference(script, playerCount, kDuelRoom, kTestSeed, 0, nullptr);

    const std::vector<std::vector<uint64_t>> lags = {
        {1, 3, 5, 7},
        {4, 1, 6, 2},
        {7, 5, 3, 1},
        {2, 6, 1, 5},
    };
    uint64_t rollbackTotal = 0;
    for (uint32_t localSlot = 0; localSlot < static_cast<uint32_t>(playerCount); ++localSlot)
    {
        RollbackSession session(localSlot, playerCount);
        session.setWorld(buildDuelWorld(kDuelRoom, kTestSeed, playerCount));
        driveSession(session, script, playerCount, lags[localSlot], hashes, 1, frames);
        rollbackTotal += session.stats().rollbacks;
    }
    CHECK(rollbackTotal > 0);
}

TEST_CASE("Rollback stalls when prediction runs beyond snapshot depth")
{
    constexpr int playerCount = 2;
    constexpr uint64_t frames = 200;
    const auto script         = makeScript(frames, playerCount, kTestSeed);

    RollbackSession session(0, playerCount, 8);
    session.setWorld(buildDuelWorld(kDuelRoom, kTestSeed, playerCount));
    // 只提交本地预测，从不确认任何输入，确认帧恒为 0，预测在深度处被阻塞。
    for (uint64_t frame = 1; frame <= frames; ++frame)
        session.addLocalInput(frame, script[frame - 1][0]);
    CHECK_FALSE(session.advanceTo(frames));
    CHECK(session.currentFrame() == 8);
    CHECK(session.stats().stalls > 0);
}

TEST_CASE("Rollback keeps ticking when confirmed frames are ahead of the current frame")
{
    constexpr int playerCount = 2;
    constexpr uint64_t frames = 300;
    const auto script         = makeScript(frames, playerCount, kTestSeed);

    // 深度 8：服务器确认帧远超当前帧（客户端启动阻塞后追帧）时，
    // 当前帧与确认帧之差不得做无符号减法而被误判为预测过深。
    RollbackSession session(0, playerCount, 8);
    session.setWorld(buildDuelWorld(kDuelRoom, kTestSeed, playerCount));
    for (uint64_t frame = 1; frame <= frames; ++frame)
        for (int slot = 0; slot < playerCount; ++slot)
            session.addConfirmedInput(frame, static_cast<uint32_t>(slot), script[frame - 1][slot]);
    CHECK(session.confirmedFrame() == frames);
    CHECK(session.advanceTo(frames));
    CHECK(session.currentFrame() == frames);
    CHECK(session.stats().stalls == 0);
}

TEST_CASE("Rollback resync recovers a desynced session")
{
    constexpr int playerCount = 2;
    constexpr uint64_t frames = 160;
    constexpr uint64_t reset  = 80;
    const auto script         = makeScript(frames, playerCount, kTestSeed);

    ByteBuffer snapshot;
    const auto hashes = runReference(script, playerCount, kDuelRoom, kTestSeed, reset, &snapshot);

    RollbackSession session(0, playerCount);
    session.setWorld(buildDuelWorld(kDuelRoom, kTestSeed, playerCount));
    driveSession(session, script, playerCount, {2, 6}, hashes, 1, reset);

    // 直接篡改一个角色的位置以制造失步。
    session.world().ecs().each<TransformComponent>(
        [](Entity, TransformComponent& transform) { transform.position.x = transform.position.x + Fixed::fromInt(1); });
    CHECK(session.hash() != hashes[reset - 1]);

    // 采用参考快照复位并继续匹配。
    CHECK(session.resync(reset, snapshot));
    CHECK(session.currentFrame() == reset);
    CHECK(session.hash() == hashes[reset - 1]);
    driveSession(session, script, playerCount, {2, 6}, hashes, reset + 1, frames);
}

TEST_CASE("Rollback presentation events have no duplicate identical events")
{
    constexpr int playerCount = 2;
    constexpr uint64_t frames = 200;
    const auto script         = makeScript(frames, playerCount, kTestSeed);
    const auto hashes         = runReference(script, playerCount, kDuelRoom, kTestSeed, 0, nullptr);

    RollbackSession session(0, playerCount);
    session.setWorld(buildDuelWorld(kDuelRoom, kTestSeed, playerCount));
    driveSession(session, script, playerCount, {2, 6}, hashes, 1, frames);
    CHECK(session.stats().rollbacks > 0);

    std::set<uint64_t> seen;
    size_t eventCount = 0;
    for (const auto& event : session.eventsToPresent())
    {
        CHECK(seen.insert(testEventKey(event)).second);
        ++eventCount;
    }
    CHECK(eventCount > 0);
}

TEST_CASE("Rollback presents a rejected player cast once after resimulation")
{
    World world = buildDuelWorld(kDuelRoom, kTestSeed, 2);
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const SkillEntryKey attackKey = basicActionKey(conf::EnumBasicAction::Attack);
    const auto attack = std::find_if(book.skills.begin(), book.skills.end(), [&](const SkillRuntime& runtime) {
        return book.entries[static_cast<size_t>(runtime.slot)] == attackKey && runtime.step == 1 && runtime.link == 1;
    });
    REQUIRE(attack != book.skills.end());
    attack->releaseCount = 0;
    attack->cd = Fixed::fromInt(10000);

    RollbackSession session(0, 2);
    session.setWorld(std::move(world));
    PlayerInput localPress = inputtest::dirInput(0, InputDirection::Neutral);
    localPress.held = InputKey::Attack;
    localPress.pressed = InputKey::Attack;
    session.addLocalInput(1, localPress);
    REQUIRE(session.advanceTo(3));
    session.addConfirmedInput(1, 1, inputtest::dirInput(1, InputDirection::Left));
    session.flushPendingRollback();

    CHECK(session.stats().rollbacks > 0);
    const auto rejectedCount = std::count_if(session.eventsToPresent().begin(), session.eventsToPresent().end(),
                                             [](const PresentationEvent& event) {
                                                 const auto* rejected = std::get_if<CastRejected>(&event.payload);
                                                 return rejected && rejected->key == InputKey::Attack;
                                             });
    CHECK(rejectedCount == 1);
}

TEST_CASE("Rollback attributes mispredictions to local and remote slots")
{
    constexpr int playerCount = 2;
    RollbackSession session(0, playerCount);
    session.setWorld(buildDuelWorld(kDuelRoom, kTestSeed, playerCount));
    // 无任何确认：全部帧用空输入预测。
    REQUIRE(session.advanceTo(20));

    PlayerInput attack = inputtest::tapInput(0, InputKey::Attack);

    // 远端槽位的边沿输入（攻击）与“状态不变”预测不符：计入远端错误预测。
    session.addConfirmedInput(10, 1, attack);
    CHECK(session.stats().remoteMispredictions == 1);
    CHECK(session.stats().localMispredictions == 0);

    // 本地槽位的确认与本地预测不符（例如输入迟到被服务器补空后改写）：计入本地错误预测。
    PlayerInput localRun = inputtest::dirInput(0, InputDirection::Right);
    session.addConfirmedInput(12, 0, localRun);
    CHECK(session.stats().localMispredictions == 1);
    CHECK(session.stats().mispredictions == 2);

    // 两次错误预测合并为一次回滚，从最早错误帧重推到当前帧。
    session.flushPendingRollback();
    CHECK(session.stats().rollbacks == 1);
    CHECK(session.stats().resimFrames == 11);  // 帧 10..20
    CHECK(session.currentFrame() == 20);
}

TEST_CASE("Rollback ignores confirmed inputs older than the rollback window")
{
    constexpr int playerCount = 2;
    constexpr uint64_t frames = 60;
    RollbackSession session(0, playerCount, 8);
    session.setWorld(buildDuelWorld(kDuelRoom, kTestSeed, playerCount));
    PlayerInput idle;
    for (uint64_t frame = 1; frame <= frames; ++frame)
    {
        session.addConfirmedInput(frame, 0, idle);
        session.addConfirmedInput(frame, 1, idle);
        REQUIRE(session.tick());
    }
    const uint64_t hashBefore = session.hash();

    // 落出窗口的迟到确认既不能回滚也不应制造错误预测，更不能卡死后续推进。
    PlayerInput attack = inputtest::tapInput(0, InputKey::Attack);
    session.addConfirmedInput(3, 1, attack);
    session.addConfirmedSystem(3, SystemCommand{});
    CHECK(session.stats().mispredictions == 0);
    CHECK(session.hash() == hashBefore);

    session.addConfirmedInput(frames + 1, 0, idle);
    session.addConfirmedInput(frames + 1, 1, idle);
    CHECK(session.tick());
    CHECK(session.stats().rollbacks == 0);
    CHECK(session.currentFrame() == frames + 1);
}

TEST_CASE("Rollback detects a lateSteps-only misprediction and matches the reference hash")
{
    World reference = buildDuelWorld(kDuelRoom, kTestSeed, 2);
    RollbackSession session(0, 2);
    session.setWorld(reference.clone());
    REQUIRE(session.advanceTo(5));
    PlayerInput confirmed;
    confirmed.slot = 1;
    confirmed.lateSteps = {{InputDirection::Down, InputKey::None, InputKey::None},
                           {InputDirection::Neutral, InputKey::Skill, InputKey::Skill}};
    session.addConfirmedInput(3, 1, confirmed);
    REQUIRE(session.stats().remoteMispredictions == 1);
    session.flushPendingRollback();
    CHECK(session.stats().rollbacks == 1);
    for (uint64_t frame = 1; frame <= 5; ++frame)
    {
        FrameInput input;
        input.frame = frame;
        if (frame == 3)
            input.players.push_back(confirmed);
        reference.tick(input);
    }
    CHECK(session.hash() == reference.hash());
}

TEST_CASE("Rollback missing remote input continues movement until an explicit neutral input")
{
    World world = buildDuelWorld(kDuelRoom, kTestSeed, 2);
    const Entity remote = world.ecs().singleton<PlayerSlots>().entities.at(1);
    const auto before = world.ecs().get<TransformComponent>(remote).position.x;
    RollbackSession session(0, 2);
    session.setWorld(std::move(world));
    session.addConfirmedInput(1, 1, inputtest::dirInput(1, InputDirection::Left));
    REQUIRE(session.advanceTo(10));
    CHECK(session.world().ecs().get<PlayerInputStateComponent>(remote).direction == InputDirection::Left);
    CHECK(session.world().ecs().get<TransformComponent>(remote).position.x < before);
    session.addConfirmedInput(11, 1, inputtest::dirInput(1, InputDirection::Neutral));
    REQUIRE(session.advanceTo(11));
    CHECK(session.world().ecs().get<PlayerInputStateComponent>(remote).direction == InputDirection::Neutral);
}
