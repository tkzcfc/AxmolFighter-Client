#include "BuffTestSupport.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/role/RoleFsmRules.h"
#include "mugen/sim/room/RoomWarning.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// Copies keep observations independent of admissions, transitions and nested callbacks.
BuffInstance observed(World& world, Entity holder, int32_t id)
{
    REQUIRE(world.ecs().alive(holder));
    REQUIRE(findBuff(world, holder, id) != nullptr);
    return *findBuff(world, holder, id);
}

// Harness actors have no Intent: this drives the typed consumer, not natural combat.
void transitionTo(World& world, Entity holder, RoleStateId state)
{
    role::rules::transition(world, holder, world.ecs().get<RoleStateComponent>(holder), state);
    CHECK(world.ecs().get<RoleStateComponent>(holder).state == state);
}

Predicate hasBuffPredicate(int32_t id)
{
    Predicate pred;
    pred.kind = PredKind::HasBuff;
    pred.id = id;
    pred.minStacks = -1;
    return pred;
}

// Layer and resource effects distinguish actual child work from parent bookkeeping.
BuffDef countedChild()
{
    auto def = makeBuff(nextBuffId());
    def.admission.target = 1;
    def.admission.resetType = 4;
    def.admission.addType = 1;
    def.lifecycle.times = -1;
    def.persistent.push_back(flagOp(BuffFlag::Silence));
    def.onEnter.push_back(resourceOp(ResourceId::Ep, constVal("-2"_fx)));
    def.onExit.push_back(resourceOp(ResourceId::Mp, constVal("-3"_fx)));
    return def;
}

BuffDef watchParent(int32_t marker, int32_t child, WatchMode mode)
{
    auto def = makeBuff(nextBuffId());
    def.lifecycle.times = -1;
    BuffOp watch;
    watch.kind = BuffOpKind::Watch;
    watch.watch = mode;
    watch.predicates = {hasBuffPredicate(marker)};
    watch.ids = {child};
    def.watch.push_back(watch);
    return def;
}

BuffDef timerParent(StateKind category, Fixed threshold, std::vector<int32_t> children)
{
    auto def = makeBuff(nextBuffId());
    def.admission.target = 1;
    def.lifecycle.times = -1;
    BuffOp timer;
    timer.kind = BuffOpKind::StateTimer;
    timer.state = category;
    timer.value = constVal(threshold);
    timer.ids = std::move(children);
    def.watch.push_back(timer);
    return def;
}

AbilityDef listener(TriggerPoint point)
{
    AbilityDef def;
    def.id = nextAbilityId();
    def.events = {point};
    def.probability = "100"_fx;
    def.intervalSec = "-1"_fx;
    return def;
}

BuffOp applyTo(ApplyTo target, int32_t child)
{
    BuffOp op;
    op.kind = BuffOpKind::Apply;
    op.to = target;
    op.ids = {child};
    return op;
}

std::vector<uint8_t> serialized(const World& world)
{
    ByteBuffer bytes;
    world.serialize(bytes);
    return {bytes.data(), bytes.data() + bytes.len()};
}

void checkContinuation(const World& expected, const World& actual)
{
    CHECK(actual.frame() == expected.frame());
    CHECK(actual.hash() == expected.hash());
    CHECK(hashCanonical(actual.ecs().singleton<RngState>()) ==
          hashCanonical(expected.ecs().singleton<RngState>()));
    CHECK(serialized(actual) == serialized(expected));
}
}  // namespace

TEST_CASE("buff state timer/watch: Watch truth and Latched versus Edge child work bypass generic conditions")
{
    WatchMode mode = WatchMode::Latched;
    SUBCASE("Latched changes installed state only") {}
    SUBCASE("Edge acts on every eligible true or false update") { mode = WatchMode::Edge; }
    SUBCASE("one predicate result commits all children even when the first removes the predicate fact")
    {
        Harness h;
        h.setTickSeconds(1);
        const int32_t marker = h.add(makeBuff(nextBuffId()));
        auto first = countedChild();
        BuffOp removeMarker;
        removeMarker.kind = BuffOpKind::Remove;
        removeMarker.by = RemoveBy::Id;
        removeMarker.ids = {marker};
        first.onEnter.push_back(removeMarker);
        const int32_t firstId = h.add(first);
        const int32_t secondId = h.add(countedChild());
        auto def = watchParent(marker, firstId, WatchMode::Latched);
        def.watch.front().ids = {firstId, secondId};
        const int32_t parent = h.add(def);
        h.admit(marker);
        h.admit(parent);
        h.tickBuff();
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, marker));
        CHECK(stackOf(h.world, h.self, firstId) == 1);
        CHECK(stackOf(h.world, h.self, secondId) == 1);
        CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "996"_fx);
        h.tickBuff();
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, firstId));
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, secondId));
        CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "94"_fx);
        return;
    }
    Harness h;
    h.setTickSeconds(1);
    const int32_t marker = h.add(makeBuff(nextBuffId()));
    const int32_t child = h.add(countedChild());
    auto def = watchParent(marker, child, mode);
    Predicate never;
    never.kind = PredKind::Misc;
    never.subKind = static_cast<int32_t>(MiscCheck::Never);
    def.activation.conditions = {never};
    def.onTick.push_back(resourceOp(ResourceId::Ep, constVal("-100"_fx)));
    const int32_t parent = h.add(def);
    h.admit(marker);
    h.admit(parent);
    const uint32_t serial = observed(h.world, h.self, parent).serial;
    REQUIRE(observed(h.world, h.self, parent).active);
    REQUIRE_FALSE(buff::rules::hasBuff(h.world, h.self, child));

    h.tickBuff();
    CHECK(stackOf(h.world, h.self, child) == 1);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "998"_fx);
    CHECK(hasFlag(h.world, h.self, ExtraState::Silence));
    h.tickBuff();
    CHECK(stackOf(h.world, h.self, child) == (mode == WatchMode::Edge ? 2 : 1));
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep ==
          (mode == WatchMode::Edge ? "996"_fx : "998"_fx));

    // The predicate fact changes through public admission/removal, never config mutation.
    h.remove(marker);
    h.tickBuff();
    CHECK(stackOf(h.world, h.self, child) == (mode == WatchMode::Edge ? 1 : 0));
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "97"_fx);
    h.tickBuff();
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp ==
          (mode == WatchMode::Edge ? "94"_fx : "97"_fx));
    CHECK_FALSE(hasFlag(h.world, h.self, ExtraState::Silence));

    h.admit(child);
    REQUIRE(stackOf(h.world, h.self, child) == 1);
    const Fixed before = h.world.ecs().get<HealthComponent>(h.self).mp;
    h.tickBuff();
    CHECK(stackOf(h.world, h.self, child) == (mode == WatchMode::Edge ? 0 : 1));
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp ==
          before - (mode == WatchMode::Edge ? "3"_fx : Fixed{}));
    CHECK(observed(h.world, h.self, parent).serial == serial);
    CHECK(observed(h.world, h.self, parent).active);
}

