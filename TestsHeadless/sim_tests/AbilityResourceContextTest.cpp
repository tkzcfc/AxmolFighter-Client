#include "BuffTestSupport.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/base/Rng.h"
#include "mugen/sim/room/RoomSpawnRules.h"

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 必中能力隔离执行上下文，不让概率或周期影响 HP 断言。
AbilityDef hpAbility(Fixed delta, bool ignoreShield = false)
{
    AbilityDef def;
    def.id          = buff_test::nextAbilityId();
    def.events      = {TriggerPoint::InitAbility};
    def.probability = Fixed::fromInt(100);
    def.intervalSec = Fixed::fromInt(-1);
    auto op         = buff_test::resourceOp(ResourceId::Hp, buff_test::constVal(delta));
    op.ignoreShield = ignoreShield;
    def.ops.push_back(op);
    return def;
}

// 验证统一 HP 入口留下的接收者、实际变化、来源及原因。
void checkHpEvent(const HpEvent& event, Entity target, Fixed delta, HpCause cause, Entity source)
{
    CHECK(event.entity == target);
    CHECK(event.delta == delta);
    CHECK(event.cause == cause);
    CHECK(event.source == source);
}

// 成员事件即使必中也抽样一次；只在触发前的参考副本上推进 RNG。
uint64_t expectedMemberRngHash(const World& world)
{
    World expected = world.clone();
    rng::draw(expected, rng::DrawKind::AbilityProb);
    return hashCanonical(expected.ecs().singleton<RngState>());
}
}  // namespace

TEST_CASE("ability resource context: InitAbility HP uses the admitted applicator without a BuffInstance")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    Fixed delta = Fixed::fromInt(25);
    Entity applicator = h.other;
    SUBCASE("positive HP with an explicit applicator") {}
    SUBCASE("negative HP with an explicit applicator") { delta = -delta; }
    SUBCASE("positive HP defaults to the ability holder") { applicator = {}; }
    SUBCASE("negative HP defaults to the ability holder")
    {
        delta = -delta;
        applicator = {};
    }
    auto& health = h.world.ecs().get<HealthComponent>(h.self);
    health.hp = health.maxHp / Fixed::fromInt(2);
    const Fixed before = health.hp;
    const auto rng = expectedMemberRngHash(h.world);
    const auto buffs = hashCanonical(h.world.ecs().get<BuffListComponent>(h.self));
    REQUIRE(h.world.ecs().get<BuffListComponent>(h.self).instances.empty());
    const int32_t id = h.addAbility(hpAbility(delta));

    buff::rules::admitAbility(h.world, h.self, id, applicator);

    const Entity source = applicator.value != 0 ? applicator : h.self;
    CHECK(health.hp == before + delta);
    const auto& events = h.world.ecs().singleton<EventQueue<HpEvent>>().items;
    REQUIRE(events.size() == 1);
    checkHpEvent(events.front(), h.self, delta, delta > Fixed{} ? HpCause::Heal : HpCause::Dot, source);
    const auto& abilities = h.world.ecs().get<AbilityListComponent>(h.self).instances;
    REQUIRE(abilities.size() == 1);
    CHECK(abilities.front().applicator == source);
    CHECK(hashCanonical(h.world.ecs().get<BuffListComponent>(h.self)) == buffs);
    CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == rng);
}

TEST_CASE("ability resource context: negative HP preserves shield bypass and damage attribution")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    bool ignoreShield = false;
    SUBCASE("shield absorbs part of the resource damage") {}
    SUBCASE("ignoreShield leaves the shield untouched") { ignoreShield = true; }
    auto& health = h.world.ecs().get<HealthComponent>(h.self);
    health.shield = Fixed::fromInt(20);
    const Fixed before = health.hp;
    const auto rng = expectedMemberRngHash(h.world);
    const int32_t id = h.addAbility(hpAbility(Fixed::fromInt(-30), ignoreShield));

    buff::rules::admitAbility(h.world, h.self, id, h.other);

    const auto& events = h.world.ecs().singleton<EventQueue<HpEvent>>().items;
    if (ignoreShield)
    {
        CHECK(health.hp == before - Fixed::fromInt(30));
        CHECK(health.shield == Fixed::fromInt(20));
        REQUIRE(events.size() == 1);
    }
    else
    {
        CHECK(health.hp == before - Fixed::fromInt(10));
        CHECK(health.shield == Fixed{});
        REQUIRE(events.size() == 2);
        checkHpEvent(events.front(), h.self, Fixed::fromInt(20), HpCause::Shield, h.other);
    }
    checkHpEvent(events.back(), h.self, ignoreShield ? Fixed::fromInt(-30) : Fixed::fromInt(-10), HpCause::Dot, h.other);
    CHECK(h.world.ecs().get<BuffListComponent>(h.self).instances.empty());
    CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == rng);
}

