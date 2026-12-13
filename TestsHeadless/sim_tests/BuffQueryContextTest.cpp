#include "BuffTestSupport.h"
#include "mugen/sim/buff/AbilityRules.h"
#include "mugen/sim/buff/BuffInternal.h"
#include <type_traits>
#include <utility>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;
using buff::detail::Query;

static_assert(std::is_aggregate_v<Query>);
static_assert(std::is_same_v<decltype(Query::world), const World&>);
static_assert(std::is_same_v<decltype(Query::self), const Entity>);
static_assert(std::is_same_v<decltype(Query::serial), const uint32_t>);
static_assert(std::is_same_v<decltype(Query::reg), const Fixed>);
static_assert(std::is_same_v<decltype(Query::fromAbility), const bool>);
static_assert(std::is_same_v<decltype(buff::detail::findInstance(std::declval<const World&>(), Entity{}, 0)),
                             const BuffInstance*>);
static_assert(std::is_same_v<decltype(buff::detail::findInstance(std::declval<World&>(), Entity{}, 0)),
                             BuffInstance*>);
static_assert(std::is_same_v<decltype(&buff::detail::evalValue), Fixed (*)(const Query&, const ValueExpr&)>);
static_assert(std::is_same_v<decltype(&buff::detail::evalPredicate), bool (*)(const Query&, const Predicate&)>);

TEST_CASE("buff query: const evaluation preserves world and execution state")
{
    buff_test::Harness h;
    BuffInstance instance;
    instance.serial = 71;
    instance.stacks = 3;
    instance.damage = "7"_fx;
    instance.eventTarget = h.other;
    h.world.ecs().get<BuffListComponent>(h.self).instances.push_back(instance);
    h.world.ecs().get<AbilityListComponent>(h.self).hitCritical = true;
    h.world.ecs().get<HealthComponent>(h.other).mp = "9"_fx;
    buff::detail::Exec exec;
    exec.world = &h.world;
    exec.self = h.self;
    exec.serial = instance.serial;
    exec.reg = "5"_fx;
    exec.fromAbility = true;
    const World& world = h.world;
    const Query query{world, exec.self, exec.serial, exec.reg, exec.fromAbility};
    ValueExpr value;
    value.kind = ValueKind::PerStack;
    value.a = "2"_fx;
    Predicate target;
    target.kind = PredKind::Misc;
    target.subKind = static_cast<int32_t>(MiscCheck::MpEnough);
    target.subject = Subject::EventTarget;
    target.min = "8"_fx;
    Predicate critical;
    critical.kind = PredKind::Event;
    critical.subKind = static_cast<int32_t>(EventCheck::AbilityCrit);
    const auto before = world.hash();
    const auto seen = h.world.buffChain().seen;
    const auto depth = h.world.buffChain().depth;
    for (int i = 0; i < 3; ++i)
    {
        CHECK(buff::detail::evalValue(query, value) == "6"_fx);
        value.kind = ValueKind::LastDamage;
        CHECK(buff::detail::evalValue(query, value) == "14"_fx);
        value.kind = ValueKind::Reg;
        CHECK(buff::detail::evalValue(query, value) == "10"_fx);
        value.kind = ValueKind::PerStack;
        CHECK(buff::detail::evalPredicate(query, target));
        CHECK(buff::detail::evalPredicate(query, critical));
    }
    CHECK(world.hash() == before);
    CHECK(exec.reg == "5"_fx);
    CHECK(query.reg == exec.reg);
    CHECK(h.world.buffChain().seen == seen);
    CHECK(h.world.buffChain().depth == depth);
}

