#include "BuffTestSupport.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/base/Rng.h"
#include "mugen/sim/room/RoomRules.h"

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 单次能力只选择基础池，具体接收者由子 Buff 决定。
BuffOp applyOp(std::vector<int32_t> ids, ApplyTo to = ApplyTo::Self)
{
    BuffOp op;
    op.kind = BuffOpKind::Apply;
    op.to   = to;
    op.ids  = std::move(ids);
    return op;
}

// 隔离无关的概率、冷却与周期，仍通过真实能力触发入口执行。
AbilityDef applyAbility(BuffOp op, TriggerPoint point = TriggerPoint::InitAbility)
{
    AbilityDef def;
    def.id          = buff_test::nextAbilityId();
    def.events      = {point};
    def.probability = Fixed::fromInt(100);
    def.intervalSec = Fixed::fromInt(-1);
    def.ops.push_back(std::move(op));
    return def;
}

// 按真实实例序号核对生命周期事件，避免同 id 后续实例掩盖重复执行。
int32_t serialEventCount(World& world, Entity entity, uint32_t serial, BuffPhase phase)
{
    const auto& events = world.ecs().singleton<EventQueue<BuffEvent>>().items;
    return static_cast<int32_t>(std::count_if(events.begin(), events.end(), [&](const BuffEvent& event) {
        return event.entity == entity && event.serial == serial && event.phase == phase;
    }));
}
}  // namespace

TEST_CASE("ability apply context: configured goods pickup admits timed children once and repeats on its period")
{
    buff_test::Harness h;
    h.setTickSeconds(1);
    const auto& config = conf::Config::instance();
    const auto& row = config.get<conf::GoodsConfig>(10002);
    REQUIRE(row.buffId > 0);
    REQUIRE(row.specialabilityId == 50001);
    const auto& ability = config.get<AbilityDef>(row.specialabilityId);
    REQUIRE(ability.intervalSec == Fixed::fromInt(3));
    REQUIRE(std::find(ability.events.begin(), ability.events.end(), TriggerPoint::InitAbility) != ability.events.end());
    const Entity goods = room::rules::spawnGoods(h.world, row.id,
                                                h.world.ecs().get<TransformComponent>(h.self), false);
    REQUIRE(h.world.ecs().alive(goods));
    HitboxesComponent hitboxes;
    hitboxes.damage = h.world.ecs().get<HitboxesComponent>(goods).damage;
    h.world.ecs().add(h.self, hitboxes);

    runInteract(h.world);

    CHECK(h.world.ecs().get<GoodsStateComponent>(goods).collector == h.self);
    // 拾取物直接授予的 Buff 与能力的两个周期子 Buff 独立存在。
    const auto* pickupBuff = buff_test::findBuff(h.world, h.self, row.buffId);
    REQUIRE(pickupBuff != nullptr);
    CHECK(pickupBuff->applicator == h.self);
    CHECK(buff_test::eventCount(h.world, BuffPhase::Added, row.buffId) == 1);
    const auto& abilities = h.world.ecs().get<AbilityListComponent>(h.self).instances;
    REQUIRE(abilities.size() == 1);
    CHECK(abilities.front().id == ability.id);
    CHECK(abilities.front().applicator == h.self);
    std::vector<uint32_t> originalSerials;
    for (const int32_t id : {3000, 3001})
    {
        const auto* child = buff_test::findBuff(h.world, h.self, id);
        REQUIRE(child != nullptr);
        CHECK(child->serial != 0);
        CHECK(child->applicator == h.self);
        CHECK(child->eventTarget == Entity{});
        CHECK(child->maxInterval == Fixed::fromInt(5));
        CHECK(child->maxTimes == 1);
        CHECK(child->times == 0);
        CHECK(child->active);
        CHECK(buff_test::eventCount(h.world, BuffPhase::Added, id) == 1);
        originalSerials.push_back(child->serial);
    }
    REQUIRE(originalSerials[0] != originalSerials[1]);
    const auto pickupBuffs = hashCanonical(h.world.ecs().get<BuffListComponent>(h.self));
    const auto pickupAbility = hashCanonical(h.world.ecs().get<AbilityListComponent>(h.self));
    runInteract(h.world);
    CHECK(hashCanonical(h.world.ecs().get<BuffListComponent>(h.self)) == pickupBuffs);
    CHECK(hashCanonical(h.world.ecs().get<AbilityListComponent>(h.self)) == pickupAbility);

    h.tickBuff(2);
    CHECK(buff_test::eventCount(h.world, BuffPhase::Added) == 3);
    CHECK(buff_test::eventCount(h.world, BuffPhase::Added, row.buffId) == 1);
    h.tickBuff();
    CHECK(buff_test::eventCount(h.world, BuffPhase::Added, 3000) == 2);
    CHECK(buff_test::eventCount(h.world, BuffPhase::Added, 3001) == 2);
    CHECK(h.world.ecs().get<BuffListComponent>(h.self).instances.size() == 5);
    h.tickBuff(3);
    for (const uint32_t serial : originalSerials)
    {
        CHECK(serialEventCount(h.world, h.self, serial, BuffPhase::Added) == 1);
        CHECK(serialEventCount(h.world, h.self, serial, BuffPhase::Removed) == 1);
        const auto& buffs = h.world.ecs().get<BuffListComponent>(h.self).instances;
        CHECK(std::none_of(buffs.begin(), buffs.end(), [serial](const BuffInstance& buff) { return buff.serial == serial; }));
    }
    CHECK(buff_test::eventCount(h.world, BuffPhase::Added, 3000) == 3);
    CHECK(buff_test::eventCount(h.world, BuffPhase::Added, 3001) == 3);
}

