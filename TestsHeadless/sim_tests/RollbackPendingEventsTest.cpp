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

TEST_CASE("Rollback pending events retract a predicted portal transfer branch")
{
    World world = makeWorld(1, 2010101);
    for (uint64_t frame = 1; frame <= 8; ++frame)
    {
        FrameInput input;
        input.frame = frame;
        world.tick(input);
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
    const uint64_t start = predicted.currentFrame() + 1;
    predicted.addLocalInput(start, inputtest::dirInput(0, InputDirection::Right));
    reference.addConfirmedInput(start, 0, inputtest::dirInput(0, InputDirection::Left));
    REQUIRE(predicted.advanceTo(start + 39));
    REQUIRE(reference.advanceTo(start + 39));
    REQUIRE(predicted.world().ecs().singleton<mugen::sim::RoomState>().roomId == destination);
    REQUIRE(reference.world().ecs().singleton<mugen::sim::RoomState>().roomId == 2010101);
    REQUIRE_FALSE(predicted.eventsToPresent().empty());
    REQUIRE(eventIdentities(predicted) != eventIdentities(reference));

    predicted.addConfirmedInput(start, 0, inputtest::dirInput(0, InputDirection::Left));
    predicted.flushPendingRollback();
    CHECK(predicted.stats().rollbacks == 1);
    CHECK(predicted.hash() == reference.hash());
    CHECK(eventIdentities(predicted) == eventIdentities(reference));
}
