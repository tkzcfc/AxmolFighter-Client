#include "doctest.h"
#include "mugen/sim/World.h"
#include "mugen/sim/room/CampHealthSummary.h"
#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 直接构造查询所需事实，避免引入出生、配置或胜负规则。
Entity addCampHero(World& world, EntityCamp camp, Fixed hp, Fixed maxHp)
{
    const Entity entity = world.ecs().create();
    IdentityComponent identity;
    identity.camp = camp;
    identity.playerSlot = 0;
    world.ecs().add(entity, identity);
    world.ecs().add(entity, RoleStateComponent{});
    HealthComponent health;
    health.hp = hp;
    health.maxHp = maxHp;
    world.ecs().add(entity, health);
    return entity;
}
}  // namespace

TEST_CASE("CampHealthSummary includes dead heroes and excludes ineligible entities without world writes")
{
    World world;
    addCampHero(world, EntityCamp::Our, "2"_fx, "5"_fx);
    const Entity dead = addCampHero(world, EntityCamp::Our, "1"_fx, "7"_fx);
    auto& state = world.ecs().get<RoleStateComponent>(dead);
    state.state = RoleStateId::Death;
    state.deathRequested = true;
    world.ecs().get<HealthComponent>(dead).dead = true;
    const Entity zeroHp = addCampHero(world, EntityCamp::Our, {}, "3"_fx);
    world.ecs().get<HealthComponent>(zeroHp).dead = true;

    const Entity inactive = addCampHero(world, EntityCamp::Enemy, "100"_fx, "100"_fx);
    world.ecs().add(inactive, InactiveComponent{});
    const Entity despawning = addCampHero(world, EntityCamp::Enemy, "100"_fx, "100"_fx);
    world.ecs().add(despawning, DespawningComponent{});
    const Entity nonhero = addCampHero(world, EntityCamp::Enemy, "100"_fx, "100"_fx);
    world.ecs().get<IdentityComponent>(nonhero).roleType = EntityRoleType::kSummon;
    const Entity noSlot = addCampHero(world, EntityCamp::Enemy, "100"_fx, "100"_fx);
    world.ecs().get<IdentityComponent>(noSlot).playerSlot.reset();
    const Entity noState = addCampHero(world, EntityCamp::Enemy, "100"_fx, "100"_fx);
    world.ecs().remove<RoleStateComponent>(noState);
    const Entity noHealth = addCampHero(world, EntityCamp::Enemy, "100"_fx, "100"_fx);
    world.ecs().remove<HealthComponent>(noHealth);
    const Entity noIdentity = addCampHero(world, EntityCamp::Enemy, "100"_fx, "100"_fx);
    world.ecs().remove<IdentityComponent>(noIdentity);

    const uint64_t before = world.hash();
    const World& readOnly = world;
    const auto summary = room::queryCampHealthSummary(readOnly);
    REQUIRE(summary.hpSum.size() == 1);
    REQUIRE(summary.maxHpSum.size() == 1);
    REQUIRE(summary.ratios.size() == 1);
    const int32_t camp = static_cast<int32_t>(EntityCamp::Our);
    CHECK(summary.hpSum.at(camp) == "3"_fx);
    CHECK(summary.maxHpSum.at(camp) == "15"_fx);
    CHECK(summary.ratios.at(camp) == Fixed::ratio(1, 5));
    CHECK(room::queryCampHealthSummary(readOnly).ratios == summary.ratios);
    CHECK(world.hash() == before);
}

TEST_CASE("CampHealthSummary orders camps and divides only after raw Fixed accumulation")
{
    World world;
    addCampHero(world, EntityCamp::Enemy, Fixed::fromRaw(1), Fixed::fromRaw(3));
    addCampHero(world, EntityCamp::Our, "7"_fx, "4"_fx);
    addCampHero(world, EntityCamp::Enemy, Fixed::fromRaw(2), Fixed::fromRaw(4));
    addCampHero(world, EntityCamp::Our, "-1"_fx, "5"_fx);

    const auto summary = room::queryCampHealthSummary(world);
    REQUIRE(summary.ratios.size() == 2);
    std::vector<int32_t> camps;
    for (const auto& [camp, ratio] : summary.ratios)
    {
        (void)ratio;
        camps.push_back(camp);
    }
    const std::vector<int32_t> expected{static_cast<int32_t>(EntityCamp::Our),
                                        static_cast<int32_t>(EntityCamp::Enemy)};
    CHECK(camps == expected);
    const int32_t enemy = static_cast<int32_t>(EntityCamp::Enemy);
    CHECK(summary.hpSum.at(enemy).raw == 3);
    CHECK(summary.maxHpSum.at(enemy).raw == 7);
    CHECK(summary.ratios.at(enemy).raw == (3 * Fixed::kOne) / 7);
    const int32_t ours = static_cast<int32_t>(EntityCamp::Our);
    CHECK(summary.hpSum.at(ours) == "6"_fx);
    CHECK(summary.maxHpSum.at(ours) == "9"_fx);
    CHECK(summary.ratios.at(ours) == Fixed::ratio(2, 3));
}

TEST_CASE("CampHealthSummary preserves empty zero and nonpositive maximum facts")
{
    World world;
    const auto empty = room::queryCampHealthSummary(world);
    CHECK(empty.hpSum.empty());
    CHECK(empty.maxHpSum.empty());
    CHECK(empty.ratios.empty());

    addCampHero(world, EntityCamp::Our, "2"_fx, "3"_fx);
    addCampHero(world, EntityCamp::Our, "1"_fx, "-3"_fx);
    addCampHero(world, EntityCamp::Enemy, "4"_fx, "-2"_fx);
    const auto summary = room::queryCampHealthSummary(world);
    REQUIRE(summary.ratios.size() == 2);
    const int32_t ours = static_cast<int32_t>(EntityCamp::Our);
    const int32_t enemy = static_cast<int32_t>(EntityCamp::Enemy);
    CHECK(summary.hpSum.at(ours) == "3"_fx);
    CHECK(summary.maxHpSum.at(ours) == Fixed{});
    CHECK(summary.ratios.at(ours) == Fixed{});
    CHECK(summary.hpSum.at(enemy) == "4"_fx);
    CHECK(summary.maxHpSum.at(enemy) == "-2"_fx);
    CHECK(summary.ratios.at(enemy) == Fixed{});
}
