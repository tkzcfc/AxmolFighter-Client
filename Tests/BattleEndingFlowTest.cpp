#include "doctest/doctest.h"
#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#include "../TestsHeadless/support/SyntheticPresentationWorld.h"
#include "ui/battle/NetBattleMode.h"

namespace
{
using gameui::BattleEndingFlow;
using gameui::BattleHudPublication;
using gameui::NetBattleKind;
using gameui::PresentationAck;
using namespace mugen::sim;
using mugen::sim::net::NetBattleSync;
using Stage = BattleEndingFlow::Stage;

PB::Battle::BattleEndPush endingPush(int reason, uint32_t frame, bool win, int winner = 1)
{
    PB::Battle::BattleEndPush push;
    push.set_reason(reason);
    push.set_end_frame(frame);
    push.set_winner_camp(winner);
    auto* result = push.add_players();
    result->set_slot(0);
    result->set_player_id(51);
    result->set_win(win);
    return push;
}

World endingWorld(uint32_t slots = 1)
{
    auto archive = mugen::test::syntheticPresentationConfigArchive();
    archive.input_rule.push_back({mugen::conf::kInputRuleId, 5, 8});
    REQUIRE(mugen::conf::Config::instance().loadBytes(mugen::test::serializeConfigArchive(archive)));
    World world;
    REQUIRE(mugen::test::initEmptyPresentationWorld(world));
    auto& ecs = world.ecs();
    for (uint32_t slot = 0; slot < slots; ++slot)
    {
        const auto player = ecs.create();
        ecs.add(player, PlayerInputStateComponent{});
        ecs.add(player, PlayerControlComponent{});
        ecs.singleton<PlayerSlots>().entities.emplace(slot, player);
    }
    return world;
}

FrameInput endingFrame(uint64_t frame, uint32_t slots = 1)
{
    FrameInput input;
    input.frame = frame;
    for (uint32_t slot = 0; slot < slots; ++slot)
        input.players.emplace_back().slot = slot;
    return input;
}

TEST_SUITE("BattleEndingFlow")
{
TEST_CASE("delayed frames keep normal ending closed until exact publication")
{
    mugen::test::ScopedPresentationSingletons scope;
    NetBattleSync sync(0, 1);
    sync.start(endingWorld(), 0, 0);
    BattleEndingFlow flow;
    REQUIRE(flow.accept(endingPush(0, 2, true), NetBattleKind::Duel, 0, 51));
    CHECK(flow.ended());
    CHECK_FALSE(flow.accept(endingPush(3, 8, false), NetBattleKind::Duel, 0, 51));
    flow.prepare(nullptr, true);
    CHECK(flow.stage() == Stage::Draining);
    REQUIRE(sync.confirmAuthoritativeFrame(1, endingFrame(1)));
    flow.prepare(&sync, true);
    CHECK(sync.session().currentFrame() == 0);
    CHECK(flow.dialog().empty());
    REQUIRE(sync.confirmAuthoritativeFrame(2, endingFrame(2)));
    REQUIRE(sync.confirmAuthoritativeFrame(3, endingFrame(3)));
    flow.prepare(&sync, false);
    REQUIRE(flow.stage() == Stage::Presenting);
    CHECK(sync.session().currentFrame() == 2);
    CHECK(sync.scheduledThroughFrame() == 0);
    CHECK(flow.world().frame() == 2);
    BattleHudPublication hud;
    flow.acknowledge(PresentationAck::Preparing, 1, hud, sync.session());
    CHECK_FALSE(hud.published());
    CHECK(flow.dialog().empty());
    flow.prepare(nullptr, false);
    CHECK(flow.stage() == Stage::Presenting);
    flow.acknowledge(PresentationAck::Presented, 1, hud, sync.session());
    REQUIRE(hud.published());
    CHECK(hud.world().frame() == 2);
    CHECK(flow.dialog() == "胜利");
    flow.acknowledge(PresentationAck::Failed, 1, hud, sync.session());
    CHECK(flow.stage() == Stage::Presented);
}

TEST_CASE("confirmed slots through frame three cannot replace the missing frame two command list")
{
    mugen::test::ScopedPresentationSingletons scope;
    auto expected = endingWorld(2);
    // 移除另一槽位后，房间会检查留场角色是否已经死亡。
    expected.ecs().add(view::playerEntity(expected, 0), RoleStateComponent{});
    NetBattleSync sync(0, 2);
    sync.start(expected.clone(), 0, 0);
    auto& session = sync.session();
    const auto first = endingFrame(1, 2);
    auto second = endingFrame(2, 2);
    second.systemCommands.emplace_back(RemoveParticipantCommand{1});
    const auto third = endingFrame(3, 2);
    REQUIRE(sync.confirmAuthoritativeFrame(1, first));
    for (const auto& player : second.players)
        sync.confirmInput(2, player.slot, player);
    REQUIRE(sync.confirmAuthoritativeFrame(3, third));
    REQUIRE(session.advanceTo(4));
    REQUIRE(session.confirmedFrame() == 3);
    REQUIRE(sync.authoritativeThrough() == 1);
    REQUIRE(expected.tick(first));
    REQUIRE(expected.tick(second));
    REQUIRE(expected.tick(third));
    REQUIRE(session.hashAt(3) != expected.hash());

    BattleEndingFlow flow;
    REQUIRE(flow.accept(endingPush(1, 3, true), NetBattleKind::Duel, 0, 51));
    flow.prepare(&sync, true);
    REQUIRE(flow.stage() == Stage::Draining);
    REQUIRE(flow.dialog().empty());
    BattleHudPublication hud;
    SUBCASE("correction arrives before drain")
    {
        REQUIRE(sync.confirmAuthoritativeFrame(2, second));
        REQUIRE(sync.authoritativeThrough() == 3);
        REQUIRE(session.confirmedFrame() == 3);
        REQUIRE(session.stats().rollbacks == 0);
        flow.prepare(&sync, false);
        REQUIRE(flow.stage() == Stage::Presenting);
        CHECK(session.stats().rollbacks == 1);
        CHECK(session.currentFrame() == 4);
        CHECK(flow.world().frame() == 3);
        CHECK(flow.world().hash() == expected.hash());
        REQUIRE_FALSE(flow.events().empty());
        for (const auto& event : flow.events())
            CHECK(event.frame <= 3);
        flow.acknowledge(PresentationAck::Preparing, 1, hud, session);
        CHECK(flow.dialog().empty());
        CHECK_FALSE(hud.published());
        flow.acknowledge(PresentationAck::Presented, 1, hud, session);
        REQUIRE(hud.published());
        CHECK(hud.world().hash() == expected.hash());
        CHECK(flow.dialog() == "胜利");
    }
    SUBCASE("drain finishes with a gap")
    {
        flow.prepare(&sync, false);
        REQUIRE(flow.stage() == Stage::Failed);
        CHECK(session.stats().rollbacks == 0);
        CHECK(flow.events().empty());
        REQUIRE(sync.confirmAuthoritativeFrame(2, second));
        REQUIRE(sync.authoritativeThrough() == 3);
        flow.prepare(&sync, false);
        flow.acknowledge(PresentationAck::Presented, 1, hud, session);
        CHECK(flow.stage() == Stage::Failed);
        CHECK_FALSE(hud.published());
        CHECK(flow.dialog() == "战斗已结束，无法展示终局画面");
    }
}

TEST_CASE("a previously queued resume snapshot can supply the end frame after confirmation")
{
    mugen::test::ScopedPresentationSingletons scope;
    NetBattleSync sync(0, 1);
    auto restored = endingWorld();
    sync.start(restored.clone(), 0, 0);
    mugen::test::setWorldFrame(restored, 22);
    mugen::ByteBuffer snapshot;
    restored.serialize(snapshot);
    BattleEndingFlow flow;
    REQUIRE(flow.accept(endingPush(1, 22, false, 2), NetBattleKind::Duel, 0, 51));
    flow.prepare(nullptr, true);
    CHECK(flow.stage() == Stage::Draining);
    InputSampler sampler;
    REQUIRE(sync.resync(22, snapshot, sampler));
    flow.prepare(&sync, false);
    REQUIRE(flow.stage() == Stage::Presenting);
    CHECK(flow.world().hash() == restored.hash());
    CHECK(flow.dialog().empty());
    BattleHudPublication hud;
    flow.acknowledge(PresentationAck::Presented, 1, hud, sync.session());
    CHECK(flow.dialog() == "失败");
}

TEST_CASE("pending correction replaces a retained prediction and binds final HUD and viewer to that frame")
{
    mugen::test::ScopedPresentationSingletons scope;
    auto expected = endingWorld();
    NetBattleSync sync(0, 1);
    sync.start(expected.clone(), 0, 0);
    REQUIRE(sync.session().advanceTo(3));
    auto first = endingFrame(1);
    first.players.front().direction = InputDirection::Right;
    REQUIRE(expected.tick(first));
    REQUIRE(expected.hash() != sync.session().hashAt(1));
    REQUIRE(sync.confirmAuthoritativeFrame(1, first));
    BattleEndingFlow flow;
    REQUIRE(flow.accept(endingPush(1, 1, false, 0), NetBattleKind::Duel, 0, 51));
    flow.prepare(&sync, false);
    REQUIRE(flow.stage() == Stage::Presenting);
    CHECK(sync.session().stats().rollbacks == 1);
    CHECK(sync.session().currentFrame() == 3);
    CHECK(flow.world().hash() == expected.hash());
    const auto player = view::playerEntity(expected, 0);
    REQUIRE(flow.viewer().has_value());
    CHECK(*flow.viewer() == player);
    CHECK(flow.player() == player);
    BattleHudPublication hud;
    flow.acknowledge(PresentationAck::Presented, 2, hud, sync.session());
    REQUIRE(hud.published());
    CHECK(hud.player() == player);
    CHECK(hud.world().hash() == expected.hash());
    CHECK(flow.dialog() == "平局");
}

TEST_CASE("future events are dropped without sorting equal-frame events or truncating later corrections")
{
    std::vector<PresentationEvent> events(4);
    events[0].frame = 2;
    events[0].seq = 8;
    events[1].frame = 3;
    events[2].frame = 1;
    events[3].frame = 2;
    events[3].seq = 7;
    const auto bounded = BattleEndingFlow::throughFrame(events, 2);
    REQUIRE(bounded.size() == 3);
    CHECK(bounded[0].seq == 8);
    CHECK(bounded[1].frame == 1);
    CHECK(bounded[2].seq == 7);
    CHECK(events.size() == 4);
}

TEST_CASE("missing restore, slot-only confirmation, evicted history and presenter failure never yield a verdict")
{
    mugen::test::ScopedPresentationSingletons scope;
    mugen::sim::net::NetBattleSyncConfig config;
    config.rollbackDepth = 2;
    NetBattleSync sync(0, 1, config);
    sync.start(endingWorld(), 0, 0);
    BattleEndingFlow flow;
    REQUIRE(flow.accept(endingPush(0, 1, false), NetBattleKind::Duel, 0, 51));
    SUBCASE("snapshot absent after drain") { flow.prepare(nullptr, false); }
    SUBCASE("slot confirmation without commands")
    {
        sync.confirmInput(1, 0, PlayerInput{});
        flow.prepare(&sync, false);
        CHECK(sync.session().currentFrame() == 0);
    }
    SUBCASE("evicted endpoint")
    {
        for (uint64_t i = 1; i <= 5; ++i)
        {
            REQUIRE(sync.confirmAuthoritativeFrame(i, endingFrame(i)));
            REQUIRE(sync.session().tick());
        }
        REQUIRE(sync.session().confirmedFrame() == 5);
        REQUIRE(sync.authoritativeThrough() == 5);
        REQUIRE(sync.session().currentFrame() == 5);
        REQUIRE(sync.session().advanceTo(6));
        World exact;
        REQUIRE_FALSE(sync.copyAuthoritativeWorldAt(flow.endFrame(), exact));
        flow.prepare(&sync, false);
        CHECK(sync.session().currentFrame() == 6);
    }
    SUBCASE("failed presentation retains the prior HUD")
    {
        BattleHudPublication hud;
        hud.apply(PresentationAck::Presented, 1, sync.session().world(), {}, {});
        REQUIRE(sync.confirmAuthoritativeFrame(1, endingFrame(1)));
        flow.prepare(&sync, false);
        REQUIRE(flow.stage() == Stage::Presenting);
        flow.acknowledge(PresentationAck::Failed, 2, hud, sync.session());
        CHECK(hud.world().frame() == 0);
        CHECK(hud.frozen());
    }
    CHECK(flow.stage() == Stage::Failed);
    CHECK(flow.dialog() == "战斗已结束，无法展示终局画面");
    CHECK_FALSE(flow.accept(endingPush(2, 1, true), NetBattleKind::Duel, 0, 51));
    CHECK(flow.stage() == Stage::Failed);
}

TEST_CASE("confirmed immediate endings distinguish the local actor without final history")
{
    BattleEndingFlow flow;
    CHECK_FALSE(flow.ended());
    CHECK_FALSE(flow.accept(endingPush(99, 0, false), NetBattleKind::Duel, 0, 51));
    SUBCASE("abort before slot assignment")
    {
        auto abort = endingPush(4, 0, false, 0);
        abort.clear_players();
        REQUIRE(flow.accept(abort, NetBattleKind::Duel, std::nullopt, 51));
        CHECK(flow.aborted());
        CHECK(flow.dialog() == "战斗未能开始。没有人准备就绪。");
    }
    SUBCASE("self surrender")
    {
        REQUIRE(flow.accept(endingPush(2, 77, false), NetBattleKind::Duel, 0, 51));
        CHECK(flow.dialog() == "你已投降，本场已结束。");
    }
    SUBCASE("opponent surrender")
    {
        REQUIRE(flow.accept(endingPush(2, 77, true), NetBattleKind::Duel, 0, 51));
        CHECK(flow.dialog() == "对方已投降，本场已结束。");
    }
    SUBCASE("self disconnect")
    {
        REQUIRE(flow.accept(endingPush(3, 77, false), NetBattleKind::Duel, 0, 51));
        CHECK(flow.dialog() == "连接中断，本场已结束。");
    }
    SUBCASE("opponent disconnect")
    {
        REQUIRE(flow.accept(endingPush(3, 77, true), NetBattleKind::Duel, 0, 51));
        CHECK(flow.dialog() == "对方连接中断，本场已结束。");
    }
    flow.prepare(nullptr, true);
    CHECK(flow.stage() == Stage::Immediate);
}

TEST_CASE("party rejects another participant's end and waits silently after normal presentation")
{
    BattleEndingFlow flow;
    const auto leave = endingPush(2, 9, false);
    CHECK_FALSE(flow.accept(leave, NetBattleKind::PartyDungeon, 1, 51));
    CHECK_FALSE(flow.accept(leave, NetBattleKind::PartyDungeon, 0, 52));
    CHECK_FALSE(flow.ended());
    SUBCASE("self leave")
    {
        REQUIRE(flow.accept(leave, NetBattleKind::PartyDungeon, 0, 51));
        CHECK(flow.dialog() == "你已投降，本场已结束。");
    }
    SUBCASE("party normal end")
    {
        mugen::test::ScopedPresentationSingletons scope;
        NetBattleSync sync(0, 1);
        sync.start(endingWorld(), 0, 0);
        REQUIRE(sync.confirmAuthoritativeFrame(1, endingFrame(1)));
        REQUIRE(flow.accept(endingPush(0, 1, true), NetBattleKind::PartyDungeon, 0, 51));
        flow.prepare(&sync, false);
        BattleHudPublication hud;
        flow.acknowledge(PresentationAck::Presented, 1, hud, sync.session());
        REQUIRE(flow.stage() == Stage::Presented);
        CHECK(flow.dialog().empty());
    }
}
}
}  // namespace

#endif
