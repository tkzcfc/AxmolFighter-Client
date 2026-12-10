#include "BuffTestSupport.h"
#include "mugen/core/serialize/Hash.h"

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
// Observations are values so callbacks never invalidate a retained instance reference.
BuffInstance observed(World& world, Entity holder, int32_t id)
{
    REQUIRE(world.ecs().alive(holder));
    REQUIRE(findBuff(world, holder, id) != nullptr);
    return *findBuff(world, holder, id);
}

std::vector<BuffInstance> matching(const World& world, Entity holder, int32_t id)
{
    std::vector<BuffInstance> result;
    for (const auto& inst : world.ecs().get<BuffListComponent>(holder).instances)
        if (inst.id == id && !inst.removing)
            result.push_back(inst);
    return result;
}

// A presentation fact identifies one instance; a behavioral pulse has its own observer.
int32_t facts(const World& world, BuffPhase phase, Entity holder, int32_t id, uint32_t serial)
{
    int32_t count = 0;
    for (const auto& event : world.ecs().singleton<EventQueue<BuffEvent>>().items)
        if (event.phase == phase && event.entity == holder && event.buffId == id && event.serial == serial)
            ++count;
    return count;
}

void admitLayers(World& world, Entity holder, int32_t id, int32_t count)
{
    for (int32_t layer = 0; layer < count; ++layer)
        buff::rules::admit(world, holder, id);
}

int32_t observeBehavior(Harness& h, Entity holder)
{
    // Ability listeners count every emission in one chain; Buff listeners deduplicate by trigger point.
    AbilityDef def;
    def.id = nextAbilityId();
    def.events = {TriggerPoint::RemoveBuff};
    def.probability = "100"_fx;
    def.intervalSec = "-1"_fx;
    def.ops.push_back(resourceOp(ResourceId::Anger, constVal("1"_fx)));
    const int32_t id = h.addAbility(def);
    buff::rules::admitAbility(h.world, holder, id);
    REQUIRE_FALSE(h.world.ecs().get<AbilityListComponent>(holder).instances.empty());
    REQUIRE(h.world.ecs().get<AbilityListComponent>(holder).instances.back().id == id);
    REQUIRE(h.world.ecs().get<AbilityListComponent>(holder).instances.back().applicator == holder);
    REQUIRE(h.world.ecs().get<AngerComponent>(holder).value == Fixed{});
    return id;
}

BuffDef layeredBuff(int32_t target = 1, bool removeAll = false)
{
    auto def = makeBuff(nextBuffId());
    def.admission.target = target;
    def.admission.resetType = 4;
    def.admission.removeAllStacks = removeAll;
    def.lifecycle.times = -1;
    ValueExpr perLayer;
    perLayer.kind = ValueKind::PerStack;
    perLayer.a = "3"_fx;
    def.persistent.push_back(statOp(BuffStat::Atk, perLayer, true));
    def.persistent.push_back(flagOp(BuffFlag::Stealth));
    def.onExit.push_back(resourceOp(ResourceId::Ep, constVal("-1"_fx)));
    return def;
}

BuffOp removeOp(StackSel selection, std::vector<int32_t> ids)
{
    BuffOp op;
    op.kind = BuffOpKind::Remove;
    op.by = RemoveBy::Id;
    op.stacks = selection;
    op.ids = std::move(ids);
    return op;
}

// Drivers survive their accepted event, so their own destruction cannot inflate removal counts.
BuffDef driver(std::vector<BuffOp> ops)
{
    auto def = makeBuff(nextBuffId());
    def.lifecycle.executeType = 3;
    def.activation.beginOn = TriggerPoint::AfterHit;
    def.activation.latchOn = 0;
    def.activation.releaseOn = 0;
    def.onBegin = std::move(ops);
    def.onBegin.push_back(resourceOp(ResourceId::Mp, constVal("-1"_fx)));
    return def;
}

ValueExpr regScale(int32_t multiplier)
{
    ValueExpr value;
    value.kind = ValueKind::Reg;
    value.a = Fixed::fromInt(multiplier);
    return value;
}