TEST_CASE("ability apply context: configured periodic children continue identically after clone and snapshot")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    h.setTickSeconds(1);
    int32_t abilityId = 50001;
    SUBCASE("goods ability with a three second period") {}
    SUBCASE("five second ability with the same children") { abilityId = 50511; }
    buff::rules::admitAbility(h.world, h.self, abilityId, h.other);
    REQUIRE(buff_test::findBuff(h.world, h.self, 3000) != nullptr);
    REQUIRE(buff_test::findBuff(h.world, h.self, 3001) != nullptr);
    h.tickBuff(2);
    World cloned = h.world.clone();
    ByteBuffer snapshot;
    h.world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    REQUIRE(cloned.hash() == h.world.hash());
    REQUIRE(restored.hash() == h.world.hash());

    for (int32_t i = 0; i < 10; ++i)
    {
        buff::rules::tick(h.world);
        buff::rules::tick(cloned);
        buff::rules::tick(restored);
        CHECK(cloned.hash() == h.world.hash());
        CHECK(restored.hash() == h.world.hash());
    }
    const auto& children = restored.ecs().get<BuffListComponent>(h.self).instances;
    REQUIRE_FALSE(children.empty());
    for (const auto& child : children)
    {
        CHECK(child.serial != 0);
        CHECK(child.applicator == h.other);
        CHECK(child.eventTarget == Entity{});
    }
    CHECK(buff_test::eventCount(restored, BuffPhase::Added, 3000) > 1);
    CHECK(buff_test::eventCount(restored, BuffPhase::Removed, 3000) > 0);
}

TEST_CASE("ability apply context: configured effect ability routes target four to the holder camp with real buff serials")
{
    buff_test::Harness h;
    const Entity teammate = buff_test::spawnActor(h.world, 1, 2, 4);
    const Entity inactive = buff_test::spawnActor(h.world, 1, 2, 4);
    h.world.ecs().add(inactive, InactiveComponent{});
    const auto& config = conf::Config::instance();
    const auto& effect = config.get<EffectDef>(1005110);
    REQUIRE(effect.specialabilityId == 110040);
    const auto& ability = config.get<AbilityDef>(effect.specialabilityId);
    REQUIRE(std::any_of(ability.ops.begin(), ability.ops.end(), [](const BuffOp& op) {
        return op.kind == BuffOpKind::Apply && op.to == ApplyTo::Self && op.ids == std::vector<int32_t>{15400};
    }));
    REQUIRE(config.get<BuffDef>(15400).admission.target == 4);

    buff::rules::admitAbility(h.world, h.self, ability.id, h.other);

    uint32_t holderSerial = 0;
    for (const Entity target : {h.self, teammate})
    {
        const auto* child = buff_test::findBuff(h.world, target, 15400);
        REQUIRE(child != nullptr);
        REQUIRE(child->serial != 0);
        CHECK(child->applicator == h.other);
        CHECK(child->eventTarget == Entity{});
        CHECK(serialEventCount(h.world, target, child->serial, BuffPhase::Added) == 1);
        const auto& mods = h.world.ecs().get<StatsComponent>(target).mods;
        REQUIRE_FALSE(mods.empty());
        for (const auto& mod : mods)
            CHECK(mod.source == child->serial);
        if (target == h.self)
            holderSerial = child->serial;
    }
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, 15400));
    CHECK_FALSE(buff::rules::hasBuff(h.world, inactive, 15400));
    h.remove(15400);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, 15400));
    CHECK(h.world.ecs().get<StatsComponent>(h.self).mods.empty());
    CHECK(serialEventCount(h.world, h.self, holderSerial, BuffPhase::Removed) == 1);
    CHECK(buff::rules::hasBuff(h.world, teammate, 15400));
    CHECK_FALSE(h.world.ecs().get<StatsComponent>(teammate).mods.empty());
}

