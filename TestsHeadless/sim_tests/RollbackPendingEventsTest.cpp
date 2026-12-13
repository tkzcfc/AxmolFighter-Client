#include "doctest.h"
#include "../support/ContentVfs.h"
#include "InputTestSupport.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/rollback/RollbackSession.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/view/WorldView.h"

#include <algorithm>
#include <tuple>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::sim::rollback;

namespace
{
// 使用真实角色和技能入口产生拒绝事件，不直接写事实或表现队列。
World makeWorld(uint32_t playerCount = 2, int32_t roomId = 30002)
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.seed = 712;
    setup.roomId = roomId;
    setup.aiEnabled = false;
    for (uint32_t slot = 0; slot < playerCount; ++slot)
    {
        auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
        player.slot = slot;
        player.camp = slot == 0 ? 2 : 8;
        setup.players.push_back(player);
    }
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    for (const auto& [slot, entity] : world.ecs().singleton<PlayerSlots>().entities)
    {
        auto& book = world.ecs().get<SkillBookComponent>(entity);
        for (auto& skill : book.skills)
        {
            skill.releaseCount = 0;
            skill.cd = "1000000"_fx;
        }
    }
    return world;
}

// 按实体与逻辑键统计由技能系统实际产生的拒绝反馈。
size_t rejectedCount(const RollbackSession& session, Entity entity, InputKey key)
{
    const auto& events = session.eventsToPresent();
    return static_cast<size_t>(std::count_if(events.begin(), events.end(), [&](const PresentationEvent& event) {
        const auto* rejected = std::get_if<CastRejected>(&event.payload);
        return event.entity == entity && rejected && rejected->key == key;
    }));
}

// 比较稳定事件身份与顺序；全局序号不属于回滚去重身份。
using EventIdentity = std::tuple<uint64_t, uint32_t, uint64_t, uint64_t>;
std::vector<EventIdentity> eventIdentities(const RollbackSession& session, uint64_t beforeFrame = UINT64_MAX)
{
    std::vector<EventIdentity> result;
    for (const auto& event : session.eventsToPresent())
        if (event.frame < beforeFrame)
            result.emplace_back(event.frame, event.entity.value, event.ordinal, hashCanonical(event.payload));
    return result;
}

// 完整反射编码包含 seq；前缀与重推后的事件都按原顺序比较。
std::vector<uint8_t> bytes(const std::vector<PresentationEvent>& events, uint64_t before = UINT64_MAX)
{
    std::vector<PresentationEvent> selected;
    for (const auto& event : events)
        if (event.frame < before)
            selected.push_back(event);
    ByteBuffer buffer;
    BinaryWriter writer(buffer);
    REQUIRE(writer.write(selected));
    writer.finish();
    return {buffer.data(), buffer.data() + buffer.len()};
}
}  // namespace

TEST_CASE("Rollback pending events retract an abandoned undelivered prediction")
{
    World world = makeWorld();
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    RollbackSession session(0, 2);
    session.setWorld(std::move(world));
    session.addLocalInput(1, inputtest::tapInput(0, InputKey::Attack));
    REQUIRE(session.advanceTo(3));
    REQUIRE(rejectedCount(session, hero, InputKey::Attack) == 1);

    session.addConfirmedInput(1, 0, PlayerInput{});
    session.flushPendingRollback();
    CHECK(session.stats().rollbacks == 1);
    CHECK(session.currentFrame() == 3);
    CHECK(rejectedCount(session, hero, InputKey::Attack) == 0);
}

TEST_CASE("Rollback pending events replace a corrected payload")
{
    World world = makeWorld();
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    RollbackSession session(0, 2);
    session.setWorld(std::move(world));
    session.addLocalInput(1, inputtest::tapInput(0, InputKey::Attack));
    REQUIRE(session.tick());
    REQUIRE(rejectedCount(session, hero, InputKey::Attack) == 1);

    session.addConfirmedInput(1, 0, inputtest::tapInput(0, InputKey::Dodge));
    session.flushPendingRollback();
    CHECK(session.stats().rollbacks == 1);
    CHECK(rejectedCount(session, hero, InputKey::Attack) == 0);
    CHECK(rejectedCount(session, hero, InputKey::Dodge) == 1);
}