// These are immutable consumer definitions, not a natural grant or lowerer substitute.
BuffDef withTypeParent(int32_t key, int32_t child, bool equal, int32_t multiplier)
{
    auto def = makeBuff(nextBuffId());
    def.lifecycle.executeType = 2;
    def.lifecycle.times = 99;
    def.activation.beginOn = TriggerPoint::BeforeToBeHit;
    def.activation.endOn = TriggerPoint::AfterToBeHit;
    BuffOp count;
    count.kind = BuffOpKind::Count;
    count.countBy = CountBy::Type;
    count.i0 = key;
    count.i1 = 2;
    count.stackCmp = equal ? StackCmp::Equal : StackCmp::AtLeast;
    BuffOp apply;
    apply.kind = BuffOpKind::Apply;
    apply.to = ApplyTo::ByChildTarget;
    apply.ids = {child};
    apply.value = regScale(multiplier);
    def.onEnter = {count, apply};
    count.stackCmp = equal ? StackCmp::NotEqual : StackCmp::Below;
    auto remove = removeOp(StackSel::Expr, {child});
    remove.to = ApplyTo::ByChildTarget;
    remove.value = regScale(multiplier);
    def.onEnd = {count, remove};
    def.onExit = def.onEnd;
    return def;
}

std::vector<uint8_t> serialized(const World& world)
{
    ByteBuffer bytes;
    world.serialize(bytes);
    return {bytes.data(), bytes.data() + bytes.len()};
}

void checkSame(const World& expected, const World& actual)
{
    CHECK(actual.frame() == expected.frame());
    CHECK(actual.hash() == expected.hash());
    CHECK(hashCanonical(actual.ecs().singleton<RngState>()) ==
          hashCanonical(expected.ecs().singleton<RngState>()));
    CHECK(serialized(actual) == serialized(expected));
}
}  // namespace

TEST_CASE("buff removal/withtype/begin: All removes own instances and every layer with distinct facts and pulses")
{
    Harness h;
    const int32_t observer = observeBehavior(h, h.self);
    observeBehavior(h, h.other);
    auto independent = layeredBuff();
    independent.admission.subType = -1;
    const int32_t independentId = h.add(independent);
    const int32_t stackedId = h.add(layeredBuff());
    auto unrelated = makeBuff(nextBuffId());
    unrelated.persistent.push_back(statOp(BuffStat::Def, constVal("7"_fx)));
    const int32_t unrelatedId = h.add(unrelated);
    admitLayers(h.world, h.self, independentId, 2);
    admitLayers(h.world, h.self, stackedId, 3);
    h.admit(unrelatedId);
    h.admitTo(h.other, independentId);
    admitLayers(h.world, h.other, stackedId, 2);
    const auto copies = matching(h.world, h.self, independentId);
    REQUIRE(copies.size() == 2);
    REQUIRE(copies[0].serial != copies[1].serial);
    const auto stacked = observed(h.world, h.self, stackedId);
    const auto other = observed(h.world, h.other, stackedId);
    const auto otherIndependent = observed(h.world, h.other, independentId);
    REQUIRE(stacked.stacks == 3);
    REQUIRE(other.stacks == 2);
    REQUIRE(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::Atk)) == "15"_fx);
    const int32_t trigger = h.add(driver({removeOp(StackSel::All, {independentId, stackedId})}));
    h.admit(trigger);
    const uint32_t driverSerial = observed(h.world, h.self, trigger).serial;

    h.fire(TriggerPoint::AfterHit);

    CHECK(matching(h.world, h.self, independentId).empty());
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, stackedId));
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "995"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "99"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "3"_fx);
    CHECK(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::Atk)) == Fixed{});
    CHECK_FALSE(hasFlag(h.world, h.self, ExtraState::Stealth));
    for (const auto& copy : copies)
        CHECK(facts(h.world, BuffPhase::Removed, h.self, independentId, copy.serial) == 1);
    CHECK(facts(h.world, BuffPhase::Removed, h.self, stackedId, stacked.serial) == 1);
    CHECK(eventCount(h.world, BuffPhase::Removed) == 3);
    CHECK(observed(h.world, h.self, trigger).serial == driverSerial);
    CHECK(facts(h.world, BuffPhase::Removed, h.self, trigger, driverSerial) == 0);
    CHECK(std::any_of(h.world.ecs().get<AbilityListComponent>(h.self).instances.begin(),
                      h.world.ecs().get<AbilityListComponent>(h.self).instances.end(),
                      [observer](const AbilityInstance& ability) { return ability.id == observer; }));
    CHECK(buff::rules::hasBuff(h.world, h.self, unrelatedId));
    CHECK(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::Def)) == "7"_fx);
    CHECK(observed(h.world, h.other, stackedId).serial == other.serial);
    CHECK(observed(h.world, h.other, stackedId).stacks == 2);
    CHECK(observed(h.world, h.other, independentId).serial == otherIndependent.serial);
    CHECK(statSum(h.world, h.other, static_cast<int32_t>(BuffStat::Atk)) == "9"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == "1000"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == Fixed{});
    CHECK(facts(h.world, BuffPhase::Removed, h.other, stackedId, other.serial) == 0);
    h.fire(TriggerPoint::AfterHit);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "995"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "3"_fx);
    CHECK(eventCount(h.world, BuffPhase::Removed) == 3);
}