TEST_CASE("ability apply context: event target selects the base pool before child routing and All adds no choice draws")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    const Entity teammate = buff_test::spawnActor(h.world, 1, 2, 4);
    const Entity enemyTeammate = buff_test::spawnActor(h.world, 4, 4, 2);
    int32_t selector = 1;
    std::vector<Entity> targets = {h.other};
    SUBCASE("child Self belongs to the event target pool") {}
    SUBCASE("child TeamMember belongs to the event target camp")
    {
        selector = 4;
        targets = {h.other, enemyTeammate};
    }
    SUBCASE("child EnemyCamp is hostile to the event target camp")
    {
        selector = 5;
        targets = {h.self, teammate};
    }
    auto child = buff_test::makeBuff(buff_test::nextBuffId());
    child.admission.target = selector;
    const int32_t childId = h.add(child);
    const int32_t abilityId = h.addAbility(applyAbility(applyOp({childId}, ApplyTo::EventTarget), TriggerPoint::AfterHit));
    buff::rules::admitAbility(h.world, h.self, abilityId, teammate);
    BuffContext event;
    event.applicator = h.other;
    event.target = h.other;
    event.skillId = 101;
    event.boundSkill = 202;
    World expected = h.world.clone();

    h.fire(TriggerPoint::AfterHit, event);

    BuffContext expectedContext = event;
    expectedContext.applicator = teammate;
    for (const Entity target : targets)
        buff::rules::admit(expected, target, childId, expectedContext);
    for (const Entity target : {h.self, h.other, teammate, enemyTeammate})
    {
        const bool selected = std::find(targets.begin(), targets.end(), target) != targets.end();
        const auto* admitted = buff_test::findBuff(h.world, target, childId);
        CHECK((admitted != nullptr) == selected);
        if (!selected)
            continue;
        REQUIRE(admitted != nullptr);
        CHECK(admitted->applicator == teammate);
        CHECK(admitted->eventTarget == event.target);
        CHECK(admitted->boundSkill == event.boundSkill);
        CHECK(admitted->skillId == event.skillId);
        CHECK(admitted->serial != 0);
    }
    CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == hashCanonical(expected.ecs().singleton<RngState>()));
    CHECK(h.world.hash() == expected.hash());
}

TEST_CASE("ability apply context: child event selectors preserve transient targets for both base pools")
{
    for (const ApplyTo to : {ApplyTo::Self, ApplyTo::EventTarget})
        for (const int32_t selector : {2, 3, 8})
            for (const bool targetIsHolder : {false, true})
                for (const bool targetDead : {false, true})
                {
                    INFO("base=" << static_cast<int32_t>(to) << " selector=" << selector
                                 << " targetIsHolder=" << targetIsHolder << " targetDead=" << targetDead);
                    buff_test::Harness h;
                    h.world.setDrawPolicy(nullptr);
                    const Entity teammate = buff_test::spawnActor(h.world, 1, 2, 4);
                    const Entity enemyTeammate = buff_test::spawnActor(h.world, 4, 4, 2);
                    const Entity eventTarget = targetIsHolder ? h.self : h.other;
                    h.world.ecs().get<HealthComponent>(eventTarget).dead = targetDead;
                    auto child = buff_test::makeBuff(buff_test::nextBuffId());
                    child.admission.target = selector;
                    child.persistent.push_back(buff_test::flagOp(BuffFlag::Stealth));
                    const int32_t childId = h.add(child);
                    const int32_t abilityId = h.addAbility(applyAbility(applyOp({childId}, to), TriggerPoint::AfterHit));
                    buff::rules::admitAbility(h.world, h.self, abilityId, teammate);
                    BuffContext event;
                    event.target = eventTarget;
                    event.skillId = 404;
                    event.boundSkill = 505;
                    World expected = h.world.clone();
                    std::vector<Entity> targets = {eventTarget};
                    if (selector == 3)
                        targets = targetIsHolder ? std::vector<Entity>{h.self, teammate}
                                                 : std::vector<Entity>{h.other, enemyTeammate};
                    else if (selector == 8 && to == ApplyTo::Self && !targetIsHolder)
                        targets.clear();
                    BuffContext expectedContext = event;
                    expectedContext.applicator = teammate;
                    for (const Entity target : targets)
                        buff::rules::admit(expected, target, childId, expectedContext);

                    h.fire(TriggerPoint::AfterHit, event);

                    for (const Entity target : {h.self, h.other, teammate, enemyTeammate})
                    {
                        const bool selected = std::find(targets.begin(), targets.end(), target) != targets.end();
                        const auto* admitted = buff_test::findBuff(h.world, target, childId);
                        CHECK((admitted != nullptr) == selected);
                        const bool dead = h.world.ecs().get<HealthComponent>(target).dead;
                        CHECK(buff_test::hasFlag(h.world, target, ExtraState::Stealth) == (selected && !dead));
                        if (!selected)
                            continue;
                        REQUIRE(admitted != nullptr);
                        CHECK(admitted->serial != 0);
                        CHECK(admitted->applicator == teammate);
                        CHECK(admitted->eventTarget == eventTarget);
                        CHECK(admitted->skillId == event.skillId);
                        CHECK(admitted->boundSkill == event.boundSkill);
                    }
                    CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) ==
                          hashCanonical(expected.ecs().singleton<RngState>()));
                    CHECK(h.world.hash() == expected.hash());
                }
}

