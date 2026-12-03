#include "doctest.h"
#include "mugen/core/math/Random.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/anim/HitboxRules.h"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
struct ColliderSpec
{
    int32_t camp          = 1;
    int32_t hostile       = 2;
    uint64_t bornFrame    = 1;
    bool inactive         = false;
    bool identityOnly     = false;
    WorldBox attack       = {};
    WorldBox damage       = {};
};

WorldBox box(int x, int y, int z, int sizeX, int sizeY, int sizeZ)
{
    return {{Fixed::fromInt(x), Fixed::fromInt(y), Fixed::fromInt(z)},
            {Fixed::fromInt(sizeX), Fixed::fromInt(sizeY), Fixed::fromInt(sizeZ)}};
}

bool hasExtent(const WorldBox& value)
{
    return value.size.x > Fixed{} || value.size.y > Fixed{} || value.size.z > Fixed{};
}

World makeWorld()
{
    WorldSetup setup;
    setup.mode = WorldMode::Battle;
    World world;
    REQUIRE(world.init(setup));
    return world;
}

void spawnLayout(World& world, const std::vector<ColliderSpec>& specs)
{
    for (const ColliderSpec& spec : specs)
    {
        const Entity entity = world.ecs().create();
        IdentityComponent identity;
        identity.camp        = static_cast<EntityCamp>(spec.camp);
        identity.hostileMask = static_cast<EntityCamp>(spec.hostile);
        identity.born.frame  = spec.bornFrame;
        world.ecs().add(entity, identity);
        if (spec.identityOnly)
            continue;
        HitboxesComponent hitboxes;
        if (hasExtent(spec.attack))
            hitboxes.attack.push_back(spec.attack);
        if (hasExtent(spec.damage))
            hitboxes.damage.push_back(spec.damage);
        world.ecs().add(entity, hitboxes);
        if (spec.inactive)
            world.ecs().add(entity, InactiveComponent{});
    }
}

bool inHostileMasks(const IdentityComponent& first, const IdentityComponent& second)
{
    return hasAny(first.hostileMask, second.camp) && hasAny(second.hostileMask, first.camp);
}

bool isContacting(const HitboxesComponent& first, const HitboxesComponent& second, FixedVec3& point)
{
    for (const auto& attack : first.attack)
        for (const auto& damage : second.damage)
            if (worldBoxesOverlap(attack, damage, &point))
                return true;
    return false;
}

// 旧 O(N^2) 穷举，用作广阶对照金标（含创建序排序）。
void runCollisionBrute(World& world)
{
    const uint64_t frame = world.frame();
    std::vector<Entity> colliders;
    world.ecs().each<IdentityComponent, HitboxesComponent>([&](Entity entity, const IdentityComponent&, const HitboxesComponent&) {
        if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
            return;
        colliders.push_back(entity);
    });
    for (const Entity collider : colliders)
    {
        const auto& source      = world.ecs().get<HitboxesComponent>(collider);
        const auto& sourceIdent = world.ecs().get<IdentityComponent>(collider);
        if (!world.ecs().has<ContactMemoryComponent>(collider))
            world.ecs().add(collider, ContactMemoryComponent{});
        auto& memory = world.ecs().get<ContactMemoryComponent>(collider);
        std::vector<Entity> active;
        for (const Entity other : colliders)
        {
            if (collider == other)
                continue;
            const auto& target      = world.ecs().get<HitboxesComponent>(other);
            const auto& targetIdent = world.ecs().get<IdentityComponent>(other);
            if (sourceIdent.born.frame == frame || targetIdent.born.frame == frame)
                continue;
            if (!inHostileMasks(sourceIdent, targetIdent))
                continue;
            FixedVec3 point;
            if (!isContacting(source, target, point))
                continue;
            active.push_back(other);
            const bool began = std::find(memory.contacts.begin(), memory.contacts.end(), other) ==
                               memory.contacts.end();
            ContactEvent event;
            event.a     = collider;
            event.b     = other;
            event.phase = began ? ContactPhase::Began : ContactPhase::Continue;
            event.point = point;
            world.ecs().singleton<EventQueue<ContactEvent>>().push(event);
        }
        for (const Entity old : memory.contacts)
        {
            if (std::find(active.begin(), active.end(), old) != active.end())
                continue;
            ContactEvent event;
            event.a     = collider;
            event.b     = old;
            event.phase = ContactPhase::End;
            world.ecs().singleton<EventQueue<ContactEvent>>().push(event);
        }
        memory.contacts = std::move(active);
    }
    std::vector<Entity> created;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent&) { created.push_back(entity); });
    auto rank = [&](Entity entity) {
        const auto it = std::find(created.begin(), created.end(), entity);
        return it == created.end() ? created.size() : static_cast<size_t>(it - created.begin());
    };
    auto& queue = world.ecs().singleton<EventQueue<ContactEvent>>().items;
    std::stable_sort(queue.begin(), queue.end(), [&](const ContactEvent& a, const ContactEvent& b) {
        const size_t attacker = rank(a.a);
        const size_t other    = rank(b.a);
        if (attacker != other)
            return attacker < other;
        return rank(a.b) < rank(b.b);
    });
}

