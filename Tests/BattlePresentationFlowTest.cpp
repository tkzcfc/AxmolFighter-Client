#include "doctest/doctest.h"

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/sim/World.h"
#    include "mugen/sim/present/PresentationEvent.h"
#    include "ui/battle/LocalPresentationBatch.h"

namespace
{
using gameui::LocalPresentationBatch;
using gameui::PresentationAck;
using gameui::gameplayFrozenAfterPublish;
using mugen::sim::PresentationEvent;
using mugen::sim::PresentationEvents;
using mugen::sim::Sound;
using mugen::sim::World;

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