TEST_CASE("ability resource context: buff HP ops retain their own applicator and shield semantics")
{
    buff_test::Harness h;
    Fixed delta = Fixed::fromInt(25);
    bool ignoreShield = false;
    Fixed shield;
    SUBCASE("buff healing") {}
    SUBCASE("buff damage") { delta = Fixed::fromInt(-30); }
    SUBCASE("buff damage through shield")
    {
        delta = Fixed::fromInt(-30);
        shield = Fixed::fromInt(20);
    }
    SUBCASE("buff damage bypasses shield")
    {
        delta = Fixed::fromInt(-30);
        shield = Fixed::fromInt(20);
        ignoreShield = true;
    }
    auto& health = h.world.ecs().get<HealthComponent>(h.self);
    health.hp = health.maxHp / Fixed::fromInt(2);
    health.shield = shield;
    const Fixed before = health.hp;
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    auto op = buff_test::resourceOp(ResourceId::Hp, buff_test::constVal(delta));
    op.ignoreShield = ignoreShield;
    def.onEnter.push_back(op);
    BuffContext context;
    context.applicator = h.other;

    h.admit(h.add(def), context);

    const bool absorbed = delta < Fixed{} && shield > Fixed{} && !ignoreShield;
    const Fixed applied = absorbed ? delta + shield : delta;
    CHECK(health.hp == before + applied);
    CHECK(health.shield == (absorbed ? Fixed{} : shield));
    const auto& events = h.world.ecs().singleton<EventQueue<HpEvent>>().items;
    REQUIRE(events.size() == (absorbed ? 2u : 1u));
    if (absorbed)
        checkHpEvent(events.front(), h.self, shield, HpCause::Shield, h.other);
    checkHpEvent(events.back(), h.self, applied, delta > Fixed{} ? HpCause::Heal : HpCause::Dot, h.other);
    REQUIRE(h.world.ecs().get<BuffListComponent>(h.self).instances.size() == 1);
    CHECK(h.world.ecs().get<BuffListComponent>(h.self).instances.front().applicator == h.other);
    CHECK(h.world.ecs().get<AbilityListComponent>(h.self).instances.empty());
}

TEST_CASE("ability resource context: granting a resource ability from a buff preserves its applicator")
{
    buff_test::Harness h;
    const int32_t abilityId = h.addAbility(hpAbility(Fixed::fromInt(-25)));
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    BuffOp grant;
    grant.kind = BuffOpKind::Ability;
    grant.i0 = abilityId;
    def.onEnter.push_back(grant);
    BuffContext context;
    context.applicator = h.other;
    const Fixed before = h.world.ecs().get<HealthComponent>(h.self).hp;

    h.admit(h.add(def), context);

    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == before - Fixed::fromInt(25));
    const auto& events = h.world.ecs().singleton<EventQueue<HpEvent>>().items;
    REQUIRE(events.size() == 1);
    checkHpEvent(events.front(), h.self, Fixed::fromInt(-25), HpCause::Dot, h.other);
    const auto& abilities = h.world.ecs().get<AbilityListComponent>(h.self).instances;
    REQUIRE(abilities.size() == 1);
    CHECK(abilities.front().applicator == h.other);
}