TEST_CASE("buff state timer/watch: base eligibility gates Watch and timers without swallowing acquired pending retry")
{
    enum class Gate { Eligible, Inactive, Dead, DeadAllowed, LinkedDeath, Finite, Duration, Interval, InnerCd,
                      Warning, Hitstop, PendingSummon };
    Gate gate = Gate::Eligible;
    SUBCASE("eligible infinite-times control") {}
    SUBCASE("event-inactive becomes eligible through AfterHit") { gate = Gate::Inactive; }
    SUBCASE("dead holder with ordinary addType") { gate = Gate::Dead; }
    SUBCASE("dead holder with addType one remains eligible") { gate = Gate::DeadAllowed; }
    SUBCASE("addType two retires on applicator death") { gate = Gate::LinkedDeath; }
    SUBCASE("finite positive times are not ONCE_UPDATE") { gate = Gate::Finite; }
    SUBCASE("duration-only expiry is not ONCE_UPDATE") { gate = Gate::Duration; }
    SUBCASE("interval gate has a later eligible update") { gate = Gate::Interval; }
    SUBCASE("inner CD is obtained by an actual first update") { gate = Gate::InnerCd; }
    SUBCASE("warning blocks roles but not effect holders") { gate = Gate::Warning; }
    SUBCASE("ordinary hitstop does not freeze Buff updates") { gate = Gate::Hitstop; }
    SUBCASE("acquired pending factory link retries outside interval early return") { gate = Gate::PendingSummon; }
    Harness h;
    h.setTickSeconds(1);
    const int32_t marker = h.add(makeBuff(nextBuffId()));
    const int32_t child = h.add(countedChild());
    auto timerChildDef = makeBuff(nextBuffId());
    timerChildDef.admission.target = 1;
    timerChildDef.admission.addType = 1;
    timerChildDef.lifecycle.times = -1;
    timerChildDef.persistent.push_back(flagOp(BuffFlag::Stealth));
    const int32_t timerChild = h.add(timerChildDef);
    BuffOp timer;
    timer.kind = BuffOpKind::StateTimer;
    timer.state = StateKind::GetUp;
    timer.value = constVal(kLogicDtMs / "1000"_fx);
    timer.ids = {timerChild};
    auto controlDef = watchParent(marker, child, WatchMode::Edge);
    controlDef.watch.push_back(timer);
    const int32_t control = h.add(controlDef);
    auto def = watchParent(marker, child, WatchMode::Edge);
    def.watch.push_back(timer);
    if (gate == Gate::Inactive)
    {
        def.lifecycle.executeType = 3;
        def.activation.beginOn = TriggerPoint::AfterHit;
        def.activation.latchOn = static_cast<int32_t>(BuffHook::Begin);
    }
    if (gate == Gate::DeadAllowed)
        def.admission.addType = 1;
    if (gate == Gate::LinkedDeath)
        def.admission.addType = 2;
    if (gate == Gate::Finite)
        def.lifecycle.times = 3;
    if (gate == Gate::Duration)
    {
        def.lifecycle.times = 0;
        def.lifecycle.intervalSec = "2"_fx;
    }
    if (gate == Gate::Interval)
        def.lifecycle.intervalSec = "2"_fx;
    if (gate == Gate::InnerCd)
        def.lifecycle.innerCdSec = "3"_fx;
    if (gate == Gate::PendingSummon)
    {
        def.lifecycle.intervalSec = "10"_fx;
        def.persistent.push_back(statOp(BuffStat::AvoidHurt, constVal("0.2"_fx), true));
        BuffOp link;
        link.kind = BuffOpKind::SummonLink;
        link.summonRoleId = 310348;
        def.persistent.push_back(link);
    }
    const int32_t parent = h.add(def);
    Entity source = h.self;
    if (gate == Gate::LinkedDeath)
        source = spawnActor(h.world, 1, 2, 4);
    BuffContext admission;
    admission.applicator = source;
    h.admit(marker);
    h.admitTo(h.other, marker);
    h.admitTo(h.other, control);
    h.admit(parent, admission);
    const uint32_t serial = observed(h.world, h.self, parent).serial;
    REQUIRE(observed(h.world, h.self, parent).applicator == source);
    transitionTo(h.world, h.self, RoleStateId::GetUp);
    transitionTo(h.world, h.other, RoleStateId::GetUp);
    const auto checkCounts = [&](int32_t own, int32_t other) {
        CHECK(stackOf(h.world, h.self, child) == own);
        CHECK(stackOf(h.world, h.other, child) == other);
        CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "1000"_fx - Fixed::fromInt(2 * own));
        CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == "1000"_fx - Fixed::fromInt(2 * other));
        CHECK(buff::rules::hasBuff(h.world, h.self, timerChild) == (own > 0));
        CHECK(buff::rules::hasBuff(h.world, h.other, timerChild) == (other > 0));
        CHECK(hasFlag(h.world, h.self, ExtraState::Stealth) == (own > 0));
        CHECK(hasFlag(h.world, h.other, ExtraState::Stealth) == (other > 0));
    };

    switch (gate)
    {
    case Gate::Eligible:
        h.tickBuff();
        checkCounts(1, 1);
        h.tickBuff();
        checkCounts(2, 2);
        break;
    case Gate::Inactive:
        REQUIRE_FALSE(observed(h.world, h.self, parent).active);
        h.tickBuff();
        checkCounts(0, 1);
        h.fire(TriggerPoint::AfterHit);
        REQUIRE(observed(h.world, h.self, parent).active);
        h.tickBuff();
        checkCounts(1, 2);
        break;
    case Gate::Dead:
    case Gate::DeadAllowed:
        health::rules::applyDelta(h.world, h.self, "-10000"_fx, HpCause::Cost, h.other, {});
        REQUIRE(h.world.ecs().get<HealthComponent>(h.self).dead);
        h.tickBuff();
        checkCounts(gate == Gate::DeadAllowed ? 1 : 0, 1);
        CHECK(observed(h.world, h.self, parent).serial == serial);
        break;
    case Gate::LinkedDeath:
        REQUIRE(observed(h.world, h.self, parent).latched);
        health::rules::applyDelta(h.world, source, "-10000"_fx, HpCause::Cost, h.other, {});
        REQUIRE(h.world.ecs().get<HealthComponent>(source).dead);
        h.tickBuff();
        checkCounts(0, 1);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, parent));
        CHECK(eventCount(h.world, BuffPhase::Removed, parent) == 1);
        break;
    case Gate::Finite:
        h.tickBuff();
        checkCounts(0, 1);
        REQUIRE(buff::rules::hasBuff(h.world, h.self, parent));
        h.tickBuff();
        checkCounts(0, 2);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, parent));
        break;
    case Gate::Duration:
        h.tickBuff();
        checkCounts(0, 1);
        h.tickBuff();
        checkCounts(0, 2);
        h.tickBuff();
        checkCounts(0, 3);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, parent));
        break;
    case Gate::Interval:
        h.tickBuff();
        checkCounts(0, 1);
        h.tickBuff();
        checkCounts(0, 2);
        h.tickBuff();
        checkCounts(1, 3);
        break;
    case Gate::InnerCd:
        h.tickBuff();
        checkCounts(1, 1);
        h.tickBuff();
        checkCounts(1, 2);
        h.tickBuff();
        checkCounts(1, 3);
        h.tickBuff();
        checkCounts(2, 4);
        break;
    case Gate::Warning:
        // The existing role gate is the warning; hitstop is deliberately a separate positive control.
        h.world.ecs().get<IdentityComponent>(h.other).kind = SpawnKind::Effect;
        {
            auto& warning = h.world.ecs().singleton<sim::RoomState>().warning;
            warning.phase = BossWarningPhase::BossBlocking;
            warning.startFrame = h.world.frame();
            warning.durationFrames = 2;
        }
        h.tickWorld();
        REQUIRE(room::rules::bossWarningBlocking(h.world));
        checkCounts(0, 1);
        h.tickWorld();
        checkCounts(0, 2);
        h.tickWorld();
        REQUIRE_FALSE(room::rules::bossWarningBlocking(h.world));
        checkCounts(1, 3);
        break;
    case Gate::Hitstop:
        h.world.ecs().get<PauseComponent>(h.self).freezeMs = "1000"_fx;
        h.tickWorld();
        REQUIRE(h.world.ecs().get<PauseComponent>(h.self).paused);
        checkCounts(1, 1);
        h.tickWorld();
        REQUIRE(h.world.ecs().get<PauseComponent>(h.self).paused);
        checkCounts(2, 2);
        break;
    case Gate::PendingSummon:
    {
        // Synthetic acquisition plus a real factory candidate is not a natural grant-chain proof.
        REQUIRE(observed(h.world, h.self, parent).active);
        REQUIRE(observed(h.world, h.self, parent).latched);
        REQUIRE(observed(h.world, h.self, parent).boundSummon.value == 0);
        REQUIRE_FALSE(observed(h.world, h.self, parent).summonByeFired);
        REQUIRE(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::AvoidHurt)) == "0.2"_fx);
        auto& avatar = *AvatarAssetCache::getInstance();
        if (!avatar.isLoaded())
            REQUIRE(avatar.load("/mugen/config/avatar.bin"));
        REQUIRE(conf::Config::instance().find<RoleDef>(310348) != nullptr);
        SpawnRequest request;
        request.kind = SpawnKind::Role;
        request.configId = 310348;
        request.owner = h.self;
        request.level = 1;
        request.camp = static_cast<int32_t>(h.world.ecs().get<IdentityComponent>(h.self).camp);
        request.lifetimeMs = 1000000;
        request.position.x = "1000"_fx;
        const Entity summoned = life::rules::materialize(h.world, request, SpawnStage::Lifecycle);
        REQUIRE(h.world.ecs().alive(summoned));
        REQUIRE(h.world.ecs().get<IdentityComponent>(summoned).kind == SpawnKind::Role);
        REQUIRE(h.world.ecs().get<IdentityComponent>(summoned).roleType == EntityRoleType::kSummon);
        REQUIRE(h.world.ecs().get<IdentityComponent>(summoned).owner == h.self);
        REQUIRE(h.world.ecs().get<IdentityComponent>(summoned).configId == request.configId);
        REQUIRE(h.world.ecs().get<HealthComponent>(summoned).hp > Fixed{});
        REQUIRE(h.world.ecs().get<SummonComponent>(summoned).remainingMs > Fixed{});
        h.tickWorld();
        checkCounts(0, 1);
        CHECK(observed(h.world, h.self, parent).serial == serial);
        CHECK(observed(h.world, h.self, parent).interval < "10"_fx);
        CHECK(observed(h.world, h.self, parent).boundSummon == summoned);
        CHECK_FALSE(observed(h.world, h.self, parent).summonByeFired);
        CHECK(h.world.ecs().get<BuffListComponent>(summoned).summonDeathHook.holder == h.self);
        CHECK(h.world.ecs().get<BuffListComponent>(summoned).summonDeathHook.serial == serial);
        CHECK(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::AvoidHurt)) == "0.2"_fx);
        // Normal frames consume birth facts; there is no explicit reclamation in this fixture.
        h.tickWorld();
        checkCounts(0, 2);
        CHECK(observed(h.world, h.self, parent).boundSummon == summoned);
        break;
    }
    }
}