TEST_CASE("ability apply context: child event selectors skip absent and destroyed targets without RNG draws")
{
    for (const ApplyTo to : {ApplyTo::Self, ApplyTo::EventTarget})
        for (const int32_t selector : {2, 3, 8})
            for (const int32_t targetState : {0, 1, 2})
            {
                INFO("base=" << static_cast<int32_t>(to) << " selector=" << selector << " targetState=" << targetState);
                buff_test::Harness h;
                h.world.setDrawPolicy(nullptr);
                BuffContext event;
                if (targetState != 0)
                {
                    event.target = buff_test::spawnActor(h.world, 4, 4, 2);
                    h.world.ecs().destroy(event.target);
                    h.world.ecs().flushDestroyed();
                    if (targetState == 2)
                    {
                        const Entity replacement = buff_test::spawnActor(h.world, 4, 4, 2);
                        REQUIRE(replacement.index() == event.target.index());
                        REQUIRE(replacement != event.target);
                    }
                    REQUIRE_FALSE(h.world.ecs().alive(event.target));
                }
                auto child = buff_test::makeBuff(buff_test::nextBuffId());
                child.admission.target = selector;
                const int32_t childId = h.add(child);
                const int32_t abilityId = h.addAbility(applyAbility(applyOp({childId}, to), TriggerPoint::AfterHit));
                buff::rules::admitAbility(h.world, h.self, abilityId, h.self);
                const auto before = h.world.hash();
                const auto beforeRng = hashCanonical(h.world.ecs().singleton<RngState>());

                h.fire(TriggerPoint::AfterHit, event);

                CHECK(buff_test::eventCount(h.world, BuffPhase::Added, childId) == 0);
                CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == beforeRng);
                CHECK(h.world.hash() == before);
            }
}

TEST_CASE("ability apply context: periodic event target ability skips an absent target without remembering a previous one")
{
    buff_test::Harness h;
    h.setTickSeconds(1);
    const auto& ability = conf::Config::instance().get<AbilityDef>(35020);
    REQUIRE(ability.intervalSec == Fixed::fromInt(10));
    const auto apply = std::find_if(ability.ops.begin(), ability.ops.end(), [](const BuffOp& op) {
        return op.kind == BuffOpKind::Apply && op.effect == OpEffect::Active;
    });
    REQUIRE(apply != ability.ops.end());
    REQUIRE(apply->to == ApplyTo::EventTarget);
    REQUIRE(apply->ids.size() == 1);
    const int32_t childId = apply->ids.front();
    REQUIRE(conf::Config::instance().get<BuffDef>(childId).admission.target == 1);
    buff::rules::admitAbility(h.world, h.self, ability.id, h.self);
    h.tickBuff(10);
    CHECK(buff_test::eventCount(h.world, BuffPhase::Added, childId) == 0);
    CHECK(h.world.ecs().get<BuffListComponent>(h.self).instances.empty());
    CHECK(h.world.ecs().get<BuffListComponent>(h.other).instances.empty());

    BuffContext event;
    event.target = h.other;
    h.fire(TriggerPoint::AbilityTime, event);
    REQUIRE(buff_test::findBuff(h.world, h.other, childId) != nullptr);
    CHECK(buff_test::eventCount(h.world, BuffPhase::Added, childId) == 1);
    h.tickBuff(10);
    CHECK(buff_test::eventCount(h.world, BuffPhase::Added, childId) == 1);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, childId));
}

