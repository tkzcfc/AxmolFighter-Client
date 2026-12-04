#include "BuffTestSupport.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/base/Rng.h"
#include "mugen/sim/effect/EffectRules.h"

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 仅验证已配置能力；测试显式准入，不假设存在实际游戏授予入口。
AbilityDef configuredCriticalAbility()
{
    const auto def = conf::Config::instance().get<AbilityDef>(50500);
    REQUIRE(def.status == LowerStatus::Lowered);
    REQUIRE(def.events.size() == 1);
    REQUIRE(def.events.front() == TriggerPoint::AfterHit);
    REQUIRE(def.conditions.size() == 1);
    REQUIRE(def.conditions.front().kind == PredKind::Event);
    REQUIRE(def.conditions.front().subKind == static_cast<int32_t>(EventCheck::AbilityCrit));
    REQUIRE(def.conditions.front().sourceId == 1);
    REQUIRE(def.conditions.front().effect == OpEffect::Active);
    REQUIRE(def.probability == Fixed::fromInt(100));
    REQUIRE(def.cd == Fixed::fromInt(5));
    REQUIRE(def.intervalSec == Fixed::fromInt(-1));
    REQUIRE(def.ops.size() == 1);
    REQUIRE(def.ops.front().kind == BuffOpKind::SpawnEffect);
    REQUIRE(def.ops.front().effect == OpEffect::Active);
    REQUIRE(def.ops.front().ids == std::vector<int32_t>{299998});
    return def;
}

// 复用已配置谓词和特效，只改测试的概率、冷却及触发时机。
AbilityDef criticalFixture(Fixed probability = Fixed::fromInt(100))
{
    auto def = configuredCriticalAbility();
    def.id = buff_test::nextAbilityId();
    def.probability = probability;
    def.cd = {};
    def.cdPvp = {};
    return def;
}

// 参考路径直接请求相同特效，独立核对既有主人、位姿和来源语义。
void expectConfiguredEffect(World& world, Entity holder, const AbilityDef& def)
{
    SourceContext source;
    source.skillId = -1;
    for (const int32_t id : def.ops.front().ids)
        effect::rules::spawnFromRole(world, holder, id, source);
}
}  // namespace

TEST_CASE("ability event context: configured 50500 requires a critical AfterHit and retains effect ownership")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    const auto def = configuredCriticalAbility();
    const Entity target = buff_test::spawnActor(h.world, 4, 4, 2);
    h.world.ecs().get<TransformComponent>(h.self).position.x = Fixed::fromInt(10);
    h.world.ecs().get<TransformComponent>(h.other).position.x = Fixed::fromInt(-1000);
    h.world.ecs().get<TransformComponent>(target).position.x = Fixed::fromInt(1000);
    buff::rules::admitAbility(h.world, h.self, def.id, h.other);
    BuffContext event;
    event.target = target;
    event.skillId = 707;
    bool critical = false;
    SUBCASE("noncritical hit does not trigger the configured ability") {}
    SUBCASE("critical hit triggers the configured ability") { critical = true; }
    event.critical = critical;
    const auto beforeRng = hashCanonical(h.world.ecs().singleton<RngState>());
    const auto beforeHealth = hashCanonical(h.world.ecs().get<HealthComponent>(target));
    World expected = h.world.clone();
    if (critical)
        expectConfiguredEffect(expected, h.self, def);

    h.fire(TriggerPoint::AfterHit, event);

    const auto& spawns = h.world.ecs().singleton<EventQueue<SpawnRequest>>().items;
    REQUIRE(spawns.size() == (critical ? 1u : 0u));
    CHECK(hashCanonical(h.world.ecs().singleton<EventQueue<SpawnRequest>>()) ==
          hashCanonical(expected.ecs().singleton<EventQueue<SpawnRequest>>()));
    if (critical)
    {
        CHECK(spawns.front().kind == SpawnKind::Effect);
        CHECK(spawns.front().configId == 299998);
        CHECK(spawns.front().owner == h.self);
        CHECK(spawns.front().owner != h.other);
        CHECK(spawns.front().owner != target);
    }
    const auto& abilities = h.world.ecs().get<AbilityListComponent>(h.self).instances;
    REQUIRE(abilities.size() == 1);
    CHECK(abilities.front().id == def.id);
    CHECK(abilities.front().applicator == h.other);
    CHECK(abilities.front().cdLeft == (critical ? def.cd : Fixed{}));
    CHECK(h.world.ecs().get<BuffListComponent>(h.self).instances.empty());
    CHECK(h.world.ecs().get<BuffListComponent>(h.other).instances.empty());
    CHECK(h.world.ecs().get<BuffListComponent>(target).instances.empty());
    CHECK(hashCanonical(h.world.ecs().get<HealthComponent>(target)) == beforeHealth);
    CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == beforeRng);
}