TEST_CASE("buff state timer/watch: configured 600 and 601 use packed seven-second thresholds and children")
{
    int32_t parent = 600;
    int32_t child = 204;
    StateKind category = StateKind::HitFly;
    RoleStateId state = RoleStateId::HitUp;
    SUBCASE("configured Fly 600 to 204") {}
    SUBCASE("configured Repel 601 to 205")
    {
        parent = 601;
        child = 205;
        category = StateKind::HitRepel;
        state = RoleStateId::Hit;
    }
    Harness h;
    h.setTickSeconds(1);
    const BuffDef packed = conf::Config::instance().get<BuffDef>(parent);
    REQUIRE(packed.status == LowerStatus::Lowered);
    REQUIRE(packed.admission.ruleId == 500);
    REQUIRE(packed.lifecycle.times == -1);
    REQUIRE(packed.watch.size() == 1);
    REQUIRE(packed.watch.front().kind == BuffOpKind::StateTimer);
    REQUIRE(packed.watch.front().state == category);
    REQUIRE(packed.watch.front().value.kind == ValueKind::Const);
    REQUIRE(packed.watch.front().value.a == "7"_fx);
    REQUIRE(packed.watch.front().f0 == Fixed{});
    REQUIRE(packed.watch.front().ids == std::vector<int32_t>{child});
    REQUIRE(conf::Config::instance().get<BuffDef>(child).admission.target == 1);

    // Packed consumer input, not evidence that an ordinary gameplay source grants these rows.
    h.admit(parent);
    const uint32_t serial = observed(h.world, h.self, parent).serial;
    transitionTo(h.world, h.self, state);
    for (int second = 1; second <= 6; ++second)
    {
        CAPTURE(second);
        h.tickBuff();
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        CHECK(eventCount(h.world, BuffPhase::Added, child) == 0);
        CHECK(observed(h.world, h.self, parent).serial == serial);
    }
    h.tickBuff();
    REQUIRE(buff::rules::hasBuff(h.world, h.self, child));
    CHECK(observed(h.world, h.self, child).applicator == h.self);
    CHECK(eventCount(h.world, BuffPhase::Added, child) == 1);
    h.tickBuff(14);
    CHECK(observed(h.world, h.self, parent).serial == serial);
    CHECK(h.world.ecs().get<RoleStateComponent>(h.self).state == state);
    // tickBuff has no FrameEnd flush; a short-lived real child need not still be present.
    CHECK(eventCount(h.world, BuffPhase::Added, child) == 1);
}