TEST_CASE("buff removal/withtype/begin: Listed forces exact layer counts without direct behavioral pulses")
{
    int32_t count = 0;
    int32_t remaining = 3;
    SUBCASE("zero is a no-op") {}
    SUBCASE("negative is a no-op") { count = -2; }
    SUBCASE("one bypasses removeAllStacks") { count = 1; remaining = 2; }
    SUBCASE("count equal to layers removes the instance") { count = 3; remaining = 0; }
    SUBCASE("count above layers removes the instance once") { count = 5; remaining = 0; }
    Harness h;
    observeBehavior(h, h.self);
    observeBehavior(h, h.other);
    const int32_t victim = h.add(layeredBuff(1, true));
    const int32_t unrelated = h.add(makeBuff(nextBuffId()));
    admitLayers(h.world, h.self, victim, 3);
    admitLayers(h.world, h.other, victim, 2);
    h.admit(unrelated);
    const auto before = observed(h.world, h.self, victim);
    const auto excluded = observed(h.world, h.other, victim);
    REQUIRE(before.stacks == 3);
    REQUIRE(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::Atk)) == "9"_fx);
    REQUIRE(hasFlag(h.world, h.self, ExtraState::Stealth));
    auto remove = removeOp(StackSel::Listed, {victim});
    remove.ids2 = {count};
    const int32_t trigger = h.add(driver({remove}));
    h.admit(trigger);
    h.fire(TriggerPoint::AfterHit);
    CHECK(stackOf(h.world, h.self, victim) == remaining);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == Fixed::fromInt(1000 - (3 - remaining)));
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "99"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == Fixed{});
    CHECK(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::Atk)) == Fixed::fromInt(3 * remaining));
    CHECK(hasFlag(h.world, h.self, ExtraState::Stealth) == (remaining != 0));
    CHECK(facts(h.world, BuffPhase::Removed, h.self, victim, before.serial) == (remaining == 0 ? 1 : 0));
    CHECK(eventCount(h.world, BuffPhase::Removed) == (remaining == 0 ? 1 : 0));
    if (remaining != 0)
    {
        REQUIRE(buff::rules::hasBuff(h.world, h.self, victim));
        CHECK(observed(h.world, h.self, victim).serial == before.serial);
        CHECK(observed(h.world, h.self, victim).applicator == before.applicator);
    }
    CHECK(observed(h.world, h.other, victim).serial == excluded.serial);
    CHECK(observed(h.world, h.other, victim).stacks == 2);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == "1000"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == Fixed{});
    CHECK(buff::rules::hasBuff(h.world, h.self, unrelated));
    CHECK(buff::rules::hasBuff(h.world, h.self, trigger));
}