TEST_CASE("ability event context: replayed contexts preserve snapshot clone and probability draw ordering")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    const auto def = criticalFixture(Fixed::fromInt(37));
    const int32_t id = h.addAbility(def);
    buff::rules::admitAbility(h.world, h.self, id, h.other);
    World expected = h.world.clone();
    World cloned = h.world.clone();
    ByteBuffer snapshot;
    h.world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    REQUIRE(restored.hash() == h.world.hash());

    for (const bool critical : {false, true, false, true, false})
    {
        INFO("critical=" << critical);
        BuffContext event;
        event.target = h.other;
        event.critical = critical;
        const auto beforeRng = hashCanonical(h.world.ecs().singleton<RngState>());
        if (critical && rng::draw(expected, rng::DrawKind::AbilityProb) <= def.probability)
            expectConfiguredEffect(expected, h.self, def);

        for (World* world : {&h.world, &cloned, &restored})
            buff::rules::fire(*world, h.self, TriggerPoint::AfterHit, event);

        CHECK(h.world.hash() == expected.hash());
        CHECK(cloned.hash() == expected.hash());
        CHECK(restored.hash() == expected.hash());
        const auto afterRng = hashCanonical(h.world.ecs().singleton<RngState>());
        if (critical)
            CHECK(afterRng != beforeRng);
        else
            CHECK(afterRng == beforeRng);
        CHECK(afterRng == hashCanonical(expected.ecs().singleton<RngState>()));
    }
}

TEST_CASE("ability event context: critical events do not leak into later Init Time or default triggers")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    h.setTickSeconds(1);
    auto def = criticalFixture();
    def.events = {TriggerPoint::AfterHit, TriggerPoint::InitAbility, TriggerPoint::AbilityTime};
    def.intervalSec = Fixed::fromInt(1);
    const int32_t id = h.addAbility(def);
    buff::rules::admitAbility(h.world, h.self, id, h.other);
    REQUIRE(h.world.ecs().singleton<EventQueue<SpawnRequest>>().items.empty());
    BuffContext critical;
    critical.target = h.other;
    critical.critical = true;
    h.fire(TriggerPoint::AfterHit, critical);
    REQUIRE(h.world.ecs().singleton<EventQueue<SpawnRequest>>().items.size() == 1);
    World cloned = h.world.clone();
    ByteBuffer snapshot;
    h.world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    REQUIRE(restored.hash() == h.world.hash());
    const auto beforeRng = hashCanonical(h.world.ecs().singleton<RngState>());

    for (World* world : {&h.world, &cloned, &restored})
    {
        buff::rules::fire(*world, h.self, TriggerPoint::AfterHit);
        buff::rules::fireAbility(*world, h.self, id, TriggerPoint::AfterHit);
        buff::rules::fire(*world, h.self, TriggerPoint::InitAbility);
        buff::rules::admitAbility(*world, h.self, id, h.other);
        buff::rules::fire(*world, h.self, TriggerPoint::AbilityTime);
        buff::rules::tick(*world);
        CHECK(world->ecs().singleton<EventQueue<SpawnRequest>>().items.size() == 1);
        CHECK(world->ecs().get<BuffListComponent>(h.self).instances.empty());
        CHECK(hashCanonical(world->ecs().singleton<RngState>()) == beforeRng);
        const auto& abilities = world->ecs().get<AbilityListComponent>(h.self).instances;
        REQUIRE(abilities.size() == 1);
        CHECK(abilities.front().applicator == h.other);
    }
    CHECK(cloned.hash() == h.world.hash());
    CHECK(restored.hash() == h.world.hash());

    for (World* world : {&h.world, &cloned, &restored})
    {
        buff::rules::fire(*world, h.self, TriggerPoint::AfterHit, critical);
        buff::rules::fire(*world, h.self, TriggerPoint::AfterHit);
        CHECK(world->ecs().singleton<EventQueue<SpawnRequest>>().items.size() == 2);
        CHECK(hashCanonical(world->ecs().singleton<RngState>()) == beforeRng);
    }
    CHECK(cloned.hash() == h.world.hash());
    CHECK(restored.hash() == h.world.hash());
}