TEST_CASE("buff state timer/watch: typed category histories preserve reset refresh and real rearm boundaries")
{
    enum class History { Repel, Fly, GetUp, Unrelated, Late, Refresh, LayerExit };
    History history = History::Repel;
    SUBCASE("Hit to HitSwitch preserves unfinished Repel time") {}
    SUBCASE("HitUp to HitDown preserves unfinished Fly time") { history = History::Fly; }
    SUBCASE("GetUp and same-state no-op preserve unfinished time") { history = History::GetUp; }
    SUBCASE("unrelated Idle Start resets unfinished time") { history = History::Unrelated; }
    SUBCASE("late admission and same-state no-op wait for a real matching Start") { history = History::Late; }
    SUBCASE("reset-zero refresh preserves progress but removal and readmission do not") { history = History::Refresh; }
    SUBCASE("a nonfinal layer Exit does not fabricate a Start or reset progress") { history = History::LayerExit; }
    Harness h;
    h.setTickSeconds(1);
    const int32_t child = h.add(countedChild());
    const StateKind category = history == History::Fly ? StateKind::HitFly :
                               history == History::GetUp ? StateKind::GetUp : StateKind::HitRepel;
    const RoleStateId first = history == History::Fly ? RoleStateId::HitUp :
                              history == History::GetUp ? RoleStateId::GetUp : RoleStateId::Hit;
    const RoleStateId next = history == History::Fly ? RoleStateId::HitDown :
                             history == History::GetUp ? RoleStateId::GetUp : RoleStateId::HitSwitch;
    auto def = timerParent(category, "4"_fx, {child});
    if (history == History::LayerExit)
        def.admission.resetType = 4;
    const int32_t parent = h.add(def);
    if (history == History::Late)
        transitionTo(h.world, h.self, first);
    h.admit(parent);
    const uint32_t serial = observed(h.world, h.self, parent).serial;
    REQUIRE_FALSE(buff::rules::hasBuff(h.world, h.self, child));

    switch (history)
    {
    case History::Repel:
    case History::Fly:
    case History::GetUp:
        transitionTo(h.world, h.self, first);
        h.tickBuff(3);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        transitionTo(h.world, h.self, next);
        h.tickBuff();
        REQUIRE(stackOf(h.world, h.self, child) == 1);
        h.tickBuff(8);
        CHECK(stackOf(h.world, h.self, child) == 1);
        CHECK(eventCount(h.world, BuffPhase::Added, child) == 1);
        break;
    case History::Unrelated:
        transitionTo(h.world, h.self, first);
        h.tickBuff(3);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        transitionTo(h.world, h.self, RoleStateId::Idle);
        h.tickBuff(2);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        transitionTo(h.world, h.self, first);
        h.tickBuff(3);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        h.tickBuff();
        REQUIRE(stackOf(h.world, h.self, child) == 1);
        break;
    case History::Late:
    {
        h.tickBuff(4);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        const size_t events = h.world.ecs().singleton<EventQueue<StateEvent>>().items.size();
        transitionTo(h.world, h.self, first);
        CHECK(h.world.ecs().singleton<EventQueue<StateEvent>>().items.size() == events);
        h.tickBuff(4);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        transitionTo(h.world, h.self, next);
        h.tickBuff(3);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        h.tickBuff();
        REQUIRE(stackOf(h.world, h.self, child) == 1);
        h.tickBuff(8);
        CHECK(stackOf(h.world, h.self, child) == 1);
        transitionTo(h.world, h.self, first);
        h.tickBuff(3);
        CHECK(stackOf(h.world, h.self, child) == 1);
        h.tickBuff();
        CHECK(stackOf(h.world, h.self, child) == 2);
        CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "996"_fx);
        break;
    }
    case History::Refresh:
        transitionTo(h.world, h.self, first);
        h.tickBuff(3);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        h.admit(parent);
        REQUIRE(observed(h.world, h.self, parent).serial == serial);
        REQUIRE(observed(h.world, h.self, parent).stacks == 1);
        h.tickBuff();
        REQUIRE(stackOf(h.world, h.self, child) == 1);
        h.remove(parent);
        REQUIRE_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        CHECK_FALSE(hasFlag(h.world, h.self, ExtraState::Silence));
        CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "97"_fx);
        h.admit(parent);
        REQUIRE(observed(h.world, h.self, parent).serial != serial);
        h.tickBuff(4);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        transitionTo(h.world, h.self, next);
        h.tickBuff(3);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        h.tickBuff();
        CHECK(stackOf(h.world, h.self, child) == 1);
        CHECK(eventCount(h.world, BuffPhase::Added, child) == 2);
        break;
    case History::LayerExit:
        h.admit(parent);
        REQUIRE(observed(h.world, h.self, parent).stacks == 2);
        transitionTo(h.world, h.self, first);
        h.tickBuff(3);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        buff::rules::removeRule(h.world, h.self, parent, false);
        REQUIRE(observed(h.world, h.self, parent).serial == serial);
        REQUIRE(observed(h.world, h.self, parent).stacks == 1);
        h.tickBuff();
        CHECK(stackOf(h.world, h.self, child) == 1);
        break;
    }
    REQUIRE(buff::rules::hasBuff(h.world, h.self, child));
    CHECK(observed(h.world, h.self, child).applicator == h.self);
    CHECK(hasFlag(h.world, h.self, ExtraState::Silence));
}