TEST_CASE("buff removal/withtype/begin: Expr targets children silently while nested ordinary cleanup still pulses")
{
    int32_t count = 1;
    int32_t removed = 1;
    bool removeAll = false;
    SUBCASE("one nonforced pass removes one layer") {}
    SUBCASE("zero does not call cleanup") { count = 0; removed = 0; }
    SUBCASE("negative does not call cleanup") { count = -1; removed = 0; }
    SUBCASE("one nonforced pass honors removeAllStacks") { removeAll = true; removed = 3; }
    Harness h;
    const Entity excluded = spawnActor(h.world, 4, 4, 2);
    for (const Entity holder : {h.self, h.other, excluded})
        observeBehavior(h, holder);
    auto victimDef = layeredBuff(2, removeAll);
    const int32_t victim = victimDef.id;
    auto grandchildDef = makeBuff(nextBuffId());
    grandchildDef.admission.target = 1;
    grandchildDef.lifecycle.times = -1;
    grandchildDef.onExit.push_back(resourceOp(ResourceId::Mp, constVal("-2"_fx)));
    // A real nested Exit attempts ordinary parent removal while that parent is guarded.
    grandchildDef.onExit.push_back(removeOp(StackSel::All, {victim}));
    const int32_t grandchild = h.add(grandchildDef);
    BuffOp kids;
    kids.kind = BuffOpKind::Kids;
    kids.ids = {grandchild};
    victimDef.persistent.push_back(kids);
    h.add(victimDef);
    admitLayers(h.world, h.other, victim, 3);
    admitLayers(h.world, h.self, victim, 2);
    admitLayers(h.world, excluded, victim, 2);
    const auto selected = observed(h.world, h.other, victim);
    const auto own = observed(h.world, h.self, victim);
    const auto other = observed(h.world, excluded, victim);
    const auto nested = observed(h.world, h.other, grandchild);
    const auto ownNested = observed(h.world, h.self, grandchild);
    const auto otherNested = observed(h.world, excluded, grandchild);
    REQUIRE(selected.stacks == 3);
    REQUIRE(nested.applicator == h.other);
    REQUIRE(statSum(h.world, h.other, static_cast<int32_t>(BuffStat::Atk)) == "9"_fx);
    auto remove = removeOp(StackSel::Expr, {victim});
    remove.to = ApplyTo::ByChildTarget;
    remove.value = constVal(Fixed::fromInt(count));
    const int32_t trigger = h.add(driver({remove}));
    h.admit(trigger);
    BuffContext event;
    event.target = h.other;
    h.fire(TriggerPoint::AfterHit, event);
    CHECK(observed(h.world, h.self, trigger).eventTarget == h.other);
    CHECK(stackOf(h.world, h.other, victim) == 3 - removed);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == Fixed::fromInt(1000 - removed));
    CHECK(statSum(h.world, h.other, static_cast<int32_t>(BuffStat::Atk)) == Fixed::fromInt(3 * (3 - removed)));
    CHECK(facts(h.world, BuffPhase::Removed, h.other, victim, selected.serial) == (removed == 3 ? 1 : 0));
    CHECK(buff::rules::hasBuff(h.world, h.other, grandchild) == (removed == 0));
    CHECK(facts(h.world, BuffPhase::Removed, h.other, grandchild, nested.serial) == (removed == 0 ? 0 : 1));
    // Only the grandchild's ordinary removal pulses; the direct Expr operation is silent.
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == (removed == 0 ? Fixed{} : "1"_fx));
    CHECK(h.world.ecs().get<HealthComponent>(h.other).mp == (removed == 0 ? "100"_fx : "98"_fx));
    if (removed < 3)
    {
        REQUIRE(buff::rules::hasBuff(h.world, h.other, victim));
        CHECK(observed(h.world, h.other, victim).serial == selected.serial);
    }
    CHECK(observed(h.world, h.self, victim).serial == own.serial);
    CHECK(observed(h.world, h.self, victim).stacks == 2);
    CHECK(observed(h.world, excluded, victim).serial == other.serial);
    CHECK(observed(h.world, excluded, victim).stacks == 2);
    CHECK(observed(h.world, h.self, grandchild).serial == ownNested.serial);
    CHECK(observed(h.world, excluded, grandchild).serial == otherNested.serial);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == "1000"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(excluded).ep == "1000"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "99"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(excluded).mp == "100"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == Fixed{});
    CHECK(h.world.ecs().get<AngerComponent>(excluded).value == Fixed{});
    CHECK(facts(h.world, BuffPhase::Removed, h.self, victim, own.serial) == 0);
    CHECK(facts(h.world, BuffPhase::Removed, excluded, victim, other.serial) == 0);
}