TEST_CASE("Rollback pending events recollect an unchanged corrected event exactly once")
{
    World world = makeWorld();
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    RollbackSession session(0, 2);
    session.setWorld(std::move(world));
    session.addLocalInput(1, inputtest::tapInput(0, InputKey::Attack));
    REQUIRE(session.advanceTo(3));
    REQUIRE(rejectedCount(session, hero, InputKey::Attack) == 1);
    const auto before = eventIdentities(session);

    session.addConfirmedInput(1, 1, inputtest::dirInput(1, InputDirection::Left));
    session.flushPendingRollback();
    CHECK(session.stats().rollbacks == 1);
    CHECK(rejectedCount(session, hero, InputKey::Attack) == 1);
    CHECK(eventIdentities(session) == before);
    session.flushPendingRollback();
    CHECK(eventIdentities(session) == before);
}

TEST_CASE("Rollback pending events preserve delivered keys beside queued keys in the same frame")
{
    World world = makeWorld(3);
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    const Entity remote = world.ecs().singleton<PlayerSlots>().entities.at(1);
    RollbackSession session(0, 3);
    session.setWorld(std::move(world));
    session.addLocalInput(1, inputtest::tapInput(0, InputKey::Attack));
    REQUIRE(session.tick());
    REQUIRE(rejectedCount(session, hero, InputKey::Attack) == 1);
    session.clearEventsToPresent();

    session.addConfirmedInput(1, 1, inputtest::tapInput(1, InputKey::Attack));
    session.flushPendingRollback();
    REQUIRE(rejectedCount(session, remote, InputKey::Attack) == 1);
    REQUIRE(rejectedCount(session, hero, InputKey::Attack) == 0);
    const auto queued = eventIdentities(session);
    REQUIRE_FALSE(queued.empty());

    session.addConfirmedInput(1, 2, inputtest::dirInput(2, InputDirection::Left));
    session.flushPendingRollback();
    CHECK(session.stats().rollbacks == 2);
    CHECK(rejectedCount(session, hero, InputKey::Attack) == 0);
    CHECK(rejectedCount(session, remote, InputKey::Attack) == 1);
    CHECK(eventIdentities(session) == queued);
}

TEST_CASE("Rollback pending events retain pending events older than the rollback boundary")
{
    World world = makeWorld();
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    RollbackSession session(0, 2);
    session.setWorld(std::move(world));
    session.addLocalInput(1, inputtest::tapInput(0, InputKey::Attack));
    session.addLocalInput(3, inputtest::tapInput(0, InputKey::Dodge));
    REQUIRE(session.advanceTo(4));
    REQUIRE(rejectedCount(session, hero, InputKey::Attack) == 1);
    REQUIRE(rejectedCount(session, hero, InputKey::Dodge) == 1);
    const auto older = eventIdentities(session, 3);
    REQUIRE_FALSE(older.empty());

    session.addConfirmedInput(3, 0, PlayerInput{});
    session.flushPendingRollback();
    CHECK(session.stats().rollbacks == 1);
    CHECK(eventIdentities(session, 3) == older);
    CHECK(rejectedCount(session, hero, InputKey::Attack) == 1);
    CHECK(rejectedCount(session, hero, InputKey::Dodge) == 0);
}

TEST_CASE("Rollback pending events resync clears pending and delivered dedup history")
{
    World world = makeWorld();
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    const Entity remote = world.ecs().singleton<PlayerSlots>().entities.at(1);
    ByteBuffer initial;
    world.serialize(initial);
    RollbackSession session(0, 2);
    session.setWorld(std::move(world));
    session.addLocalInput(1, inputtest::tapInput(0, InputKey::Attack));
    REQUIRE(session.tick());
    REQUIRE(rejectedCount(session, hero, InputKey::Attack) == 1);
    session.clearEventsToPresent();
    session.addConfirmedInput(1, 1, inputtest::tapInput(1, InputKey::Attack));
    session.flushPendingRollback();
    REQUIRE(rejectedCount(session, remote, InputKey::Attack) == 1);

    initial.resetPosition();
    REQUIRE(session.resync(0, initial));
    CHECK(session.eventsToPresent().empty());
    CHECK(session.currentFrame() == 0);
    session.addLocalInput(1, inputtest::tapInput(0, InputKey::Attack));
    session.addConfirmedInput(1, 1, inputtest::tapInput(1, InputKey::Attack));
    REQUIRE(session.tick());
    CHECK(rejectedCount(session, hero, InputKey::Attack) == 1);
    CHECK(rejectedCount(session, remote, InputKey::Attack) == 1);
}