TEST_CASE("buff state timer/watch: general End admission sees typed Start while Start admission waits")
{
    bool fromEnd = true;
    SUBCASE("general End callback admits before typed Start") {}
    SUBCASE("general Start callback admits after typed Start") { fromEnd = false; }
    Harness h;
    h.setTickSeconds(1);
    const int32_t child = h.add(countedChild());
    const int32_t parent = h.add(timerParent(StateKind::GetUp, "2"_fx, {child}));
    auto ability = listener(fromEnd ? TriggerPoint::BehaviorStateEnd : TriggerPoint::BehaviorStateStart);
    ability.ops.push_back(applyTo(ApplyTo::Self, parent));
    ability.ops.push_back(resourceOp(ResourceId::Ep, constVal("-1"_fx)));
    const int32_t abilityId = h.addAbility(ability);
    buff::rules::admitAbility(h.world, h.self, abilityId);
    REQUIRE_FALSE(buff::rules::hasBuff(h.world, h.self, parent));
    transitionTo(h.world, h.self, RoleStateId::GetUp);
    const uint32_t serial = observed(h.world, h.self, parent).serial;
    REQUIRE(observed(h.world, h.self, parent).active);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "999"_fx);
    h.tickBuff();
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
    h.tickBuff();
    CHECK(buff::rules::hasBuff(h.world, h.self, child) == fromEnd);
    if (!fromEnd)
    {
        transitionTo(h.world, h.self, RoleStateId::GetUp);
        h.tickBuff(2);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "999"_fx);
        transitionTo(h.world, h.self, RoleStateId::Idle);
        transitionTo(h.world, h.self, RoleStateId::GetUp);
        REQUIRE(observed(h.world, h.self, parent).serial == serial);
        h.tickBuff();
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        h.tickBuff();
        CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "995"_fx);
    }
    REQUIRE(stackOf(h.world, h.self, child) == 1);
    CHECK(eventCount(h.world, BuffPhase::Added, child) == 1);
    CHECK(observed(h.world, h.self, parent).serial == serial);
}

