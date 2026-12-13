#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/World.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/anim/HitboxRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/core/math/DamageBox.h"

using namespace mugen;
using namespace mugen::sim;

namespace
{
WorldBox slab(int x, int depthCenter, int height, int width, int depth, int heightSize)
{
    return {{Fixed::fromInt(x), Fixed::fromInt(depthCenter) - Fixed::fromInt(depth) * Fixed::ratio(1, 2),
             Fixed::fromInt(height)},
            {Fixed::fromInt(width), Fixed::fromInt(depth), Fixed::fromInt(heightSize)}};
}

Entity addCollider(World& world, int32_t camp, int32_t hostile, WorldBox attack, WorldBox damage)
{
    const Entity entity = world.ecs().create();
    IdentityComponent identity;
    identity.camp        = static_cast<EntityCamp>(camp);
    identity.hostileMask = static_cast<EntityCamp>(hostile);
    identity.born.frame = 1;
    world.ecs().add(entity, identity);
    HitboxesComponent hitboxes;
    if (attack.size.x > Fixed{} || attack.size.y > Fixed{} || attack.size.z > Fixed{})
        hitboxes.attack.push_back(attack);
    if (damage.size.x > Fixed{} || damage.size.y > Fixed{} || damage.size.z > Fixed{})
        hitboxes.damage.push_back(damage);
    world.ecs().add(entity, hitboxes);
    return entity;
}
}  // namespace

TEST_CASE("placeCombatBox keeps height off the depth axis and centers an override")
{
    TransformComponent transform;
    transform.position = {Fixed::fromInt(10), Fixed::fromInt(80), Fixed::fromInt(500)};
    transform.scale    = Fixed::fromInt(2);
    DamageBox box;
    box.pos  = {3, 0, 4};
    box.size = {100, 10, 100};

    const WorldBox overridden = placeCombatBox(box, transform, Fixed::fromInt(2000));
    CHECK(overridden.pos.x == Fixed::fromInt(16));
    CHECK(overridden.size.x == Fixed::fromInt(200));
    CHECK(overridden.pos.z == Fixed::fromInt(88));
    CHECK(overridden.size.z == Fixed::fromInt(200));
    CHECK(overridden.pos.y == Fixed::fromInt(-500));
    CHECK(overridden.size.y == Fixed::fromInt(2000));

    const WorldBox fromFile = placeCombatBox(box, transform, {});
    CHECK(fromFile.pos.y == Fixed::fromInt(500));
    CHECK(fromFile.size.y == Fixed::fromInt(20));
}

TEST_CASE("hitboxes follow a stopped motion at its saved time and retain the last sample while paused")
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
    World world;
    WorldSetup setup;
    setup.aiEnabled = false;
    REQUIRE(world.init(setup));
    SpawnRequest request;
    request.kind = SpawnKind::Role;
    request.configId = 101;
    request.level = 1;
    request.camp = static_cast<int32_t>(EntityCamp::Our);
    const Entity role = life::rules::materialize(world, request, SpawnStage::Room);
    REQUIRE(world.ecs().alive(role));
    REQUIRE(world.tick(FrameInput{1, {}, {}, {}}));
    const auto& boxes = world.ecs().get<HitboxesComponent>(role);
    REQUIRE_FALSE(boxes.damage.empty());
    const auto before = boxes.damage.front().pos;
    world.ecs().get<MotionStateComponent>(role).playing = false;
    auto& position = world.ecs().get<TransformComponent>(role).position;
    position.x += "11"_fx;
    position.y += "7"_fx;
    position.z -= "3"_fx;
    ++world.ecs().singleton<WorldClock>().frame;
    runHitbox(world);
    REQUIRE_FALSE(boxes.damage.empty());
    CHECK(boxes.sampledFrame == world.frame());
    CHECK(boxes.damage.front().pos.x == before.x + "11"_fx);
    CHECK(boxes.damage.front().pos.y == before.y - "3"_fx);
    CHECK(boxes.damage.front().pos.z == before.z + "7"_fx);

    const auto saved = hashCanonical(boxes);
    world.ecs().get<PauseComponent>(role).paused = true;
    position.x += "17"_fx;
    ++world.ecs().singleton<WorldClock>().frame;
    runHitbox(world);
    CHECK(boxes.sampledFrame == world.frame() - 1);
    CHECK(hashCanonical(boxes) == saved);
}

TEST_CASE("collision hits a short box across a deep gap and misses a screen-aligned jumper")
{
    WorldSetup setup;
    setup.mode = WorldMode::Battle;
    World deep;
    REQUIRE(deep.init(setup));
    const Entity slash = addCollider(deep, 1, 2, slab(0, 0, 0, 100, 2000, 100), {});
    addCollider(deep, 2, 1, {}, slab(0, 500, 0, 100, 2000, 100));
    runCollision(deep);
    REQUIRE(deep.ecs().get<ContactMemoryComponent>(slash).contacts.size() == 1);
    const ContactEvent& hit = deep.ecs().singleton<EventQueue<ContactEvent>>().items.front();
    CHECK(hit.point.y == Fixed::fromInt(50));
    CHECK(hit.point.z == Fixed::fromInt(250));

    World jumped;
    REQUIRE(jumped.init(setup));
    const Entity air = addCollider(jumped, 1, 2, slab(0, 0, 200, 100, 40, 100), {});
    addCollider(jumped, 2, 1, {}, slab(0, 200, 0, 100, 40, 100));
    runCollision(jumped);
    CHECK(jumped.ecs().get<ContactMemoryComponent>(air).contacts.empty());
}