TEST_CASE("ability resource context: later triggers restore the existing serialized ability source")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    auto def = hpAbility(Fixed::fromInt(-25));
    def.events = {TriggerPoint::AfterCastSkill};
    const int32_t id = h.addAbility(def);
    buff::rules::admitAbility(h.world, h.self, id, h.other);
    ByteBuffer snapshot;
    h.world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    REQUIRE(restored.hash() == h.world.hash());
    const auto rng = expectedMemberRngHash(restored);

    SUBCASE("targeted ability event")
    {
        buff::rules::fireAbility(h.world, h.self, id, TriggerPoint::AfterCastSkill);
        buff::rules::fireAbility(restored, h.self, id, TriggerPoint::AfterCastSkill);
    }
    SUBCASE("shared event dispatch")
    {
        buff::rules::fire(h.world, h.self, TriggerPoint::AfterCastSkill);
        buff::rules::fire(restored, h.self, TriggerPoint::AfterCastSkill);
    }
    const auto& events = restored.ecs().singleton<EventQueue<HpEvent>>().items;
    REQUIRE(events.size() == 1);
    checkHpEvent(events.front(), h.self, Fixed::fromInt(-25), HpCause::Dot, h.other);
    CHECK(restored.hash() == h.world.hash());
    CHECK(hashCanonical(restored.ecs().singleton<RngState>()) == rng);
}

TEST_CASE("ability resource context: real configured goods admit their InitAbility once on pickup")
{
    buff_test::Harness h;
    const auto& config = conf::Config::instance();
    const auto& goodsRows = config.table<conf::GoodsConfig>();
    const auto goodsRow = std::find_if(goodsRows.begin(), goodsRows.end(), [&](const auto& row) {
        const auto* ability = config.find<AbilityDef>(row.specialabilityId);
        return row.radius > 0 && row.summonId <= 0 && ability && ability->status == LowerStatus::Lowered &&
               ability->probability == Fixed::fromInt(100) &&
               std::find(ability->events.begin(), ability->events.end(), TriggerPoint::InitAbility) != ability->events.end() &&
               std::any_of(ability->ops.begin(), ability->ops.end(), [](const BuffOp& op) {
                   return op.kind == BuffOpKind::SpawnEffect && op.effect == OpEffect::Active && !op.ids.empty();
               });
    });
    REQUIRE(goodsRow != goodsRows.end());
    const auto& ability = config.get<AbilityDef>(goodsRow->specialabilityId);
    const auto spawnOp = std::find_if(ability.ops.begin(), ability.ops.end(), [](const BuffOp& op) {
        return op.kind == BuffOpKind::SpawnEffect && op.effect == OpEffect::Active && !op.ids.empty();
    });
    REQUIRE(spawnOp != ability.ops.end());
    const Entity goods = room::rules::spawnGoods(h.world, goodsRow->id,
                                                h.world.ecs().get<TransformComponent>(h.self), false);
    REQUIRE(h.world.ecs().alive(goods));
    HitboxesComponent hitboxes;
    hitboxes.damage = h.world.ecs().get<HitboxesComponent>(goods).damage;
    h.world.ecs().add(h.self, hitboxes);
    REQUIRE(h.world.ecs().get<AbilityListComponent>(h.self).instances.empty());

    runInteract(h.world);

    CHECK(h.world.ecs().get<GoodsStateComponent>(goods).collector == h.self);
    const auto& abilities = h.world.ecs().get<AbilityListComponent>(h.self).instances;
    REQUIRE(abilities.size() == 1);
    CHECK(abilities.front().id == ability.id);
    CHECK(abilities.front().applicator == h.self);
    const auto& spawns = h.world.ecs().singleton<EventQueue<SpawnRequest>>().items;
    CHECK(std::any_of(spawns.begin(), spawns.end(), [&](const SpawnRequest& request) {
        return request.kind == SpawnKind::Effect && request.configId == spawnOp->ids.front() && request.owner == h.self;
    }));
    const auto abilityState = hashCanonical(h.world.ecs().get<AbilityListComponent>(h.self));
    const auto spawnCount = spawns.size();
    runInteract(h.world);
    CHECK(hashCanonical(h.world.ecs().get<AbilityListComponent>(h.self)) == abilityState);
    CHECK(spawns.size() == spawnCount);
}
