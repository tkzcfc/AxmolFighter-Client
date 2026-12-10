#include "BuffTestSupport.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/base/Rng.h"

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

// 复用已配置谓词和特效；合成授予不作为自然授予或真实命中生产者的证据。
AbilityDef criticalFixture(Fixed probability = Fixed::fromInt(100))
{
    auto def = configuredCriticalAbility();
    def.id = buff_test::nextAbilityId();
    def.probability = probability;
    def.cd = {};
    def.cdPvp = {};
    return def;
}

// 只有参考世界写入文档化的成员目标，并独立消耗条件判定之前的一次概率抽样。
void expectMemberEvent(World& expected, Entity holder, Entity target)
{
    auto& instances = expected.ecs().get<AbilityListComponent>(holder).instances;
    REQUIRE(instances.size() == 1);
    instances.front().target = target;
    rng::draw(expected, rng::DrawKind::AbilityProb);
}

// 同步触发后重新取得值，不跨公开入口保留组件或实例引用。
AbilityInstance onlyAbility(const World& world, Entity holder)
{
    const auto& instances = world.ecs().get<AbilityListComponent>(holder).instances;
    REQUIRE(instances.size() == 1);
    return instances.front();
}

// 规范字节也必须一致，不能只依赖实例字段或哈希的局部观察。
std::vector<uint8_t> bytes(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    return {buffer.data(), buffer.data() + buffer.len()};
}

// 参考路径不触发能力消费者，完整核对每步状态和随机流。
void matched(const World& expected, const World& actual)
{
    CHECK(actual.frame() == expected.frame());
    CHECK(actual.hash() == expected.hash());
    CHECK(hashCanonical(actual.ecs().singleton<RngState>()) == hashCanonical(expected.ecs().singleton<RngState>()));
    CHECK(bytes(actual) == bytes(expected));
}
}  // namespace

TEST_CASE("ability event context: configured 50500 ignores manual critical payload outside holder hit scope")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    const auto def = configuredCriticalAbility();
    const Entity target = buff_test::spawnActor(h.world, 4, 4, 2);
    h.world.ecs().get<TransformComponent>(h.self).position.x = Fixed::fromInt(10);
    h.world.ecs().get<TransformComponent>(h.other).position.x = Fixed::fromInt(-1000);
    h.world.ecs().get<TransformComponent>(target).position.x = Fixed::fromInt(1000);
    buff::rules::admitAbility(h.world, h.self, def.id, h.other);
    const auto admitted = onlyAbility(h.world, h.self);
    REQUIRE(admitted.serial != 0);
    REQUIRE(admitted.applicator == h.other);
    BuffContext event;
    event.target = target;
    event.skillId = 707;
    bool critical = false;
    SUBCASE("noncritical hit does not trigger the configured ability") {}
    SUBCASE("manual critical payload also has no active hit scope") { critical = true; }
    event.critical = critical;
    const auto beforeRng = hashCanonical(h.world.ecs().singleton<RngState>());
    const auto beforeHealth = hashCanonical(h.world.ecs().get<HealthComponent>(target));
    World expected = h.world.clone();
    expectMemberEvent(expected, h.self, event.target);

    h.fire(TriggerPoint::AfterHit, event);

    const auto& spawns = h.world.ecs().singleton<EventQueue<SpawnRequest>>().items;
    REQUIRE(spawns.empty());
    CHECK(hashCanonical(h.world.ecs().singleton<EventQueue<SpawnRequest>>()) ==
          hashCanonical(expected.ecs().singleton<EventQueue<SpawnRequest>>()));
    const auto after = onlyAbility(h.world, h.self);
    CHECK(after.id == def.id);
    CHECK(after.serial == admitted.serial);
    CHECK(after.applicator == h.other);
    CHECK(after.applicator != h.self);
    CHECK(after.applicator != target);
    CHECK(after.target == target);
    CHECK(after.boundSkill == admitted.boundSkill);
    CHECK(after.cdLeft == Fixed{});
    CHECK_FALSE(after.active);
    CHECK(after.rootEffects == admitted.rootEffects);
    CHECK_FALSE(h.world.ecs().get<AbilityListComponent>(h.self).hitCritical);
    CHECK(h.world.ecs().get<BuffListComponent>(h.self).instances.empty());
    CHECK(h.world.ecs().get<BuffListComponent>(h.other).instances.empty());
    CHECK(h.world.ecs().get<BuffListComponent>(target).instances.empty());
    CHECK(hashCanonical(h.world.ecs().get<HealthComponent>(target)) == beforeHealth);
    CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) != beforeRng);
    matched(expected, h.world);
}

