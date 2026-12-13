#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/World.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/view/WorldView.h"

#include <algorithm>
#include <concepts>
#include <cstring>
#include <optional>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// Field references stay dependent so current S7 compiles and reports missing-capability assertions.
template <class V>
concept S7bStealthRelationFacts = requires(V& value) {
    { value.stealthActive } -> std::same_as<bool&>;
    { value.hostileToViewer } -> std::same_as<std::optional<bool>&>;
};

// Each case fails explicitly until both projection facts are implemented.
template <class Test>
void checkS7bCapabilities(Test test)
{
    CHECK_MESSAGE(S7bStealthRelationFacts<VisualEntityView>,
                  "S7b requires stealthActive and optional hostileToViewer projection facts");
    if constexpr (S7bStealthRelationFacts<VisualEntityView>)
        test.template operator()<VisualEntityView>();
}

// Load actual content/config and initialize the real Hero setup used by role materialization.
World makeS7bWorld()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    const auto roleId = character_class::defaultRoleId(CharacterClass::kSwordman);
    REQUIRE(roleId.has_value());
    WorldSetup setup;
    setup.seed = 197;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*roleId);
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    World world;
    REQUIRE(world.init(setup));
    return world;
}

// Find an authored row by its explicit roleType; omit positive birth buffs for stable fixtures.
const RoleDef& s7bRole(EntityRoleType type)
{
    const auto& config = conf::Config::instance();
    if (type == EntityRoleType::kHero)
        return config.get<RoleDef>(*character_class::defaultRoleId(CharacterClass::kSwordman));
    const auto& roles = config.table<RoleDef>();
    const auto found = std::find_if(roles.begin(), roles.end(), [type](const RoleDef& role) {
        return role.roleType == static_cast<int32_t>(type) &&
               std::none_of(role.buffIds.begin(), role.buffIds.end(), [](int32_t id) { return id > 0; });
    });
    REQUIRE(found != roles.end());
    return *found;
}

// Use the production role factory; camp and player-slot facts are explicit fixture inputs.
Entity spawnS7bRole(World& world, EntityRoleType type, EntityCamp camp, bool playerSlot = false)
{
    const auto& role = s7bRole(type);
    SpawnRequest request;
    request.kind = SpawnKind::Role;
    request.configId = role.id;
    request.level = 1;
    request.camp = static_cast<int32_t>(camp);
    request.hasPlayerSlot = playerSlot;
    request.playerSlot = 0;
    const Entity entity = life::rules::materialize(world, request, SpawnStage::RoleTimeline);
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(world.ecs().get<IdentityComponent>(entity).roleType == type);
    return entity;
}

// Stealth is a controlled status reference on a factory-created role, not a grant-path claim.
void setS7bStealth(World& world, Entity entity, bool active)
{
    auto& flags = world.ecs().get<StatusFlagsComponent>(entity);
    while (flags.active(ExtraState::Stealth))
        flags.remove(ExtraState::Stealth);
    if (active)
        flags.add(ExtraState::Stealth);
    REQUIRE(flags.active(ExtraState::Stealth) == active);
}

// Explicitly controlled mask/camp relation probes use existing Identity fields only.
void setS7bIdentity(World& world, Entity entity, EntityCamp camp, EntityCamp hostileMask)
{
    auto& identity = world.ecs().get<IdentityComponent>(entity);
    identity.camp = camp;
    identity.hostileMask = hostileMask;
}

// A real room obstacle supplies a non-role identity without Health or StatusFlags.
Entity spawnS7bObstacle(World& world)
{
    const auto& obstacles = conf::Config::instance().table<conf::ObstacleConfig>();
    REQUIRE_FALSE(obstacles.empty());
    const Entity entity = room::rules::spawnObstacle(world, obstacles.front().id, TransformComponent{}, 1);
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(world.ecs().get<IdentityComponent>(entity).kind == SpawnKind::Obstacle);
    REQUIRE_FALSE(world.ecs().has<HealthComponent>(entity));
    REQUIRE_FALSE(world.ecs().has<StatusFlagsComponent>(entity));
    return entity;
}

// Queries compare canonical bytes, hash, and RNG around the direct current-S7 collector call.
template <class V>
void collectS7bPure(const World& world, std::vector<V>& out, std::optional<Entity> viewer)
{
    ByteBuffer before;
    world.serialize(before);
    const uint64_t hash = world.hash();
    const uint64_t rng = hashCanonical(world.ecs().singleton<RngState>());
    view::collectVisualEntities(world, out, viewer);
    ByteBuffer after;
    world.serialize(after);
    CHECK(world.hash() == hash);
    CHECK(hashCanonical(world.ecs().singleton<RngState>()) == rng);
    REQUIRE(after.len() == before.len());
    CHECK(std::memcmp(after.data(), before.data(), before.len()) == 0);
}