TEST_CASE("buff removal/withtype/begin: WithType counts instances scales calls and recomputes inverse Exit conditions")
{
    SUBCASE("entry matrix distinguishes zero counts signed multipliers and layers from instances")
    {
        for (const bool equal : {false, true})
            for (const int32_t matches : {0, 1, 2})
                for (const int32_t multiplier : {-1, 0, 2})
                {
                    CAPTURE(equal);
                    CAPTURE(matches);
                    CAPTURE(multiplier);
                    Harness h;
                    const Entity excluded = spawnActor(h.world, 4, 4, 2);
                    const int32_t key = nextBuffId();
                    auto childDef = layeredBuff(2);
                    childDef.onEnter.push_back(resourceOp(ResourceId::Ep, constVal("-2"_fx)));
                    const int32_t child = h.add(childDef);
                    h.admit(child);
                    h.admitTo(excluded, child);
                    const auto own = observed(h.world, h.self, child);
                    const auto other = observed(h.world, excluded, child);
                    for (int32_t index = 0; index < matches; ++index)
                    {
                        auto marker = layeredBuff();
                        marker.admission.buffType = key;
                        const int32_t id = h.add(marker);
                        admitLayers(h.world, h.self, id, equal || index == 0 ? 2 : 3);
                    }
                    auto low = layeredBuff();
                    low.admission.buffType = key;
                    h.admit(h.add(low));
                    if (equal)
                    {
                        auto high = layeredBuff();
                        high.admission.buffType = key;
                        const int32_t id = h.add(high);
                        admitLayers(h.world, h.self, id, 3);
                    }
                    const int32_t parent = h.add(withTypeParent(key, child, equal, multiplier));
                    h.admit(parent);
                    const uint32_t serial = observed(h.world, h.self, parent).serial;
                    BuffContext target;
                    target.target = h.other;
                    // Accepted history precedes a genuine delayed Enter, whose child route is nonself.
                    h.fire(TriggerPoint::BeforeToBeHit, target);
                    REQUIRE(observed(h.world, h.self, parent).eventTarget == h.other);
                    REQUIRE_FALSE(buff::rules::hasBuff(h.world, h.other, child));
                    h.tickBuff();
                    const int32_t calls = multiplier == 2 ? 2 * matches : 0;
                    CHECK(stackOf(h.world, h.other, child) == calls);
                    CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == Fixed::fromInt(1000 - 2 * calls));
                    CHECK(statSum(h.world, h.other, static_cast<int32_t>(BuffStat::Atk)) == Fixed::fromInt(3 * calls));
                    CHECK(hasFlag(h.world, h.other, ExtraState::Stealth) == (calls > 0));
                    CHECK(observed(h.world, h.self, parent).serial == serial);
                    CHECK(observed(h.world, h.self, parent).times == 1);
                    CHECK(observed(h.world, h.self, child).serial == own.serial);
                    CHECK(observed(h.world, h.self, child).stacks == 1);
                    CHECK(observed(h.world, excluded, child).serial == other.serial);
                    CHECK(observed(h.world, excluded, child).stacks == 1);
                    if (calls > 0)
                        CHECK(observed(h.world, h.other, child).applicator == h.self);
                }
    }
    SUBCASE("End and final Exit independently recompute Below or NotEqual")
    {
        for (const bool equal : {false, true})
            for (const bool finalExit : {false, true})
            {
                CAPTURE(equal);
                CAPTURE(finalExit);
                Harness h;
                const Entity excluded = spawnActor(h.world, 4, 4, 2);
                observeBehavior(h, h.other);
                const int32_t key = nextBuffId();
                auto childDef = layeredBuff(2);
                childDef.onEnter.push_back(resourceOp(ResourceId::Ep, constVal("-2"_fx)));
                childDef.onExit.push_back(resourceOp(ResourceId::Mp, constVal("-1"_fx)));
                const int32_t child = h.add(childDef);
                h.admit(child);
                h.admitTo(excluded, child);
                auto first = layeredBuff();
                first.admission.buffType = key;
                const int32_t firstId = h.add(first);
                auto second = layeredBuff();
                second.admission.buffType = key;
                const int32_t secondId = h.add(second);
                admitLayers(h.world, h.self, firstId, equal ? 2 : 3);
                admitLayers(h.world, h.self, secondId, 2);
                const int32_t parent = h.add(withTypeParent(key, child, equal, 2));
                h.admit(parent);
                BuffContext event;
                event.target = h.other;
                h.fire(TriggerPoint::BeforeToBeHit, event);
                h.tickBuff();
                REQUIRE(stackOf(h.world, h.other, child) == 4);
                const uint32_t serial = observed(h.world, h.other, child).serial;
                REQUIRE(h.world.ecs().get<HealthComponent>(h.other).ep == "992"_fx);
                h.fire(TriggerPoint::AfterToBeHit);
                CHECK(stackOf(h.world, h.other, child) == 4);
                CHECK(stackOf(h.world, h.self, child) == 1);
                CHECK(h.world.ecs().get<AngerComponent>(h.other).value == Fixed{});
                if (equal)
                    h.admit(firstId);
                else
                {
                    buff::rules::removeRule(h.world, h.self, firstId, false);
                    buff::rules::removeRule(h.world, h.self, firstId, false);
                }
                REQUIRE(observed(h.world, h.self, firstId).stacks == (equal ? 3 : 1));
                REQUIRE(observed(h.world, h.self, secondId).stacks == 2);
                if (finalExit)
                    h.remove(parent);
                else
                    h.fire(TriggerPoint::AfterToBeHit);
                REQUIRE(stackOf(h.world, h.other, child) == 2);
                CHECK(observed(h.world, h.other, child).serial == serial);
                CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == "990"_fx);
                CHECK(h.world.ecs().get<HealthComponent>(h.other).mp == "98"_fx);
                CHECK(h.world.ecs().get<AngerComponent>(h.other).value == Fixed{});
                CHECK(facts(h.world, BuffPhase::Removed, h.other, child, serial) == 0);
                CHECK(stackOf(h.world, h.self, child) == 1);
                CHECK(stackOf(h.world, excluded, child) == 1);
                if (finalExit)
                {
                    h.remove(parent);
                    CHECK(stackOf(h.world, h.other, child) == 2);
                }
                else
                {
                    h.fire(TriggerPoint::AfterToBeHit);
                    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, child));
                    CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == "988"_fx);
                    CHECK(h.world.ecs().get<HealthComponent>(h.other).mp == "96"_fx);
                    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == Fixed{});
                    CHECK(facts(h.world, BuffPhase::Removed, h.other, child, serial) == 1);
                }
            }
    }
}