TEST_CASE("Rollback delivery extraction preserves ring reuse and reset probe ordering")
{
    World initial = makeWorld(3);
    ByteBuffer snapshot;
    initial.serialize(snapshot);
    const Entity hero = initial.ecs().singleton<PlayerSlots>().entities.at(0);
    const Entity remote = initial.ecs().singleton<PlayerSlots>().entities.at(1);
    RollbackSession session(0, 3, 4);
    RollbackSession reference(0, 3, 4);
    session.setWorld(initial.clone());
    reference.setWorld(initial.clone());
    for (uint64_t frame = 1; frame <= 10; ++frame)
    {
        for (uint32_t slot = 0; slot < 3; ++slot)
        {
            const auto input = slot == 0 && frame % 2 != 0 ? inputtest::tapInput(0, InputKey::Attack) : PlayerInput{};
            session.addConfirmedInput(frame, slot, input);
            reference.addConfirmedInput(frame, slot, input);
        }
        REQUIRE(session.tick());
        REQUIRE(reference.tick());
    }
    REQUIRE(rejectedCount(session, hero, InputKey::Attack) == 5);
    REQUIRE(session.eventsToPresent().front().frame == 1);
    const auto prefix = bytes(session.eventsToPresent());
    // 值复制拥有独立交付状态；副本消费和复位不改变原会话的旧前缀。
    RollbackSession copied = session;
    CHECK(&copied.eventsToPresent() != &session.eventsToPresent());
    CHECK(bytes(copied.eventsToPresent()) == prefix);
    copied.clearEventsToPresent();
    CHECK(bytes(session.eventsToPresent()) == prefix);
    copied.setWorld(initial.clone());
    copied.addLocalInput(1, inputtest::tapInput(0, InputKey::Attack));
    REQUIRE(copied.tick());
    CHECK(rejectedCount(copied, hero, InputKey::Attack) == 1);
    CHECK(bytes(session.eventsToPresent()) == prefix);
    session.addLocalInput(11, inputtest::tapInput(0, InputKey::Attack));
    reference.addLocalInput(11, inputtest::tapInput(0, InputKey::Dodge));
    REQUIRE(session.advanceTo(12));
    REQUIRE(reference.advanceTo(12));
    session.addConfirmedInput(11, 0, inputtest::tapInput(0, InputKey::Dodge));
    session.flushPendingRollback();
    CHECK(session.stats().rollbacks == 1);
    CHECK(bytes(session.eventsToPresent(), 11) == prefix);
    CHECK(bytes(session.eventsToPresent()) == bytes(reference.eventsToPresent()));
    CHECK(session.hash() == reference.hash());

    // 同帧先交付本地拒绝，再补入远端拒绝；第三槽修正不得重交付本地键。
    reference.clearEventsToPresent();
    reference.addConfirmedInput(11, 1, inputtest::tapInput(1, InputKey::Attack));
    reference.flushPendingRollback();
    REQUIRE(rejectedCount(reference, remote, InputKey::Attack) == 1);
    REQUIRE(rejectedCount(reference, hero, InputKey::Dodge) == 0);
    const auto queued = bytes(reference.eventsToPresent());
    reference.addConfirmedInput(11, 2, inputtest::dirInput(2, InputDirection::Left));
    reference.flushPendingRollback();
    CHECK(bytes(reference.eventsToPresent()) == queued);

    struct ProbeState
    {
        RollbackSession* session;
        std::vector<std::vector<uint8_t>> pending;
        std::vector<bool> boundaries;
        std::vector<uint64_t> current;
        std::vector<uint64_t> world;
        std::vector<uint64_t> confirmed;
        std::vector<uint64_t> rollbacks;
    } probe{&session, {}, {}, {}, {}, {}, {}};
    const auto observe = [](void* context, bool begin) {
        auto& state = *static_cast<ProbeState*>(context);
        state.pending.push_back(bytes(state.session->eventsToPresent()));
        state.boundaries.push_back(begin);
        state.current.push_back(state.session->currentFrame());
        state.world.push_back(state.session->world().frame());
        state.confirmed.push_back(state.session->confirmedFrame());
        state.rollbacks.push_back(state.session->stats().rollbacks);
    };
    const auto oldPending = bytes(session.eventsToPresent());
    session.setSnapshotProbe(&probe, observe);
    snapshot.resetPosition();
    REQUIRE(session.resync(0, snapshot));
    CHECK(probe.pending == std::vector<std::vector<uint8_t>>{oldPending, oldPending});
    CHECK(probe.boundaries == std::vector<bool>{true, false});
    CHECK(probe.current == std::vector<uint64_t>{0, 0});
    CHECK(probe.world == std::vector<uint64_t>{0, 0});
    CHECK(probe.confirmed == std::vector<uint64_t>{0, 0});
    CHECK(probe.rollbacks == std::vector<uint64_t>{1, 1});
    CHECK(session.eventsToPresent().empty());
    session.setSnapshotProbe(nullptr, nullptr);
    session.addLocalInput(1, inputtest::tapInput(0, InputKey::Attack));
    REQUIRE(session.tick());
    const auto beforeSetWorld = bytes(session.eventsToPresent());
    probe = {&session, {}, {}, {}, {}, {}, {}};
    session.setSnapshotProbe(&probe, observe);
    session.setWorld(initial.clone());
    CHECK(probe.pending == std::vector<std::vector<uint8_t>>{beforeSetWorld, beforeSetWorld});
    CHECK(probe.boundaries == std::vector<bool>{true, false});
    CHECK(probe.rollbacks == std::vector<uint64_t>{1, 1});
    CHECK(session.stats().rollbacks == 0);
    CHECK(session.eventsToPresent().empty());

    // begin 可替换回调和上下文；新的 end 还可清空待交付队列。
    session.setSnapshotProbe(nullptr, nullptr);
    session.addLocalInput(1, inputtest::tapInput(0, InputKey::Attack));
    REQUIRE(session.tick());
    struct SwapProbe
    {
        RollbackSession* session;
        std::vector<int>* trace;
        void* replacement;
        RollbackSession::SnapshotProbe callback;
    };
    std::vector<int> trace;
    SwapProbe end{&session, &trace, nullptr, nullptr};
    SwapProbe begin{&session, &trace, &end, [](void* context, bool isBegin) {
        auto& state = *static_cast<SwapProbe*>(context);
        CHECK_FALSE(isBegin);
        CHECK_FALSE(state.session->eventsToPresent().empty());
        state.trace->push_back(2);
        state.session->clearEventsToPresent();
    }};
    session.setSnapshotProbe(&begin, [](void* context, bool isBegin) {
        auto& state = *static_cast<SwapProbe*>(context);
        CHECK(isBegin);
        CHECK_FALSE(state.session->eventsToPresent().empty());
        state.trace->push_back(1);
        state.session->setSnapshotProbe(state.replacement, state.callback);
    });
    session.setWorld(initial.clone());
    CHECK(trace == std::vector<int>{1, 2});
    session.setSnapshotProbe(nullptr, nullptr);
    session.addLocalInput(1, inputtest::tapInput(0, InputKey::Attack));
    REQUIRE(session.tick());
    session.setSnapshotProbe(&begin, [](void* context, bool isBegin) {
        auto& state = *static_cast<SwapProbe*>(context);
        CHECK(isBegin);
        CHECK_FALSE(state.session->eventsToPresent().empty());
        state.trace->push_back(3);
        state.session->clearEventsToPresent();
        state.session->setSnapshotProbe(nullptr, nullptr);
    });
    snapshot.resetPosition();
    REQUIRE(session.resync(0, snapshot));
    CHECK(trace == std::vector<int>{1, 2, 3});
    CHECK(session.eventsToPresent().empty());
}