// Lookup by full entity handle; presence failures remain ordinary doctest assertions.
template <class V>
const V& s7bVisual(const std::vector<V>& views, Entity entity)
{
    const auto found = std::find_if(views.begin(), views.end(), [entity](const V& value) {
        return value.entity == entity;
    });
    REQUIRE(found != views.end());
    return *found;
}

template <class V>
bool s7bContains(const std::vector<V>& views, Entity entity)
{
    return std::any_of(views.begin(), views.end(), [entity](const V& value) { return value.entity == entity; });
}
}  // namespace

TEST_CASE("S7b stealth relation: nullopt retains stealth without viewer relation")
{
    checkS7bCapabilities([]<class V>() {
        World world = makeS7bWorld();
        const Entity viewer = spawnS7bRole(world, EntityRoleType::kHero, EntityCamp::Our, true);
        const Entity hostileStealth = spawnS7bRole(world, EntityRoleType::kMonster, EntityCamp::Enemy);
        const Entity visibleStealth = spawnS7bRole(world, EntityRoleType::kMonster, EntityCamp::OurFriend);
        const Entity visibleHostile = spawnS7bRole(world, EntityRoleType::kMonster, EntityCamp::Enemy);
        setS7bIdentity(world, viewer, EntityCamp::Our, EntityCamp::Enemy);
        setS7bStealth(world, hostileStealth, true);
        setS7bStealth(world, visibleStealth, true);
        std::vector<V> views;

        collectS7bPure(world, views, std::nullopt);
        CHECK(s7bContains(views, hostileStealth));
        CHECK(s7bContains(views, visibleStealth));
        CHECK(s7bVisual(views, hostileStealth).stealthActive);
        CHECK(s7bVisual(views, visibleStealth).stealthActive);
        CHECK(s7bVisual(views, hostileStealth).hostileToViewer == std::nullopt);
        CHECK(s7bVisual(views, visibleStealth).hostileToViewer == std::nullopt);

        collectS7bPure(world, views, std::optional<Entity>{viewer});
        CHECK_FALSE(s7bContains(views, hostileStealth));
        CHECK(s7bContains(views, visibleStealth));
        CHECK(s7bVisual(views, visibleStealth).stealthActive);
        CHECK(s7bVisual(views, visibleStealth).hostileToViewer == std::optional<bool>{false});
        CHECK(s7bContains(views, visibleHostile));
        CHECK_FALSE(s7bVisual(views, visibleHostile).stealthActive);
        CHECK(s7bVisual(views, visibleHostile).hostileToViewer == std::optional<bool>{true});
    });
}

TEST_CASE("S7b stealth relation: stored directional masks do not imply camp alliance")
{
    checkS7bCapabilities([]<class V>() {
        World world = makeS7bWorld();
        const Entity viewer = spawnS7bRole(world, EntityRoleType::kHero, EntityCamp::Our, true);
        const Entity target = spawnS7bRole(world, EntityRoleType::kMonster, EntityCamp::Our);
        setS7bStealth(world, target, true);
        std::vector<V> views;

        // Controlled same-camp identities with no viewer-mask overlap are visible-nonhostile, not proven allies.
        setS7bIdentity(world, viewer, EntityCamp::Our, EntityCamp::Enemy);
        setS7bIdentity(world, target, EntityCamp::Our, EntityCamp::Enemy);
        collectS7bPure(world, views, std::optional<Entity>{viewer});
        CHECK(s7bContains(views, target));
        CHECK(s7bVisual(views, target).hostileToViewer == std::optional<bool>{false});

        // Neutral camp plus a reciprocal-only target mask still does not make viewer hostility true.
        setS7bIdentity(world, target, EntityCamp::Neutral, EntityCamp::Our);
        collectS7bPure(world, views, std::optional<Entity>{viewer});
        CHECK(s7bContains(views, target));
        CHECK(s7bVisual(views, target).hostileToViewer == std::optional<bool>{false});

        // A composite candidate camp is hostile when any bit intersects the explicit viewer's stored mask.
        setS7bIdentity(world, viewer, EntityCamp::Enemy, EntityCamp::EnemyFriend);
        setS7bIdentity(world, target, EntityCamp::Neutral | EntityCamp::EnemyFriend, kNoCamp);
        setS7bStealth(world, target, false);
        collectS7bPure(world, views, std::optional<Entity>{viewer});
        CHECK(s7bContains(views, target));
        CHECK(s7bVisual(views, target).hostileToViewer == std::optional<bool>{true});
        setS7bStealth(world, target, true);
        collectS7bPure(world, views, std::optional<Entity>{viewer});
        CHECK_FALSE(s7bContains(views, target));

        // A controlled custom neutral relation changes only when the viewer mask includes Neutral.
        setS7bIdentity(world, viewer, EntityCamp::Our, EntityCamp::Enemy);
        setS7bIdentity(world, target, EntityCamp::Neutral, kNoCamp);
        collectS7bPure(world, views, std::optional<Entity>{viewer});
        CHECK(s7bContains(views, target));
        CHECK(s7bVisual(views, target).hostileToViewer == std::optional<bool>{false});
        setS7bIdentity(world, viewer, EntityCamp::Our, EntityCamp::Neutral);
        collectS7bPure(world, views, std::optional<Entity>{viewer});
        CHECK_FALSE(s7bContains(views, target));
    });
}