TEST_CASE("buff query: identity lookup follows replaced storage and samples register by value")
{
    buff_test::Harness h;
    BuffInstance instance;
    instance.serial = 72;
    instance.stacks = 2;
    auto& instances = h.world.ecs().get<BuffListComponent>(h.self).instances;
    instances.push_back(instance);
    const World& world = h.world;
    Fixed reg = "4"_fx;
    const Query query{world, h.self, instance.serial, reg, false};
    ValueExpr value;
    value.kind = ValueKind::PerStack;
    value.a = "1"_fx;
    CHECK(buff::detail::evalValue(query, value) == "2"_fx);
    // 交换存储模拟回调替换列表；查询只保留身份，不保留旧实例地址。
    instance.stacks = 6;
    instance.removing = true;
    std::vector<BuffInstance> replacement{instance};
    instances.swap(replacement);
    replacement.clear();
    CHECK(buff::detail::evalValue(query, value) == "6"_fx);
    const auto* found = buff::detail::findInstance(world, h.self, instance.serial);
    REQUIRE(found != nullptr);
    CHECK(found->removing);
    reg = "9"_fx;
    value.kind = ValueKind::Reg;
    CHECK(buff::detail::evalValue(query, value) == "4"_fx);
    CHECK(buff::detail::evalValue(Query{world, h.self, instance.serial, reg, false}, value) == "9"_fx);
    instances.clear();
    CHECK(buff::detail::findInstance(world, h.self, instance.serial) == nullptr);
    value.kind = ValueKind::PerStack;
    CHECK(buff::detail::evalValue(query, value) == "1"_fx);
}

TEST_CASE("ability roots: inactive delivery retains stale history and birth checks relookup")
{
    buff_test::Harness h;
    AbilityInstance ability;
    ability.serial = 73;
    const Entity stale = h.world.ecs().create();
    h.world.ecs().destroy(stale);
    h.world.ecs().flushDestroyed();
    const Entity root = h.world.ecs().create();
    ability.rootEffects.push_back(stale);
    h.world.ecs().get<AbilityListComponent>(h.self).instances.push_back(ability);
    const AbilityRef creator{h.self, ability.serial};
    const auto before = h.world.hash();
    CHECK(buff::rules::validRootCreator(h.world, {}));
    CHECK(buff::rules::validRootCreator(h.world, creator));
    CHECK_FALSE(buff::rules::validRootCreator(h.world, {h.self, 0}));
    CHECK_FALSE(buff::rules::validRootCreator(h.world, {{}, ability.serial}));
    CHECK_FALSE(buff::rules::validRootCreator(h.world, {h.self, ability.serial + 1}));
    CHECK_FALSE(buff::rules::continueRootBirth(h.world, root, creator));
    CHECK(h.world.hash() == before);
    buff::rules::registerRoot(h.world, creator, root);
    const auto registered = h.world.hash();
    CHECK(buff::rules::continueRootBirth(h.world, root, creator));
    CHECK_FALSE(buff::rules::continueRootBirth(h.world, stale, creator));
    CHECK(h.world.hash() == registered);
    const auto* current = buff::detail::findAbility(h.world, h.self, ability.serial);
    REQUIRE(current != nullptr);
    CHECK_FALSE(current->active);
    CHECK(current->rootEffects == std::vector<Entity>{stale, root});
    SUBCASE("root recycling label stops birth without deleting history")
    {
        h.world.ecs().add(root, DespawningComponent{});
        CHECK_FALSE(buff::rules::continueRootBirth(h.world, root, creator));
        CHECK(buff::detail::findAbility(h.world, h.self, ability.serial)->rootEffects ==
              std::vector<Entity>{stale, root});
    }
    SUBCASE("holder recycling label rejects delivery and continuation")
    {
        h.world.ecs().add(h.self, DespawningComponent{});
        CHECK_FALSE(buff::rules::validRootCreator(h.world, creator));
        CHECK_FALSE(buff::rules::continueRootBirth(h.world, root, creator));
    }
    SUBCASE("removed creator is observed at the next callback boundary")
    {
        h.world.ecs().get<AbilityListComponent>(h.self).instances.clear();
        CHECK_FALSE(buff::rules::continueRootBirth(h.world, root, creator));
        CHECK(buff::rules::continueRootBirth(h.world, root, {}));
    }
}