void requireSameContacts(const World& brute, const World& swept)
{
    const auto& bruteEvents = brute.ecs().singleton<EventQueue<ContactEvent>>().items;
    const auto& sweptEvents = swept.ecs().singleton<EventQueue<ContactEvent>>().items;
    REQUIRE(bruteEvents.size() == sweptEvents.size());
    for (size_t index = 0; index < bruteEvents.size(); ++index)
    {
        CHECK(bruteEvents[index].a == sweptEvents[index].a);
        CHECK(bruteEvents[index].b == sweptEvents[index].b);
        CHECK(bruteEvents[index].phase == sweptEvents[index].phase);
        CHECK(bruteEvents[index].point.x == sweptEvents[index].point.x);
        CHECK(bruteEvents[index].point.y == sweptEvents[index].point.y);
        CHECK(bruteEvents[index].point.z == sweptEvents[index].point.z);
    }
    brute.ecs().each<ContactMemoryComponent>([&](Entity entity, const ContactMemoryComponent& memory) {
        REQUIRE(swept.ecs().has<ContactMemoryComponent>(entity));
        CHECK(memory.contacts == swept.ecs().get<ContactMemoryComponent>(entity).contacts);
    });
    swept.ecs().each<ContactMemoryComponent>([&](Entity entity, const ContactMemoryComponent&) {
        CHECK(brute.ecs().has<ContactMemoryComponent>(entity));
    });
}

ColliderSpec randomSpec(Random& rng)
{
    ColliderSpec spec;
    if (rng.randomN(0, 1) == 0)
    {
        spec.camp    = static_cast<int32_t>(EntityCamp::Our);
        spec.hostile = static_cast<int32_t>(kHostileToOurSide);
    }
    else
    {
        spec.camp    = static_cast<int32_t>(EntityCamp::Enemy);
        spec.hostile = static_cast<int32_t>(kHostileToEnemySide);
    }
    spec.bornFrame    = rng.randomN(0, 7) == 0 ? 0 : 1;
    spec.inactive     = rng.randomN(0, 15) == 0;
    spec.identityOnly = rng.randomN(0, 11) == 0;
    spec.attack =
        box(rng.randomN(-400, 400), rng.randomN(-50, 50), rng.randomN(-50, 50), rng.randomN(0, 90), rng.randomN(0, 90),
            rng.randomN(0, 90));
    spec.damage =
        box(rng.randomN(-400, 400), rng.randomN(-50, 50), rng.randomN(-50, 50), rng.randomN(0, 90), rng.randomN(0, 90),
            rng.randomN(0, 90));
    return spec;
}

void shiftBoxes(World& world, int dx)
{
    world.ecs().each<HitboxesComponent>([&](Entity, HitboxesComponent& boxes) {
        for (WorldBox& attack : boxes.attack)
            attack.pos.x += Fixed::fromInt(dx);
        for (WorldBox& damage : boxes.damage)
            damage.pos.x += Fixed::fromInt(dx);
    });
}

ColliderSpec campedBox(EntityCamp camp, EntityCamp hostile, int x, int sizeX)
{
    ColliderSpec spec;
    spec.camp    = static_cast<int32_t>(camp);
    spec.hostile = static_cast<int32_t>(hostile);
    spec.attack  = box(x, 0, 0, sizeX, 40, 40);
    spec.damage  = box(x, 0, 0, sizeX, 40, 40);
    return spec;
}
}  // namespace

TEST_CASE("collision sort-and-sweep matches brute force on deterministic random layouts")
{
    Random rng(0xC0111510ull);
    for (int trial = 0; trial < 24; ++trial)
    {
        INFO("trial " << trial);
        std::vector<ColliderSpec> specs;
        const int count = 8 + rng.randomN(0, 24);
        specs.reserve(static_cast<size_t>(count));
        for (int index = 0; index < count; ++index)
            specs.push_back(randomSpec(rng));

        World brute = makeWorld();
        World swept = makeWorld();
        spawnLayout(brute, specs);
        spawnLayout(swept, specs);
        runCollisionBrute(brute);
        runCollision(swept);
        requireSameContacts(brute, swept);

        const int dx = rng.randomN(-80, 80);
        shiftBoxes(brute, dx);
        shiftBoxes(swept, dx);
        brute.ecs().singleton<EventQueue<ContactEvent>>().clear();
        swept.ecs().singleton<EventQueue<ContactEvent>>().clear();
        runCollisionBrute(brute);
        runCollision(swept);
        requireSameContacts(brute, swept);
    }
}

TEST_CASE("collision sort-and-sweep matches brute force with many clustered and spread entities")
{
    constexpr int kCount = 160;
    std::vector<ColliderSpec> clustered;
    std::vector<ColliderSpec> spread;
    clustered.reserve(kCount);
    spread.reserve(kCount);
    for (int index = 0; index < kCount; ++index)
    {
        const bool ours = (index % 2) == 0;
        const EntityCamp camp    = ours ? EntityCamp::Our : EntityCamp::Enemy;
        const EntityCamp hostile = ours ? kHostileToOurSide : kHostileToEnemySide;
        clustered.push_back(campedBox(camp, hostile, 0, 50));
        spread.push_back(campedBox(camp, hostile, index * 200, 20));
    }

    auto timeBoth = [](const char* label, const std::vector<ColliderSpec>& specs) {
        World brute = makeWorld();
        World swept = makeWorld();
        spawnLayout(brute, specs);
        spawnLayout(swept, specs);
        const auto bruteStart = std::chrono::steady_clock::now();
        runCollisionBrute(brute);
        const auto bruteUs =
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - bruteStart);
        const auto sweepStart = std::chrono::steady_clock::now();
        runCollision(swept);
        const auto sweepUs =
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - sweepStart);
        requireSameContacts(brute, swept);
        std::cout << "Collision broadphase " << label << " n=" << specs.size() << " brute=" << bruteUs.count()
                  << " us sweep=" << sweepUs.count() << " us events="
                  << swept.ecs().singleton<EventQueue<ContactEvent>>().items.size() << '\n';
    };
    timeBoth("clustered", clustered);
    timeBoth("spread", spread);
}