TEST_CASE("buff state timer/watch: children precede broadcast neutral Ability-only category pulses")
{
    StateKind category = StateKind::GetUp;
    RoleStateId state = RoleStateId::GetUp;
    TriggerPoint point = TriggerPoint::GetUp;
    SUBCASE("GetUp pulse") {}
    SUBCASE("Repel pulse")
    {
        category = StateKind::HitRepel;
        state = RoleStateId::HitSwitch;
        point = TriggerPoint::HitRepel;
    }
    SUBCASE("Fly pulse includes HitDown")
    {
        category = StateKind::HitFly;
        state = RoleStateId::HitDown;
        point = TriggerPoint::HitFly;
    }
    Harness h;
    h.setTickSeconds(1);
    auto childDef = countedChild();
    BuffOp enterCrazy;
    enterCrazy.kind = BuffOpKind::EnterCrazy;
    childDef.onEnter.push_back(enterCrazy);
    const int32_t child = h.add(childDef);
    auto targetChildDef = makeBuff(nextBuffId());
    targetChildDef.admission.target = 1;
    targetChildDef.onEnter.push_back(resourceOp(ResourceId::Ep, constVal("-19"_fx)));
    const int32_t targetChild = h.add(targetChildDef);

    Predicate crazy;
    crazy.kind = PredKind::HasFlag;
    crazy.id = static_cast<int32_t>(BuffFlag::Crazy);
    crazy.sourceId = 3;
    auto first = listener(point);
    first.conditions = {crazy};
    first.ops.push_back(resourceOp(ResourceId::Mp, constVal("-3"_fx)));
    const int32_t firstId = h.addAbility(first);
    auto second = listener(point);
    second.conditions = {crazy};
    second.ops.push_back(resourceOp(ResourceId::Ep, constVal("-5"_fx)));
    const int32_t secondId = h.addAbility(second);
    auto critical = listener(point);
    critical.events.push_back(TriggerPoint::AfterHit);
    Predicate crit;
    crit.kind = PredKind::Event;
    crit.subKind = static_cast<int32_t>(EventCheck::AbilityCrit);
    crit.sourceId = 1;
    critical.conditions = {crit};
    critical.ops.push_back(resourceOp(ResourceId::Ep, constVal("-17"_fx)));
    const int32_t criticalId = h.addAbility(critical);
    auto targeted = listener(point);
    targeted.events.push_back(TriggerPoint::AfterHit);
    targeted.ops.push_back(applyTo(ApplyTo::EventTarget, targetChild));
    const int32_t targetedId = h.addAbility(targeted);
    auto decoy = listener(TriggerPoint::AfterHit);
    decoy.ops.push_back(resourceOp(ResourceId::Ep, constVal("-7"_fx)));
    const int32_t decoyId = h.addAbility(decoy);

    auto timer = timerParent(category, "2"_fx, {child});
    timer.admission.binding = 1;
    timer.activation.beginOn = TriggerPoint::AfterHit;
    timer.watch.front().i1 = decoyId;
    const int32_t parent = h.add(timer);
    auto observer = makeBuff(nextBuffId());
    observer.lifecycle.executeType = 3;
    observer.activation.beginOn = point;
    observer.activation.endOn = TriggerPoint::AfterHit;
    observer.onBegin.push_back(resourceOp(ResourceId::Mp, constVal("-11"_fx)));
    observer.onEnd.push_back(resourceOp(ResourceId::Mp, constVal("-7"_fx)));
    const int32_t observerId = h.add(observer);
    auto afterHit = makeBuff(nextBuffId());
    afterHit.lifecycle.executeType = 3;
    afterHit.activation.beginOn = TriggerPoint::AfterHit;
    afterHit.onBegin.push_back(resourceOp(ResourceId::Ep, constVal("-11"_fx)));
    const int32_t afterHitId = h.add(afterHit);
    for (const int32_t id : {firstId, secondId, criticalId, targetedId, decoyId})
        buff::rules::admitAbility(h.world, h.self, id);
    BuffContext rich;
    rich.applicator = h.other;
    rich.target = h.other;
    rich.boundSkill = 101;
    rich.frontSkillId = 202;
    rich.skillId = 101;
    rich.effectId = 303;
    rich.damage = "13"_fx;
    rich.tpSpent = "5"_fx;
    rich.critical = true;
    h.admit(parent, rich);
    h.admit(observerId, rich);
    h.admit(afterHitId, rich);
    h.fire(TriggerPoint::AfterHit, rich);
    REQUIRE(observed(h.world, h.self, parent).critical);
    REQUIRE(observed(h.world, h.self, parent).eventTarget == h.other);
    REQUIRE(observed(h.world, h.self, observerId).skillId == rich.skillId);
    REQUIRE(observed(h.world, h.self, afterHitId).critical);
    REQUIRE(h.world.ecs().get<HealthComponent>(h.self).ep == "982"_fx);
    REQUIRE(h.world.ecs().get<HealthComponent>(h.self).mp == "93"_fx);
    REQUIRE(buff::rules::hasBuff(h.world, h.other, targetChild));
    REQUIRE(h.world.ecs().get<HealthComponent>(h.other).ep == "981"_fx);
    buff::rules::remove(h.world, h.other, targetChild);
    const uint64_t observerBefore = hashCanonical(observed(h.world, h.self, observerId));
    const uint64_t afterHitBefore = hashCanonical(observed(h.world, h.self, afterHitId));
    REQUIRE_FALSE(buff::rules::hasBuff(h.world, h.self, child));
    REQUIRE_FALSE(h.world.ecs().get<SkillCastComponent>(h.self).crazy);

    transitionTo(h.world, h.self, state);
    h.tickBuff();
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "982"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "93"_fx);
    CHECK_FALSE(h.world.ecs().get<SkillCastComponent>(h.self).crazy);
    h.tickBuff();
    REQUIRE(stackOf(h.world, h.self, child) == 1);
    CHECK(observed(h.world, h.self, child).applicator == h.self);
    REQUIRE(h.world.ecs().get<SkillCastComponent>(h.self).crazy);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "975"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "90"_fx);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, targetChild));
    CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == "981"_fx);
    CHECK(hashCanonical(observed(h.world, h.self, observerId)) == observerBefore);
    CHECK(hashCanonical(observed(h.world, h.self, afterHitId)) == afterHitBefore);
    CHECK(observed(h.world, h.self, parent).critical);
    CHECK(observed(h.world, h.self, parent).eventTarget == h.other);
    h.tickBuff(4);
    CHECK(stackOf(h.world, h.self, child) == 1);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "975"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "90"_fx);

    // 手工暴击载荷仍是 Buff 历史的正向对照，不会产生能力所需的真实命中作用域。
    h.fire(TriggerPoint::AfterHit, rich);
    CHECK(buff::rules::hasBuff(h.world, h.other, targetChild));
    CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == "962"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "957"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "83"_fx);
}