TEST_CASE("ability event context: manual replay preserves membership clone snapshot bytes and independent draw ordering")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    const auto def = criticalFixture(Fixed::fromInt(37));
    const int32_t id = h.addAbility(def);
    buff::rules::admitAbility(h.world, h.self, id, h.other);
    const auto admitted = onlyAbility(h.world, h.self);
    World expected = h.world.clone();
    World cloned = h.world.clone();
    ByteBuffer snapshot;
    h.world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    matched(expected, cloned);
    matched(expected, restored);

    for (const bool critical : {false, true, false, true, false})
    {
        INFO("critical=" << critical);
        BuffContext event;
        event.target = critical ? h.self : h.other;
        event.critical = critical;
        event.skillId = 707;
        // 非成员事件和未安装实例既不覆盖目标，也不抽样；手工载荷不能扩大成员集。
        for (World* world : {&h.world, &cloned, &restored})
        {
            buff::rules::fire(*world, h.self, TriggerPoint::BeforeHit, event);
            matched(expected, *world);
            buff::rules::fireAbility(*world, h.other, id, TriggerPoint::AfterHit);
            matched(expected, *world);
        }
        const auto beforeRng = hashCanonical(h.world.ecs().singleton<RngState>());
        expectMemberEvent(expected, h.self, event.target);

        for (World* world : {&h.world, &cloned, &restored})
        {
            buff::rules::fire(*world, h.self, TriggerPoint::AfterHit, event);
            matched(expected, *world);
            CHECK(world->ecs().singleton<EventQueue<SpawnRequest>>().items.empty());
            const auto after = onlyAbility(*world, h.self);
            CHECK(after.serial == admitted.serial);
            CHECK(after.applicator == h.other);
            CHECK(after.target == event.target);
            CHECK_FALSE(after.active);
            CHECK(after.cdLeft == Fixed{});
            CHECK(after.rootEffects == admitted.rootEffects);
            CHECK_FALSE(world->ecs().get<AbilityListComponent>(h.self).hitCritical);
        }
        const auto afterRng = hashCanonical(h.world.ecs().singleton<RngState>());
        CHECK(afterRng != beforeRng);
        CHECK(afterRng == hashCanonical(expected.ecs().singleton<RngState>()));
        // 独立消费者紧随每次成员事件，核对漏抽或多抽对后续顺序的影响。
        const Fixed nextChoice = rng::draw(expected, rng::DrawKind::Choice);
        for (World* world : {&h.world, &cloned, &restored})
        {
            CHECK(rng::draw(*world, rng::DrawKind::Choice) == nextChoice);
            matched(expected, *world);
        }
    }
}