TEST_CASE("S7b stealth relation: reused slots reset stealth and optional relation facts")
{
    checkS7bCapabilities([]<class V>() {
        World world = makeS7bWorld();
        const Entity viewer = spawnS7bRole(world, EntityRoleType::kHero, EntityCamp::Our, true);
        const Entity target = spawnS7bRole(world, EntityRoleType::kMonster, EntityCamp::Neutral);
        const Entity obstacle = spawnS7bObstacle(world);
        setS7bIdentity(world, viewer, EntityCamp::Our, EntityCamp::Neutral);
        setS7bStealth(world, target, true);
        std::vector<V> views;
        views.reserve(6);
        collectS7bPure(world, views, std::optional<Entity>{viewer});
        const V* const storage = views.data();
        CHECK_FALSE(s7bContains(views, target));
        CHECK(s7bContains(views, obstacle));
        CHECK_FALSE(s7bVisual(views, obstacle).stealthActive);
        CHECK(s7bVisual(views, obstacle).hostileToViewer == std::optional<bool>{true});

        collectS7bPure(world, views, std::nullopt);
        CHECK(views.data() == storage);
        CHECK(s7bVisual(views, target).stealthActive);
        CHECK(s7bVisual(views, target).hostileToViewer == std::nullopt);
        CHECK_FALSE(s7bVisual(views, obstacle).stealthActive);
        CHECK(s7bVisual(views, obstacle).hostileToViewer == std::nullopt);

        // An explicit non-hostile viewer still exposes false, while non-stealth/non-role facts reset independently.
        setS7bStealth(world, target, false);
        setS7bIdentity(world, viewer, EntityCamp::Our, EntityCamp::Enemy);
        setS7bIdentity(world, target, EntityCamp::Enemy, kNoCamp);
        collectS7bPure(world, views, std::optional<Entity>{viewer});
        CHECK(views.data() == storage);
        CHECK_FALSE(s7bVisual(views, target).stealthActive);
        CHECK(s7bVisual(views, target).hostileToViewer == std::optional<bool>{true});
        CHECK_FALSE(s7bVisual(views, obstacle).stealthActive);
        CHECK(s7bVisual(views, obstacle).hostileToViewer == std::optional<bool>{false});
        collectS7bPure(world, views, std::nullopt);
        CHECK(s7bVisual(views, target).hostileToViewer == std::nullopt);
        CHECK(s7bVisual(views, obstacle).hostileToViewer == std::nullopt);
    });
}

TEST_CASE("S7b stealth relation: clone and snapshot preserve pure viewer-relative facts")
{
    checkS7bCapabilities([]<class V>() {
        World world = makeS7bWorld();
        const Entity viewer = spawnS7bRole(world, EntityRoleType::kHero, EntityCamp::Our, true);
        const Entity target = spawnS7bRole(world, EntityRoleType::kMonster, EntityCamp::EnemyFriend);
        setS7bIdentity(world, viewer, EntityCamp::Our, EntityCamp::Enemy);
        setS7bStealth(world, target, true);
        ByteBuffer snapshot;
        world.serialize(snapshot);
        World cloned = world.clone();
        World restored;
        snapshot.resetPosition();
        REQUIRE(restored.deserialize(snapshot));

        std::vector<V> sourceViews;
        std::vector<V> copyViews;
        for (const std::optional<Entity> context : {std::optional<Entity>{viewer},
                                                    std::optional<Entity>{std::nullopt},
                                                    std::optional<Entity>{viewer}})
        {
            collectS7bPure(world, sourceViews, context);
            collectS7bPure(cloned, copyViews, context);
            CHECK(s7bContains(sourceViews, target) == s7bContains(copyViews, target));
            if (s7bContains(sourceViews, target))
            {
                CHECK(s7bVisual(sourceViews, target).stealthActive);
                CHECK(s7bVisual(sourceViews, target).hostileToViewer ==
                      s7bVisual(copyViews, target).hostileToViewer);
            }
            collectS7bPure(restored, copyViews, context);
            CHECK(s7bContains(sourceViews, target) == s7bContains(copyViews, target));
            if (s7bContains(sourceViews, target))
            {
                CHECK(s7bVisual(sourceViews, target).stealthActive);
                CHECK(s7bVisual(sourceViews, target).hostileToViewer ==
                      s7bVisual(copyViews, target).hostileToViewer);
            }
        }
        CHECK(world.hash() == cloned.hash());
        CHECK(world.hash() == restored.hash());
    });
}