TEST_CASE("ability event context: ordinary Buff critical predicates retain instance attribution and current event state")
{
    for (const EventCheck check : {EventCheck::Crit, EventCheck::AbilityCrit})
    {
        INFO("event predicate=" << static_cast<int32_t>(check));
        buff_test::Harness h;
        h.world.setDrawPolicy(nullptr);
        auto def = buff_test::makeBuff(buff_test::nextBuffId());
        def.lifecycle.executeType = 3;
        def.activation.beginOn = TriggerPoint::AfterHit;
        Predicate pred;
        pred.kind = PredKind::Event;
        pred.subKind = static_cast<int32_t>(check);
        def.activation.conditions.push_back(pred);
        auto op = buff_test::resourceOp(ResourceId::Hp, buff_test::constVal(Fixed::fromInt(-7)));
        op.when = pred;
        def.onBegin.push_back(op);
        BuffContext admission;
        admission.applicator = h.other;
        admission.boundSkill = 808;
        const int32_t id = h.add(def);
        h.admit(id, admission);
        const auto beforeRng = hashCanonical(h.world.ecs().singleton<RngState>());
        Fixed expectedHp = h.world.ecs().get<HealthComponent>(h.self).hp;
        for (const bool critical : {false, true, false, true})
        {
            BuffContext event;
            event.target = h.other;
            event.critical = critical;
            h.fire(TriggerPoint::AfterHit, event);
            if (critical)
                expectedHp -= Fixed::fromInt(7);
            CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == expectedHp);
            const auto* instance = buff_test::findBuff(h.world, h.self, id);
            REQUIRE(instance != nullptr);
            CHECK(instance->serial != 0);
            CHECK(instance->critical == critical);
            CHECK(instance->eventTarget == h.other);
            CHECK(instance->applicator == admission.applicator);
            CHECK(instance->boundSkill == admission.boundSkill);
            CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == beforeRng);
        }
        const auto& events = h.world.ecs().singleton<EventQueue<HpEvent>>().items;
        REQUIRE(events.size() == 2);
        for (const auto& event : events)
        {
            CHECK(event.entity == h.self);
            CHECK(event.source == h.other);
            CHECK(event.delta == Fixed::fromInt(-7));
            CHECK(event.cause == HpCause::Dot);
        }
        CHECK(h.world.ecs().get<AbilityListComponent>(h.self).instances.empty());
    }
}

TEST_CASE("ability event context: other event predicates remain instance only")
{
    for (const EventCheck check : {EventCheck::Crit, EventCheck::TargetDead, EventCheck::DarkHit,
                                  EventCheck::LightHit, EventCheck::UseTp})
    {
        INFO("event predicate=" << static_cast<int32_t>(check));
        buff_test::Harness h;
        h.world.setDrawPolicy(nullptr);
        auto def = criticalFixture();
        def.conditions.front().subKind = static_cast<int32_t>(check);
        const int32_t id = h.addAbility(def);
        buff::rules::admitAbility(h.world, h.self, id, h.other);
        BuffContext event;
        event.target = h.other;
        event.critical = true;
        event.targetDead = true;
        event.effectId = 909;
        event.tpSpent = Fixed::fromInt(10);
        const auto before = h.world.hash();

        h.fire(TriggerPoint::AfterHit, event);

        CHECK(h.world.ecs().singleton<EventQueue<SpawnRequest>>().items.empty());
        CHECK(h.world.hash() == before);
    }
}