TEST_CASE("ability apply context: child admissions still honor leaf immunity and cooldown")
{
    buff_test::Harness h;
    auto child = buff_test::makeBuff(buff_test::nextBuffId());
    child.admission.target = 1;
    child.admission.cd = Fixed::fromInt(10);
    const int32_t childId = h.add(child);
    const int32_t abilityId = h.addAbility(applyAbility(applyOp({childId}), TriggerPoint::AfterHit));
    buff::rules::admitAbility(h.world, h.self, abilityId, h.other);
    SUBCASE("immunity blocks the routed leaf")
    {
        h.world.ecs().get<BuffListComponent>(h.self).immunity.push_back(
            {static_cast<int32_t>(ImmuneSel::Rules), child.admission.ruleId, 99});
        h.fire(TriggerPoint::AfterHit);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, childId));
        CHECK(buff_test::eventCount(h.world, BuffPhase::Added, childId) == 0);
    }
    SUBCASE("cooldown prevents immediate reapplication after removal")
    {
        h.fire(TriggerPoint::AfterHit);
        REQUIRE(buff_test::findBuff(h.world, h.self, childId) != nullptr);
        h.remove(childId);
        h.fire(TriggerPoint::AfterHit);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, childId));
        CHECK(buff_test::eventCount(h.world, BuffPhase::Added, childId) == 1);
        CHECK(buff_test::eventCount(h.world, BuffPhase::Removed, childId) == 1);
    }
}

TEST_CASE("ability apply context: ordinary buff Apply retains direct routing copies cursor picks and RNG")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    h.world.ecs().get<BuffListComponent>(h.self).instances.reserve(16);
    auto first = buff_test::makeBuff(buff_test::nextBuffId());
    first.admission.subType = -1;
    first.admission.target = 4;
    const int32_t firstId = h.add(first);
    auto second = first;
    second.id = buff_test::nextBuffId();
    second.admission.ruleId = second.id;
    const int32_t secondId = h.add(second);
    auto op = applyOp({firstId, secondId});
    op.value = buff_test::constVal(Fixed::fromInt(2));
    SUBCASE("All retains direct Self routing despite the child camp selector") {}
    SUBCASE("Sequential retains the buff cursor") { op.pick = PickMode::Sequential; }
    SUBCASE("RandomOne retains its choice draw") { op.pick = PickMode::RandomOne; }
    SUBCASE("Weighted retains its choice draw")
    {
        op.pick = PickMode::Weighted;
        op.table = {Fixed::fromInt(100), Fixed{}};
    }
    auto parent = buff_test::makeBuff(buff_test::nextBuffId());
    parent.activation.beginOn = TriggerPoint::AfterHit;
    parent.onBegin.push_back(op);
    const int32_t parentId = h.add(parent);
    BuffContext context;
    context.applicator = h.other;
    context.target = h.other;
    context.boundSkill = 303;
    h.admit(parentId, context);
    World expected = h.world.clone();

    for (int32_t i = 0; i < 2; ++i)
    {
        std::vector<int32_t> ids = {firstId, secondId};
        if (op.pick == PickMode::Sequential)
        {
            auto* instance = buff_test::findBuff(expected, h.self, parentId);
            REQUIRE(instance != nullptr);
            ids = {ids[static_cast<size_t>(instance->cursor++ % 2)]};
        }
        else if (op.pick == PickMode::RandomOne || op.pick == PickMode::Weighted)
        {
            const auto draw = rng::draw(expected, rng::DrawKind::Choice);
            ids = {op.pick == PickMode::Weighted ? firstId : ids[static_cast<size_t>(draw.toInt() % 2)]};
        }
        for (int32_t copy = 0; copy < 2; ++copy)
            for (const int32_t id : ids)
                buff::rules::admit(expected, h.self, id, context);
        h.fire(TriggerPoint::AfterHit, context);
        CHECK(h.world.hash() == expected.hash());
        CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == hashCanonical(expected.ecs().singleton<RngState>()));
    }
    const auto* instance = buff_test::findBuff(h.world, h.self, parentId);
    REQUIRE(instance != nullptr);
    CHECK(instance->cursor == (op.pick == PickMode::Sequential ? 2 : 0));
    CHECK(h.world.ecs().get<BuffListComponent>(h.other).instances.empty());
}