TEST_CASE("buff removal/withtype/begin: repeated accepted Begin delivers persistent Kids to A then B and cleans sticky B")
{
    bool endCleanup = true;
    SUBCASE("End removes current B and leaves orphan A") {}
    SUBCASE("Exit removes current B after an End that preserves it") { endCleanup = false; }
    Harness h;
    const Entity targetB = spawnActor(h.world, 4, 4, 2);
    const Entity supplier = spawnActor(h.world, 1, 2, 4);
    observeBehavior(h, h.other);
    observeBehavior(h, targetB);
    auto childDef = layeredBuff(2);
    childDef.onEnter.push_back(resourceOp(ResourceId::Ep, constVal("-2"_fx)));
    const int32_t child = h.add(childDef);
    auto def = makeBuff(nextBuffId());
    def.lifecycle.executeType = 3;
    def.admission.binding = 1;
    def.activation.beginOn = TriggerPoint::AfterHit;
    def.activation.endOn = TriggerPoint::AfterToBeHit;
    def.activation.latchOn = static_cast<int32_t>(BuffHook::Begin);
    def.activation.releaseOn = static_cast<int32_t>(endCleanup ? BuffHook::End : BuffHook::Exit);
    BuffOp kids;
    kids.kind = BuffOpKind::Kids;
    kids.ids = {child};
    def.persistent.push_back(kids);
    def.onBegin.push_back(resourceOp(ResourceId::Mp, constVal("-1"_fx)));
    const int32_t parent = h.add(def);
    BuffContext admission;
    admission.applicator = supplier;
    admission.boundSkill = 101;
    admission.frontSkillId = 202;
    h.admit(parent, admission);
    const uint32_t parentSerial = observed(h.world, h.self, parent).serial;
    BuffContext first;
    first.target = h.other;
    first.skillId = 101;
    first.effectId = 303;
    first.critical = true;
    h.fire(TriggerPoint::AfterHit, first);
    REQUIRE(stackOf(h.world, h.other, child) == 1);
    const auto atA = observed(h.world, h.other, child);
    REQUIRE(atA.applicator == h.self);
    REQUIRE(observed(h.world, h.self, parent).eventTarget == h.other);
    BuffContext second;
    second.target = targetB;
    second.skillId = 101;
    second.effectId = 404;
    second.damage = "5"_fx;
    h.fire(TriggerPoint::AfterHit, second);
    REQUIRE(stackOf(h.world, targetB, child) == 1);
    const auto atB = observed(h.world, targetB, child);
    CHECK(atB.applicator == h.self);
    CHECK(observed(h.world, h.other, child).serial == atA.serial);
    CHECK(observed(h.world, h.self, parent).serial == parentSerial);
    CHECK(observed(h.world, h.self, parent).applicator == supplier);
    CHECK(observed(h.world, h.self, parent).boundSkill == 101);
    CHECK(observed(h.world, h.self, parent).frontSkillId == 202);
    CHECK(observed(h.world, h.self, parent).eventTarget == targetB);
    CHECK(observed(h.world, h.self, parent).skillId == 101);
    CHECK(observed(h.world, h.self, parent).effectId == 404);
    CHECK(observed(h.world, h.self, parent).damage == "5"_fx);
    CHECK_FALSE(observed(h.world, h.self, parent).critical);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "98"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == "998"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(targetB).ep == "998"_fx);
    CHECK(facts(h.world, BuffPhase::Added, h.other, child, atA.serial) == 1);
    CHECK(facts(h.world, BuffPhase::Added, targetB, child, atB.serial) == 1);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, child));
    CHECK_FALSE(buff::rules::hasBuff(h.world, supplier, child));
    const auto beforeRejected = serialized(h.world);
    BuffContext rejected = first;
    rejected.skillId = 999;
    h.fire(TriggerPoint::AfterHit, rejected);
    CHECK(serialized(h.world) == beforeRejected);
    BuffContext end;
    end.skillId = 101;
    h.fire(TriggerPoint::AfterToBeHit, end);
    CHECK(observed(h.world, h.self, parent).eventTarget == targetB);
    CHECK(buff::rules::hasBuff(h.world, targetB, child) == !endCleanup);
    h.remove(parent);
    CHECK_FALSE(buff::rules::hasBuff(h.world, targetB, child));
    CHECK(observed(h.world, h.other, child).serial == atA.serial);
    CHECK(hasFlag(h.world, h.other, ExtraState::Stealth));
    CHECK_FALSE(hasFlag(h.world, targetB, ExtraState::Stealth));
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == Fixed{});
    CHECK(h.world.ecs().get<AngerComponent>(targetB).value == "1"_fx);
    CHECK(facts(h.world, BuffPhase::Removed, h.other, child, atA.serial) == 0);
    CHECK(facts(h.world, BuffPhase::Removed, targetB, child, atB.serial) == 1);
    h.remove(parent);
    CHECK(h.world.ecs().get<AngerComponent>(targetB).value == "1"_fx);
}