TEST_CASE("ability event context: no period critical fixture retains new only INIT nil refresh and neutral replay")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    h.setTickSeconds(1);
    auto def = criticalFixture();
    def.events = {TriggerPoint::AfterHit, TriggerPoint::InitAbility, TriggerPoint::AbilityTime};
    def.bindSkillType = 1;
    REQUIRE(def.intervalSec == Fixed::fromInt(-1));
    const int32_t id = h.addAbility(def);
    World initReference = h.world.clone();
    rng::draw(initReference, rng::DrawKind::AbilityProb);
    buff::rules::admitAbility(h.world, h.self, id, h.other, 707);
    REQUIRE(h.world.ecs().singleton<EventQueue<SpawnRequest>>().items.empty());
    CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == hashCanonical(initReference.ecs().singleton<RngState>()));
    const auto admitted = onlyAbility(h.world, h.self);
    REQUIRE(admitted.serial != 0);
    REQUIRE(admitted.boundSkill == 707);
    REQUIRE(admitted.target == Entity{});
    REQUIRE_FALSE(admitted.active);
    BuffContext critical;
    critical.target = h.other;
    critical.skillId = 707;
    critical.critical = true;
    const BuffContext neutral;
    World expected = h.world.clone();
    expectMemberEvent(expected, h.self, critical.target);
    h.fire(TriggerPoint::AfterHit, critical);
    matched(expected, h.world);
    REQUIRE(h.world.ecs().singleton<EventQueue<SpawnRequest>>().items.empty());
    REQUIRE(onlyAbility(h.world, h.self).target == h.other);
    World cloned = h.world.clone();
    ByteBuffer snapshot;
    h.world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    matched(expected, cloned);
    matched(expected, restored);

    // 只在三个明确的成员点调用；参考路径只写目标和抽样，不执行能力入口。
    const auto member = [&](TriggerPoint point, const BuffContext& event) {
        expectMemberEvent(expected, h.self, event.target);
        for (World* world : {&h.world, &cloned, &restored})
        {
            buff::rules::fire(*world, h.self, point, event);
            matched(expected, *world);
            CHECK(world->ecs().singleton<EventQueue<SpawnRequest>>().items.empty());
            CHECK(world->ecs().get<BuffListComponent>(h.self).instances.empty());
            const auto after = onlyAbility(*world, h.self);
            CHECK(after.serial == admitted.serial);
            CHECK(after.applicator == h.other);
            CHECK(after.boundSkill == 707);
            CHECK(after.target == event.target);
            CHECK_FALSE(after.active);
            CHECK(after.cdLeft == Fixed{});
            CHECK(after.rootEffects == admitted.rootEffects);
            CHECK_FALSE(world->ecs().get<AbilityListComponent>(h.self).hitCritical);
        }
    };
    // nil 刷新保留已有绑定和非空目标；若重新执行 INIT，目标与 RNG 都会改变。
    for (World* world : {&h.world, &cloned, &restored})
    {
        buff::rules::admitAbility(*world, h.self, id, h.self);
        matched(expected, *world);
        CHECK(onlyAbility(*world, h.self).target == h.other);
        CHECK(onlyAbility(*world, h.self).boundSkill == 707);
    }
    member(TriggerPoint::AfterHit, neutral);
    expectMemberEvent(expected, h.self, {});
    for (World* world : {&h.world, &cloned, &restored})
    {
        buff::rules::fireAbility(*world, h.self, id, TriggerPoint::AfterHit);
        matched(expected, *world);
    }
    member(TriggerPoint::InitAbility, neutral);
    member(TriggerPoint::AbilityTime, neutral);
    for (World* world : {&h.world, &cloned, &restored})
    {
        buff::rules::fire(*world, h.self, TriggerPoint::None, neutral);
        buff::rules::tick(*world);
        matched(expected, *world);
        CHECK(world->ecs().singleton<EventQueue<SpawnRequest>>().items.empty());
    }
    member(TriggerPoint::AfterHit, critical);
    member(TriggerPoint::AfterHit, neutral);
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
            CHECK(instance->boundSkill == -1);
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

TEST_CASE("ability event context: unsupported generic Buff predicate payloads never activate an Ability")
{
    for (const EventCheck check : {EventCheck::Crit, EventCheck::TargetDead, EventCheck::DarkHit,
                                  EventCheck::LightHit, EventCheck::UseTp})
    {
        INFO("event predicate=" << static_cast<int32_t>(check));
        buff_test::Harness h;
        h.world.setDrawPolicy(nullptr);
        auto def = criticalFixture();
        // 直接构造不受支持的普通 Buff 条件负载，只证明运行边界拒绝，不代表有效配置。
        def.conditions.front().sourceId = 0;
        def.conditions.front().subKind = static_cast<int32_t>(check);
        const int32_t id = h.addAbility(def);
        buff::rules::admitAbility(h.world, h.self, id, h.other);
        BuffContext event;
        event.target = h.other;
        event.critical = true;
        event.targetDead = true;
        event.effectId = 909;
        event.tpSpent = Fixed::fromInt(10);
        const auto admitted = onlyAbility(h.world, h.self);
        const auto beforeRng = hashCanonical(h.world.ecs().singleton<RngState>());
        World expected = h.world.clone();
        expectMemberEvent(expected, h.self, event.target);

        h.fire(TriggerPoint::AfterHit, event);

        CHECK(h.world.ecs().singleton<EventQueue<SpawnRequest>>().items.empty());
        const auto after = onlyAbility(h.world, h.self);
        CHECK(after.serial == admitted.serial);
        CHECK(after.applicator == h.other);
        CHECK(after.target == event.target);
        CHECK_FALSE(after.active);
        CHECK(after.cdLeft == Fixed{});
        CHECK(after.rootEffects == admitted.rootEffects);
        CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) != beforeRng);
        matched(expected, h.world);
    }
}