TEST_CASE("buff state timer/watch: child reentry removes parent with once cleanup and committed neutral pulse")
{
    Harness h;
    h.setTickSeconds(1);
    auto parentDef = timerParent(StateKind::GetUp, "2"_fx, {});
    const int32_t parent = parentDef.id;
    parentDef.admission.binding = 1;
    parentDef.activation.beginOn = TriggerPoint::AfterHit;
    parentDef.onExit.push_back(resourceOp(ResourceId::Ep, constVal("-5"_fx)));
    auto killer = makeBuff(nextBuffId());
    killer.admission.target = 1;
    killer.lifecycle.times = -1;
    BuffOp removeParent;
    removeParent.kind = BuffOpKind::Remove;
    removeParent.by = RemoveBy::Id;
    removeParent.ids = {parent};
    killer.onEnter.push_back(removeParent);
    killer.onExit.push_back(resourceOp(ResourceId::Mp, constVal("-3"_fx)));
    const int32_t child = h.add(killer);
    auto skipped = makeBuff(nextBuffId());
    skipped.admission.target = 1;
    skipped.onEnter.push_back(resourceOp(ResourceId::Ep, constVal("-31"_fx)));
    const int32_t skippedId = h.add(skipped);
    parentDef.watch.front().ids = {child, skippedId};
    h.add(parentDef);
    auto pulse = listener(TriggerPoint::GetUp);
    pulse.ops.push_back(resourceOp(ResourceId::Ep, constVal("-7"_fx)));
    const int32_t pulseId = h.addAbility(pulse);
    auto critical = listener(TriggerPoint::GetUp);
    critical.events.push_back(TriggerPoint::AfterHit);
    Predicate crit;
    crit.kind = PredKind::Event;
    crit.subKind = static_cast<int32_t>(EventCheck::AbilityCrit);
    crit.sourceId = 1;
    critical.conditions = {crit};
    critical.ops.push_back(resourceOp(ResourceId::Ep, constVal("-17"_fx)));
    const int32_t criticalId = h.addAbility(critical);
    buff::rules::admitAbility(h.world, h.self, pulseId);
    buff::rules::admitAbility(h.world, h.self, criticalId);
    BuffContext rich;
    rich.boundSkill = 101;
    rich.skillId = 101;
    rich.target = h.other;
    rich.critical = true;
    h.admit(parent, rich);
    const uint32_t serial = observed(h.world, h.self, parent).serial;
    h.fire(TriggerPoint::AfterHit, rich);
    REQUIRE(observed(h.world, h.self, parent).serial == serial);
    REQUIRE(observed(h.world, h.self, parent).critical);
    REQUIRE(h.world.ecs().get<HealthComponent>(h.self).ep == "1000"_fx);
    transitionTo(h.world, h.self, RoleStateId::GetUp);
    h.tickBuff();
    REQUIRE(buff::rules::hasBuff(h.world, h.self, parent));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
    h.tickBuff();
    REQUIRE(h.world.ecs().alive(h.self));
    CHECK_FALSE(h.world.ecs().get<HealthComponent>(h.self).dead);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, parent));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, skippedId));
    CHECK(eventCount(h.world, BuffPhase::Removed, parent) == 1);
    CHECK(eventCount(h.world, BuffPhase::Removed, child) == 1);
    CHECK(eventCount(h.world, BuffPhase::Added, child) == 1);
    CHECK(eventCount(h.world, BuffPhase::Added, skippedId) == 0);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "97"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "988"_fx);
    h.remove(parent);
    h.tickBuff(4);
    CHECK(eventCount(h.world, BuffPhase::Removed, parent) == 1);
    CHECK(eventCount(h.world, BuffPhase::Removed, child) == 1);
    CHECK(eventCount(h.world, BuffPhase::Added, skippedId) == 0);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "97"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "988"_fx);
    // No existing Buff operation calls transition; reentrant Start is not expressible here.
}