TEST_CASE("buff removal/withtype/begin: public partial layers roundtrip and continue cleanup with identical World and RNG")
{
    Harness h;
    observeBehavior(h, h.self);
    const int32_t victim = h.add(layeredBuff());
    admitLayers(h.world, h.self, victim, 3);
    const uint32_t victimSerial = observed(h.world, h.self, victim).serial;
    buff::rules::removeRule(h.world, h.self, victim, false);
    REQUIRE(observed(h.world, h.self, victim).serial == victimSerial);
    REQUIRE(observed(h.world, h.self, victim).stacks == 2);
    REQUIRE(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::Atk)) == "6"_fx);
    auto listed = removeOp(StackSel::Listed, {victim});
    listed.ids2 = {1};
    auto def = driver({listed});
    def.admission.binding = 1;
    def.activation.endOn = TriggerPoint::AfterToBeHit;
    def.onEnd = {removeOp(StackSel::All, {victim})};
    const int32_t parent = h.add(def);
    BuffContext admission;
    admission.applicator = h.other;
    admission.boundSkill = 101;
    admission.frontSkillId = 202;
    h.admit(parent, admission);
    h.world.setDrawPolicy(nullptr);
    World cloned = h.world.clone();
    ByteBuffer bytes;
    h.world.serialize(bytes);
    bytes.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(bytes));
    for (const World* branch : {&cloned, &restored})
    {
        checkSame(h.world, *branch);
        ByteBuffer roundtrip;
        branch->serialize(roundtrip);
        REQUIRE(roundtrip.len() == bytes.len());
        CHECK(std::memcmp(roundtrip.data(), bytes.data(), bytes.len()) == 0);
    }
    for (int step = 0; step < 6; ++step)
    {
        CAPTURE(step);
        const FrameInput input{h.world.frame() + 1, {}, {}, {}};
        for (World* branch : {&h.world, &cloned, &restored})
        {
            BuffContext event;
            event.skillId = 101;
            event.target = step == 0 ? h.other : Entity{};
            if (step == 2)
                admitLayers(*branch, h.self, victim, 3);
            if (step == 0 || step == 2)
            {
                const uint32_t serial = observed(*branch, h.self, victim).serial;
                const int32_t layers = step == 0 ? 1 : 2;
                buff::rules::fire(*branch, h.self, TriggerPoint::AfterHit, event);
                REQUIRE(stackOf(*branch, h.self, victim) == layers);
                CHECK(observed(*branch, h.self, victim).serial == serial);
                CHECK(facts(*branch, BuffPhase::Removed, h.self, victim, serial) == 0);
                CHECK(branch->ecs().get<AngerComponent>(h.self).value == (step == 0 ? Fixed{} : "1"_fx));
            }
            if (step == 3)
                buff::rules::removeRule(*branch, h.self, victim, false);
            if (step == 1 || step == 4)
            {
                const uint32_t serial = observed(*branch, h.self, victim).serial;
                buff::rules::fire(*branch, h.self, TriggerPoint::AfterToBeHit, event);
                CHECK_FALSE(buff::rules::hasBuff(*branch, h.self, victim));
                CHECK(facts(*branch, BuffPhase::Removed, h.self, victim, serial) == 1);
                CHECK(branch->ecs().get<AngerComponent>(h.self).value == (step == 1 ? "1"_fx : "2"_fx));
            }
            CHECK(observed(*branch, h.self, parent).boundSkill == 101);
            CHECK(observed(*branch, h.self, parent).frontSkillId == 202);
            CHECK(observed(*branch, h.self, parent).applicator == h.other);
            if (step <= 1)
                CHECK(observed(*branch, h.self, parent).eventTarget == h.other);
        }
        checkSame(h.world, cloned);
        checkSame(h.world, restored);
        for (World* branch : {&h.world, &cloned, &restored})
            branch->tick(input);
        checkSame(h.world, cloned);
        checkSame(h.world, restored);
    }
}