TEST_CASE("Rollback pending events retract a predicted portal transfer branch")
{
    World world = makeWorld(1, 2010101);
    for (uint64_t frame = 1; frame <= 8; ++frame)
    {
        FrameInput input;
        input.frame = frame;
        REQUIRE(world.tick(input));
    }
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    auto& room = world.ecs().singleton<mugen::sim::RoomState>();
    room.victory = true;
    room::rules::openPortals(world);
    Entity portal;
    int32_t destination = 0;
    world.ecs().each<PortalStateComponent>([&](Entity entity, const PortalStateComponent& state) {
        if (portal == Entity{} && state.roomId > 0)
        {
            portal = entity;
            destination = state.roomId;
        }
    });
    REQUIRE(portal != Entity{});
    REQUIRE(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
    world.ecs().get<TransformComponent>(hero).position = {"1450"_fx, {}, "130"_fx};
    runHitbox(world);
    RollbackSession reference(0, 1);
    RollbackSession predicted(0, 1);
    reference.setWorld(world.clone());
    predicted.setWorld(std::move(world));
    // 只有第一批按 Presented 确认。第二批停在 Preparing，跨过纠错边界仍须保留。
    for (auto* session : {&reference, &predicted})
    {
        session->addConfirmedInput(session->currentFrame() + 1, 0, inputtest::tapInput(0, InputKey::Attack));
        REQUIRE(session->tick());
        REQUIRE(rejectedCount(*session, hero, InputKey::Attack) == 1);
        session->clearEventsToPresent();
        REQUIRE(session->eventsToPresent().empty());
        session->addConfirmedInput(session->currentFrame() + 1, 0, inputtest::tapInput(0, InputKey::Dodge));
        REQUIRE(session->tick());
        REQUIRE(rejectedCount(*session, hero, InputKey::Dodge) == 1);
    }
    const auto prefix = bytes(predicted.eventsToPresent());
    const auto origin = view::readMapPresentation(reference.world());
    REQUIRE(origin.roomId == 2010101);
    const uint64_t start = predicted.currentFrame() + 1;
    const uint64_t end = start + 39;
    // F 帧两条分支都有拒绝事件，纠错必须重新收集一次，随后仅预测分支进门。
    const auto authority = [start](uint64_t frame) {
        const auto input = frame == start ? inputtest::tapInput(0, InputKey::Attack, InputDirection::Left)
                                          : inputtest::dirInput(0, InputDirection::Left);
        return inputtest::frameWith(frame, input);
    };
    predicted.addLocalInput(start, inputtest::tapInput(0, InputKey::Attack, InputDirection::Right));
    for (uint64_t frame = start; frame <= end; ++frame)
        REQUIRE(reference.addConfirmedFrame(authority(frame)));
    REQUIRE(reference.advanceTo(end));
    REQUIRE(predicted.advanceTo(end));
    const auto entry = view::readMapPresentation(predicted.world());
    REQUIRE(entry.roomId == destination);
    REQUIRE(entry.enteredFrame >= start);
    REQUIRE(entry.enteredFrame <= end);
    REQUIRE(rejectedCount(predicted, hero, InputKey::Attack) == 1);
    REQUIRE(bytes(predicted.eventsToPresent(), start) == prefix);
    REQUIRE(eventIdentities(predicted) != eventIdentities(reference));

    World baseline;
    REQUIRE(predicted.copyWorldAt(start - 1, baseline));
    REQUIRE(baseline.hash() == reference.hashAt(start - 1));
    for (uint64_t frame = start; frame <= end; ++frame)
        REQUIRE(predicted.addConfirmedFrame(authority(frame)));

    // 保存下一帧的起点时可观察 F-1 至 N-1 的真实待交付批次，N 在重推返回后读取。
    struct PendingProbe
    {
        const RollbackSession& session;
        std::vector<std::vector<uint8_t>> batches;
    } probe{predicted, {}};
    predicted.setSnapshotProbe(&probe, [](void* context, bool begin) {
        auto& state = *static_cast<PendingProbe*>(context);
        if (begin)
            state.batches.push_back(bytes(state.session.eventsToPresent()));
    });
    REQUIRE(predicted.flushPendingRollback());
    predicted.setSnapshotProbe(nullptr, nullptr);
    probe.batches.push_back(bytes(predicted.eventsToPresent()));
    REQUIRE(predicted.stats().rollbacks == 1);
    REQUIRE(predicted.stats().resimFrames == end - start + 1);
    REQUIRE(predicted.currentFrame() == end);
    REQUIRE(probe.batches.size() == end - start + 2);
    CHECK(probe.batches.front() == prefix);
    CHECK(rejectedCount(predicted, hero, InputKey::Attack) == 1);
    for (uint64_t frame = start - 1; frame <= end; ++frame)
    {
        CAPTURE(frame);
        World actual, expected;
        REQUIRE(predicted.copyWorldAt(frame, actual));
        REQUIRE(reference.copyWorldAt(frame, expected));
        CHECK(actual.frame() == frame);
        CHECK(actual.hash() == expected.hash());
        CHECK(predicted.hashAt(frame) == reference.hashAt(frame));
        CHECK(view::playerEntity(actual, 0) == hero);
        CHECK(actual.ecs().singleton<mugen::sim::RoomState>().transferRoom == 0);
        CHECK(view::readMapPresentation(expected) == origin);
        CHECK(view::readMapPresentation(actual) == origin);
        CHECK(bytes(view::worldEvents(actual)) == bytes(view::worldEvents(expected)));
        CHECK(probe.batches[frame - (start - 1)] == bytes(reference.eventsToPresent(), frame + 1));
    }
}
