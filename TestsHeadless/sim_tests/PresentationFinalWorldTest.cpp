#include "doctest.h"
#include "../support/SyntheticPresentationWorld.h"
#include "mugen/sim/net/NetBattleSync.h"
#include "mugen/sim/net/NetCodec.h"

#include <utility>

namespace
{
using namespace mugen;
using namespace mugen::sim;
using net::NetBattleSync;
using rollback::RollbackSession;

// 输入系统即使在空房间也会读取连发规则。仅补这一行，所有数据均来自内存。
World makeFinalWorld(uint64_t frame = 0)
{
    auto archive = test::syntheticPresentationConfigArchive();
    archive.input_rule.push_back({conf::kInputRuleId, 5, 8});
    REQUIRE(conf::Config::instance().loadBytes(test::serializeConfigArchive(archive)));
    World world;
    REQUIRE(test::initEmptyPresentationWorld(world));
    test::setWorldFrame(world, frame);
    auto& ecs = world.ecs();
    const auto player = ecs.create();
    ecs.add(player, PlayerInputStateComponent{});
    ecs.add(player, PlayerControlComponent{});
    ecs.singleton<PlayerSlots>().entities.emplace(0, player);
    return world;
}

FrameInput authoritativeInput(uint64_t frame, uint32_t slots = 1)
{
    FrameInput input;
    input.frame = frame;
    for (uint32_t slot = 0; slot < slots; ++slot)
    {
        PlayerInput player;
        player.slot = slot;
        input.players.push_back(player);
    }
    return input;
}

TEST_SUITE("PresentationFinalWorld")
{
TEST_CASE("exact current and retained copies are independent and reject unmounted, evicted and future frames")
{
    test::ScopedPresentationSingletons scope;
    auto initial = makeFinalWorld();
    auto out = initial.clone();
    test::setWorldFrame(out, 91);
    const auto sentinel = out.hash();
    RollbackSession session(0, 1, 2);
    const auto& read = session;
    CHECK_FALSE(read.copyWorldAt(0, out));
    CHECK(out.hash() == sentinel);
    session.world() = initial.clone();
    CHECK_FALSE(read.copyWorldAt(0, out));
    CHECK(out.hash() == sentinel);
    session.setWorld(std::move(initial));
    REQUIRE(read.copyWorldAt(0, out));
    CHECK(out.frame() == 0);
    session.addConfirmedInput(1, 0, PlayerInput{});
    REQUIRE(session.tick());
    const auto firstHash = session.hash();
    REQUIRE(session.advanceTo(3));
    const auto currentHash = session.hash();
    const auto pendingEvents = session.eventsToPresent().size();
    const auto stats = session.stats();
    REQUIRE(read.copyWorldAt(1, out));
    CHECK(out.frame() == 1);
    CHECK(out.hash() == firstHash);
    test::setWorldFrame(out, 91);
    CHECK(read.hashAt(1) == firstHash);
    const auto beforeFailure = out.hash();
    CHECK_FALSE(read.copyWorldAt(0, out));
    CHECK_FALSE(read.copyWorldAt(4, out));
    CHECK_FALSE(read.copyWorldAt(1, session.world()));
    CHECK(out.hash() == beforeFailure);
    REQUIRE(read.copyWorldAt(3, out));
    CHECK(out.hash() == currentHash);
    test::setWorldFrame(out, 90);
    CHECK(session.hash() == currentHash);
    CHECK(session.currentFrame() == 3);
    CHECK(session.confirmedFrame() == 1);
    CHECK(session.stats().stalls == stats.stalls);
    CHECK(session.stats().rollbacks == stats.rollbacks);
    CHECK(session.eventsToPresent().size() == pendingEvents);
}

TEST_CASE("pending correction blocks every copy until resimulation replaces the retained world")
{
    test::ScopedPresentationSingletons scope;
    auto expected = makeFinalWorld();
    NetBattleSync sync(0, 1);
    sync.start(expected.clone(), 0, 0);
    REQUIRE(sync.session().advanceTo(3));
    const auto predictedHash = sync.session().hashAt(1);
    auto first = authoritativeInput(1);
    first.players.front().direction = InputDirection::Right;
    REQUIRE(expected.tick(first));
    REQUIRE(expected.hash() != predictedHash);
    REQUIRE(sync.confirmAuthoritativeFrame(1, first));
    const auto& read = sync;
    World out;
    const auto sentinel = out.hash();
    CHECK_FALSE(read.session().copyWorldAt(0, out));
    CHECK_FALSE(read.session().copyWorldAt(3, out));
    CHECK_FALSE(read.copyAuthoritativeWorldAt(1, out));
    CHECK(out.hash() == sentinel);
    CHECK(read.session().stats().rollbacks == 0);
    REQUIRE(sync.flushRollback());
    REQUIRE(read.copyAuthoritativeWorldAt(1, out));
    CHECK(out.hash() == expected.hash());
    CHECK(read.session().currentFrame() == 3);
    CHECK_FALSE(read.copyAuthoritativeWorldAt(3, out));
    CHECK(out.hash() == expected.hash());
}

TEST_CASE("slot confirmations cannot bridge a missing system frame and identical retransmits are idempotent")
{
    test::ScopedPresentationSingletons scope;
    auto expected = makeFinalWorld();
    NetBattleSync sync(0, 1);
    sync.start(expected.clone(), 0, 0);
    const auto first = authoritativeInput(1);
    auto second = authoritativeInput(2);
    second.systemCommands = {RemoveParticipantCommand{0}, ReviveCommand{}, RemoveParticipantCommand{0}};
    FrameInput decoded;
    REQUIRE(net::decodeFrameInput(net::encodeFrameInput(second), decoded));
    REQUIRE(decoded.systemCommands.size() == 3);
    const auto third = authoritativeInput(3);
    REQUIRE(sync.confirmAuthoritativeFrame(1, first));
    sync.confirmInput(2, 0, PlayerInput{});
    REQUIRE(sync.confirmAuthoritativeFrame(3, third));
    REQUIRE(sync.confirmAuthoritativeFrame(3, third));
    REQUIRE(sync.session().advanceTo(3));
    CHECK(sync.session().confirmedFrame() == 3);
    CHECK(sync.authoritativeThrough() == 1);
    World out;
    REQUIRE(sync.copyAuthoritativeWorldAt(1, out));
    CHECK_FALSE(sync.copyAuthoritativeWorldAt(2, out));
    CHECK_FALSE(sync.copyAuthoritativeWorldAt(3, out));
    REQUIRE(sync.session().world().ecs().singleton<PlayerSlots>().entities.contains(0));
    REQUIRE(sync.confirmAuthoritativeFrame(2, decoded));
    CHECK(sync.authoritativeThrough() == 3);
    CHECK_FALSE(sync.copyAuthoritativeWorldAt(2, out));
    CHECK(out.frame() == 1);
    REQUIRE(sync.flushRollback());
    REQUIRE(expected.tick(first));
    REQUIRE(expected.tick(second));
    const auto pending = sync.session().eventsToPresent().size();
    REQUIRE(pending > 0);
    REQUIRE(sync.copyAuthoritativeWorldAt(2, out));
    CHECK(out.hash() == expected.hash());
    CHECK(out.ecs().singleton<PlayerSlots>().entities.empty());
    CHECK(sync.session().eventsToPresent().size() == pending);
    const auto mispredictions = sync.session().stats().mispredictions;
    REQUIRE(sync.confirmAuthoritativeFrame(2, decoded));
    CHECK(sync.session().stats().mispredictions == mispredictions);
    auto reordered = decoded;
    std::swap(reordered.systemCommands[0], reordered.systemCommands[1]);
    CHECK_FALSE(sync.confirmAuthoritativeFrame(2, reordered));
    auto fewer = decoded;
    fewer.systemCommands.pop_back();
    CHECK_FALSE(sync.confirmAuthoritativeFrame(2, fewer));
    auto differentSlot = decoded;
    // 移除不存在的槽位是合法空操作，重发仍须匹配原命令的参数。
    differentSlot.systemCommands.back() = RemoveParticipantCommand{1};
    REQUIRE(isValidFrameInput(differentSlot));
    CHECK_FALSE(sync.confirmAuthoritativeFrame(2, differentSlot));
    REQUIRE(sync.confirmAuthoritativeFrame(2, second));
    CHECK(sync.session().stats().mispredictions == mispredictions);
    CHECK(sync.authoritativeThrough() == 3);
    CHECK_FALSE(sync.confirmSystem(3, ReviveCommand{}));
    REQUIRE(sync.copyAuthoritativeWorldAt(3, out));
    CHECK(out.frame() == 3);
}

TEST_CASE("incomplete or rejected frames leave every slot and the authoritative frontier untouched")
{
    test::ScopedPresentationSingletons scope;
    NetBattleSync sync(0, 2);
    sync.start(makeFinalWorld(), 0, 0);
    auto input = authoritativeInput(1, 2);
    input.players[0].direction = InputDirection::Left;
    CHECK_FALSE(sync.confirmAuthoritativeFrame(2, input));
    CHECK_FALSE(sync.confirmAuthoritativeFrame(1, authoritativeInput(1)));
    input.players[1].slot = 0;
    CHECK_FALSE(sync.confirmAuthoritativeFrame(1, input));
    input.players[1].slot = 2;
    CHECK_FALSE(sync.confirmAuthoritativeFrame(1, input));
    input.players[1].slot = 1;
    input.puppetUpdates.emplace_back();
    CHECK_FALSE(sync.confirmAuthoritativeFrame(1, input));
    input.puppetUpdates.clear();
    input.systemCommands = {RemoveParticipantCommand{0}, PauseCommand{}};
    CHECK_FALSE(sync.confirmAuthoritativeFrame(1, input));
    CHECK(sync.session().confirmedFrame() == 0);
    CHECK(sync.authoritativeThrough() == 0);
    const auto complete = authoritativeInput(1, 2);
    REQUIRE(sync.confirmAuthoritativeFrame(1, complete));
    CHECK(sync.authoritativeThrough() == 1);
    World out;
    CHECK_FALSE(sync.copyAuthoritativeWorldAt(1, out));
    REQUIRE(sync.session().tick());
    REQUIRE(sync.copyAuthoritativeWorldAt(1, out));
    CHECK(out.ecs().singleton<PlayerSlots>().entities.contains(0));
    auto conflict = authoritativeInput(2, 2);
    sync.confirmInput(2, 1, conflict.players[1]);
    conflict.players[1].direction = InputDirection::Right;
    CHECK_FALSE(sync.confirmAuthoritativeFrame(2, conflict));
    CHECK(sync.session().confirmedFrame() == 1);
    REQUIRE(sync.confirmSystem(2, ReviveCommand{}));
    CHECK_FALSE(sync.confirmAuthoritativeFrame(2, authoritativeInput(2, 2)));
    CHECK(sync.session().confirmedFrame() == 1);
    CHECK(sync.authoritativeThrough() == 1);
    auto retry = authoritativeInput(2, 2);
    retry.players[0].direction = InputDirection::Left;
    retry.systemCommands = {ReviveCommand{}};
    REQUIRE(sync.confirmAuthoritativeFrame(2, retry));
    CHECK(sync.authoritativeThrough() == 2);
}

TEST_CASE("resync and restart use actual baselines and discard obsolete completion markers")
{
    test::ScopedPresentationSingletons scope;
    auto initial = makeFinalWorld(4);
    net::NetBattleSyncConfig config;
    config.rollbackDepth = 3;
    NetBattleSync sync(0, 1, config);
    sync.start(initial.clone(), 0, 0);
    World out;
    REQUIRE(sync.copyAuthoritativeWorldAt(4, out));
    CHECK_FALSE(sync.confirmAuthoritativeFrame(4, authoritativeInput(4)));
    CHECK_FALSE(sync.confirmAuthoritativeFrame(8, authoritativeInput(8)));
    REQUIRE(sync.confirmAuthoritativeFrame(5, authoritativeInput(5)));
    REQUIRE(sync.confirmAuthoritativeFrame(7, authoritativeInput(7)));
    REQUIRE(sync.session().advanceTo(6));
    InputSampler sampler;
    ByteBuffer bad;
    bad.writeByte(0);
    bad.writeFinish();
    CHECK_FALSE(sync.resync(22, bad, sampler));
    CHECK(sync.authoritativeThrough() == 5);
    auto restored = initial.clone();
    test::setWorldFrame(restored, 5);
    ByteBuffer snapshot;
    restored.serialize(snapshot);
    REQUIRE(sync.resync(22, snapshot, sampler));
    CHECK(sync.authoritativeThrough() == 5);
    CHECK_FALSE(sync.copyAuthoritativeWorldAt(4, out));
    REQUIRE(sync.copyAuthoritativeWorldAt(5, out));
    CHECK(out.hash() == restored.hash());
    REQUIRE(sync.confirmAuthoritativeFrame(6, authoritativeInput(6)));
    CHECK(sync.authoritativeThrough() == 6);
    REQUIRE(sync.confirmAuthoritativeFrame(7, authoritativeInput(7)));
    sync.start(std::move(initial), 0, 0);
    CHECK(sync.authoritativeThrough() == 4);
    REQUIRE(sync.confirmAuthoritativeFrame(5, authoritativeInput(5)));
    CHECK(sync.authoritativeThrough() == 5);
}

TEST_CASE("contiguous confirmations can exceed rollback depth before the first tick and remain sealed")
{
    test::ScopedPresentationSingletons scope;
    auto expected = makeFinalWorld();
    net::NetBattleSyncConfig config;
    config.rollbackDepth = 2;
    NetBattleSync sync(0, 1, config);
    sync.start(expected.clone(), 0, 0);
    for (uint64_t frame = 1; frame <= 7; ++frame)
    {
        auto input = authoritativeInput(frame);
        if (frame == 6)
            input.players.front().direction = InputDirection::Right;
        REQUIRE(sync.confirmAuthoritativeFrame(frame, input));
        REQUIRE(expected.tick(input));
    }
    CHECK(sync.session().currentFrame() == 0);
    CHECK(sync.authoritativeThrough() == 7);
    CHECK_FALSE(sync.confirmAuthoritativeFrame(10, authoritativeInput(10)));
    World out;
    CHECK_FALSE(sync.copyAuthoritativeWorldAt(7, out));
    PlayerInput conflicting;
    conflicting.direction = InputDirection::Left;
    sync.session().addConfirmedInput(6, 0, conflicting);
    auto sixth = authoritativeInput(6);
    sixth.players.front().direction = InputDirection::Right;
    REQUIRE(sync.confirmAuthoritativeFrame(6, sixth));
    REQUIRE(sync.session().advanceTo(7));
    REQUIRE(sync.copyAuthoritativeWorldAt(6, out));
    const auto player = out.ecs().singleton<PlayerSlots>().entities.at(0);
    CHECK(out.ecs().get<PlayerInputStateComponent>(player).direction == InputDirection::Right);
    REQUIRE(sync.copyAuthoritativeWorldAt(7, out));
    CHECK(out.hash() == expected.hash());
}

TEST_CASE("an evicted gap cannot be certified by newer complete frames or late retransmission")
{
    test::ScopedPresentationSingletons scope;
    net::NetBattleSyncConfig config;
    config.rollbackDepth = 2;
    NetBattleSync sync(0, 1, config);
    sync.start(makeFinalWorld(), 0, 0);
    sync.confirmInput(1, 0, PlayerInput{});
    for (uint64_t frame = 2; frame <= 5; ++frame)
    {
        REQUIRE(sync.confirmAuthoritativeFrame(frame, authoritativeInput(frame)));
        REQUIRE(sync.session().advanceTo(frame));
    }
    CHECK(sync.session().confirmedFrame() == 5);
    CHECK_FALSE(sync.session().hasCompleteFrame(2));
    CHECK_FALSE(sync.confirmAuthoritativeFrame(1, authoritativeInput(1)));
    CHECK(sync.authoritativeThrough() == 0);
    World out;
    CHECK_FALSE(sync.copyAuthoritativeWorldAt(5, out));
    CHECK_FALSE(sync.copyAuthoritativeWorldAt(0, out));
    CHECK_FALSE(out.initialized());
}
}
}  // namespace