TEST_CASE("buff removal/withtype/begin: All consumes a later victim refilled by earlier Exit while Listed keeps its budget")
{
    bool all = true;
    SUBCASE("All removes both current B layers after A refills it") {}
    SUBCASE("Listed count one preserves refilled B despite removeAllStacks") { all = false; }
    Harness h;
    const int32_t observer = observeBehavior(h, h.self);
    auto bDef = layeredBuff(1, true);
    bDef.onEnter.push_back(resourceOp(ResourceId::Mp, constVal("-4"_fx)));
    const int32_t b = h.add(bDef);
    auto aDef = makeBuff(nextBuffId());
    aDef.lifecycle.times = -1;
    BuffOp refill;
    refill.kind = BuffOpKind::Apply;
    refill.to = ApplyTo::Self;
    refill.ids = {b};
    aDef.onExit.push_back(refill);
    const int32_t a = h.add(aDef);
    auto unrelatedDef = makeBuff(nextBuffId());
    unrelatedDef.persistent.push_back(statOp(BuffStat::Def, constVal("7"_fx)));
    const int32_t unrelated = h.add(unrelatedDef);
    h.admit(a);
    h.admit(b);
    h.admit(unrelated);
    h.admitTo(h.other, b);
    const auto originalA = observed(h.world, h.self, a);
    const auto originalB = observed(h.world, h.self, b);
    const auto otherB = observed(h.world, h.other, b);
    REQUIRE(originalA.serial < originalB.serial);
    REQUIRE(originalA.stacks == 1);
    REQUIRE(originalB.stacks == 1);
    REQUIRE(otherB.stacks == 1);
    REQUIRE(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::Atk)) == "3"_fx);
    REQUIRE(statSum(h.world, h.other, static_cast<int32_t>(BuffStat::Atk)) == "3"_fx);
    REQUIRE(hasFlag(h.world, h.self, ExtraState::Stealth));
    REQUIRE(h.world.ecs().get<HealthComponent>(h.self).mp == "96"_fx);
    REQUIRE(h.world.ecs().get<HealthComponent>(h.self).ep == "1000"_fx);
    REQUIRE(facts(h.world, BuffPhase::Added, h.self, b, originalB.serial) == 1);
    auto removal = removeOp(all ? StackSel::All : StackSel::Listed, {a, b});
    if (!all)
        removal.ids2 = {1, 1};
    const int32_t trigger = h.add(driver({removal}));
    h.admit(trigger);
    const uint32_t driverSerial = observed(h.world, h.self, trigger).serial;
    REQUIRE(eventCount(h.world, BuffPhase::Removed) == 0);

    h.fire(TriggerPoint::AfterHit);

    // Original-serial admission plus another Enter cost proves the refill independently of removal.
    CHECK(facts(h.world, BuffPhase::Added, h.self, b, originalB.serial) == 2);
    CHECK(eventCount(h.world, BuffPhase::Added, b) == 3);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "91"_fx);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, a));
    CHECK(facts(h.world, BuffPhase::Removed, h.self, a, originalA.serial) == 1);
    CHECK(buff::rules::hasBuff(h.world, h.self, b) == !all);
    CHECK(stackOf(h.world, h.self, b) == (all ? 0 : 1));
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == (all ? "998"_fx : "999"_fx));
    CHECK(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::Atk)) == (all ? Fixed{} : "3"_fx));
    CHECK(hasFlag(h.world, h.self, ExtraState::Stealth) == !all);
    CHECK(facts(h.world, BuffPhase::Removed, h.self, b, originalB.serial) == (all ? 1 : 0));
    CHECK(eventCount(h.world, BuffPhase::Removed) == (all ? 2 : 1));
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == (all ? "2"_fx : Fixed{}));
    if (!all)
    {
        const auto survivors = matching(h.world, h.self, b);
        CHECK(survivors.size() == 1);
        if (survivors.size() == 1)
        {
            CHECK(survivors.front().serial == originalB.serial);
            CHECK(survivors.front().applicator == originalB.applicator);
        }
    }
    CHECK(observed(h.world, h.self, trigger).serial == driverSerial);
    CHECK(facts(h.world, BuffPhase::Removed, h.self, trigger, driverSerial) == 0);
    CHECK(std::any_of(h.world.ecs().get<AbilityListComponent>(h.self).instances.begin(),
                      h.world.ecs().get<AbilityListComponent>(h.self).instances.end(),
                      [observer](const AbilityInstance& ability) { return ability.id == observer; }));
    CHECK(buff::rules::hasBuff(h.world, h.self, unrelated));
    CHECK(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::Def)) == "7"_fx);
    CHECK(observed(h.world, h.other, b).serial == otherB.serial);
    CHECK(stackOf(h.world, h.other, b) == 1);
    CHECK(statSum(h.world, h.other, static_cast<int32_t>(BuffStat::Atk)) == "3"_fx);
    CHECK(hasFlag(h.world, h.other, ExtraState::Stealth));
    CHECK(h.world.ecs().get<HealthComponent>(h.other).mp == "96"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == "1000"_fx);
    CHECK(facts(h.world, BuffPhase::Removed, h.other, b, otherB.serial) == 0);
}