TEST_CASE("buff state timer/watch: ordinary RoleFSM timing and public snapshot histories continue identically")
{
    SUBCASE("ordinary World pending-hit consumer starts time at the following BuffTick")
    {
        Harness h;
        const int32_t child = h.add(countedChild());
        const Fixed oneUpdate = kLogicDtMs / "1000"_fx;
        const int32_t parent = h.add(timerParent(StateKind::HitRepel, oneUpdate, {child}));
        h.admit(parent);
        int32_t hitId = 0;
        {
            const auto& hits = conf::Config::instance().table<HitDef>();
            const auto found = std::find_if(hits.begin(), hits.end(), [](const HitDef& hit) { return hit.hitType == 0; });
            REQUIRE(found != hits.end());
            hitId = found->id;
        }
        HitStateComponent pending;
        pending.pendingHitDefId = hitId;
        pending.pendingHitType = 0;
        pending.pendingDisplacementId = -1;
        pending.stiffTime = "60000"_fx;
        h.world.ecs().add(h.self, IntentComponent{});
        h.world.ecs().add(h.self, pending);
        REQUIRE(h.world.ecs().get<RoleStateComponent>(h.self).state == RoleStateId::Idle);
        h.tickWorld();
        REQUIRE(h.world.ecs().get<RoleStateComponent>(h.self).state == RoleStateId::Hit);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        h.tickWorld();
        REQUIRE(stackOf(h.world, h.self, child) == 1);
        CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "998"_fx);
        h.tickWorld();
        CHECK(stackOf(h.world, h.self, child) == 1);
        CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "998"_fx);
        // This is the ordinary RoleFSM request seam, not collision/Combat or natural-grant proof.
    }
    SUBCASE("partial-valid and fired-cleanup histories clone and byte-roundtrip")
    {
        bool fired = false;
        SUBCASE("three public seconds across Hit and HitSwitch") {}
        SUBCASE("fired then unrelated Idle retains cleanup ownership") { fired = true; }
        Harness h;
        h.setTickSeconds(1);
        const int32_t child = h.add(countedChild());
        const int32_t parent = h.add(timerParent(StateKind::HitRepel, "4"_fx, {child}));
        h.admit(parent);
        const uint32_t serial = observed(h.world, h.self, parent).serial;
        transitionTo(h.world, h.self, RoleStateId::Hit);
        h.tickBuff(2);
        transitionTo(h.world, h.self, RoleStateId::HitSwitch);
        h.tickBuff();
        REQUIRE_FALSE(buff::rules::hasBuff(h.world, h.self, child));
        if (fired)
        {
            h.tickBuff();
            REQUIRE(stackOf(h.world, h.self, child) == 1);
            transitionTo(h.world, h.self, RoleStateId::Idle);
            REQUIRE(hasFlag(h.world, h.self, ExtraState::Silence));
        }
        h.world.setDrawPolicy(nullptr);
        World cloned = h.world.clone();
        ByteBuffer bytes;
        h.world.serialize(bytes);
        bytes.resetPosition();
        World restored;
        REQUIRE(restored.deserialize(bytes));
        for (const World* branch : {&cloned, &restored})
        {
            checkContinuation(h.world, *branch);
            ByteBuffer roundtrip;
            branch->serialize(roundtrip);
            REQUIRE(roundtrip.len() == bytes.len());
            CHECK(std::memcmp(roundtrip.data(), bytes.data(), bytes.len()) == 0);
        }
        for (int step = 0; step < 40; ++step)
        {
            CAPTURE(step);
            const FrameInput input{h.world.frame() + 1, {}, {}, {}};
            for (World* branch : {&h.world, &cloned, &restored})
            {
                if (step == 31)
                    transitionTo(*branch, h.self, RoleStateId::Idle);
                if (step == 32)
                {
                    REQUIRE(observed(*branch, h.self, parent).serial == serial);
                    REQUIRE(stackOf(*branch, h.self, child) == 1);
                    const Fixed before = branch->ecs().get<HealthComponent>(h.self).mp;
                    buff::rules::remove(*branch, h.self, parent);
                    CHECK_FALSE(buff::rules::hasBuff(*branch, h.self, child));
                    CHECK_FALSE(hasFlag(*branch, h.self, ExtraState::Silence));
                    CHECK(branch->ecs().get<HealthComponent>(h.self).mp == before - "3"_fx);
                    // Observe the synchronous fact before the ordinary tick flushes it.
                    CHECK(eventCount(*branch, BuffPhase::Removed, child) == 1);
                }
                if (step == 33)
                {
                    buff::rules::admit(*branch, h.self, parent);
                    REQUIRE(observed(*branch, h.self, parent).serial != serial);
                    transitionTo(*branch, h.self, RoleStateId::Hit);
                }
                branch->tick(input);
                if (step == 29)
                    CHECK(buff::rules::hasBuff(*branch, h.self, child) == fired);
                if (step == 30)
                {
                    CHECK(stackOf(*branch, h.self, child) == 1);
                    CHECK(hasFlag(*branch, h.self, ExtraState::Silence));
                    CHECK(branch->ecs().get<HealthComponent>(h.self).ep == "998"_fx);
                }
                if (step >= 32)
                    CHECK_FALSE(buff::rules::hasBuff(*branch, h.self, child));
            }
            checkContinuation(h.world, cloned);
            checkContinuation(h.world, restored);
        }
    }
}
