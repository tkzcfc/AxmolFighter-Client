#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/sim/World.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/ai/AiComponents.h"
#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/role/RoleSpawn.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/avatar/data/AvatarAssetCache.h"

#include <algorithm>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// Configured owner and summon chain under test.
constexpr int32_t kOwnerRoleId    = 320050;
constexpr int32_t kSummonEffectId = 111702;
constexpr int32_t kSummonActionId = 111602;
constexpr int32_t kSummonRoleId   = 80100;

void loadAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
}

World makeWorld(int32_t playerAiDifficulty)
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed   = 31;
    setup.mode   = WorldMode::Battle;
    setup.roomId = 2071501;
    const auto* room = conf::Config::instance().find<conf::RoomConfig>(2071501);
    REQUIRE(room != nullptr);
    PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level        = 1;
    player.camp         = 2;
    player.slot         = 0;
    player.isAi         = false;
    player.aiDifficulty = playerAiDifficulty;
    setup.players.push_back(player);
    setup.copyId    = 0;
    setup.aiEnabled = true;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

Entity roleByConfig(World& world, int32_t configId)
{
    Entity found;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (found.value == 0 && identity.kind == SpawnKind::Role && identity.configId == configId)
            found = entity;
    });
    return found;
}

Entity spawnOwner(World& world, int32_t aiDifficulty)
{
    RoleSpawnParams params;
    params.roleId       = kOwnerRoleId;
    params.level        = 1;
    params.aiDifficulty = aiDifficulty;
    // Far from the player so the owner's own AI does not start an unrelated attack while the cue advances.
    params.position = {Fixed::fromInt(6000), {}, {}};
    params.toward   = 1;
    params.isAi     = true;
    role::rules::spawnRole(world, params);
    life::rules::spawnFlush(world, SpawnStage::Lifecycle);

    const Entity owner = roleByConfig(world, kOwnerRoleId);
    REQUIRE(owner.value != 0);
    return owner;
}

Entity findSummon(World& world, Entity owner)
{
    Entity found;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (found.value == 0 && identity.kind == SpawnKind::Role && identity.configId == kSummonRoleId &&
            identity.owner == owner)
            found = entity;
    });
    return found;
}

int32_t countSummons(World& world, Entity owner)
{
    int32_t count = 0;
    world.ecs().each<IdentityComponent>([&](Entity, const IdentityComponent& identity) {
        if (identity.kind == SpawnKind::Role && identity.configId == kSummonRoleId && identity.owner == owner)
            ++count;
    });
    return count;
}

Entity tickToSummon(World& world, Entity owner)
{
    for (int32_t i = 0; i < 60; ++i)
    {
        world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
        const Entity summoned = findSummon(world, owner);
        if (summoned.value != 0)
            return summoned;
    }
    return {};
}

void checkInheritedDifficulty(World& world, Entity owner, int32_t expectedDifficulty, int32_t expectedAiId)
{
    const auto ownerIdentity = world.ecs().get<IdentityComponent>(owner);

    // The configured effect clip is the source of the actual summon cue.
    const auto* effectRow = conf::Config::instance().find<conf::battle::EffectDef>(kSummonEffectId);
    REQUIRE(effectRow != nullptr);
    REQUIRE(std::find(effectRow->clips.begin(), effectRow->clips.end(), kSummonActionId) != effectRow->clips.end());
    const auto* cueRow = conf::Config::instance().find<conf::battle::EffectClipDef>(kSummonActionId);
    REQUIRE(cueRow != nullptr);
    bool summonCue = false;
    for (const auto& cue : cueRow->cues)
        if (cue.kind == conf::battle::ClipCueKind::Summon && cue.summonId == kSummonRoleId && cue.frame == 4)
            summonCue = true;
    REQUIRE(summonCue);
    REQUIRE(conf::Config::instance().find<conf::battle::RoleDef>(kSummonRoleId) != nullptr);

    // Materialize the real effect and let its configured action timeline fire the summon.
    effect::rules::spawnFromRole(world, owner, kSummonEffectId, {});
    life::rules::spawnFlush(world, SpawnStage::RoleTimeline);

    Entity effect;
    world.ecs().each<EffectInfoComponent>([&](Entity entity, const EffectInfoComponent& info) {
        if (effect.value == 0 && info.configId == kSummonEffectId && info.owner == owner)
            effect = entity;
    });
    REQUIRE(effect.value != 0);
    REQUIRE(world.ecs().get<ActionTimelineComponent>(effect).clipId == kSummonActionId);

    const Entity summoned = tickToSummon(world, owner);
    REQUIRE(summoned.value != 0);
    CHECK(countSummons(world, owner) == 1);

    const auto& summonedIdentity = world.ecs().get<IdentityComponent>(summoned);
    CHECK(summonedIdentity.aiDifficulty == expectedDifficulty);
    CHECK(summonedIdentity.camp == ownerIdentity.camp);
    CHECK(summonedIdentity.level == ownerIdentity.level);
    CHECK(summonedIdentity.owner == owner);
    CHECK_FALSE(summonedIdentity.playerSlot.has_value());

    // The next production AI tick resolves the stored difficulty into the brain.
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
    REQUIRE(world.ecs().has<AiBrainComponent>(summoned));
    CHECK(world.ecs().get<AiBrainComponent>(summoned).aiId == expectedAiId);
}
}  // namespace

TEST_CASE("summon inherits stored owner ai difficulty including zero")
{
    SUBCASE("configured owner difficulty zero selects the last difficulty row")
    {
        World world        = makeWorld(1);
        const Entity owner = spawnOwner(world, 0);
        CHECK(world.ecs().get<IdentityComponent>(owner).aiDifficulty == 0);
        checkInheritedDifficulty(world, owner, 0, 111148);
    }

    SUBCASE("configured owner default difficulty stays one")
    {
        World world        = makeWorld(1);
        const Entity owner = spawnOwner(world, 1);
        CHECK(world.ecs().get<IdentityComponent>(owner).aiDifficulty == 1);
        checkInheritedDifficulty(world, owner, 1, 111126);
    }

    SUBCASE("player owner stores a non-default difficulty without a player fallback")
    {
        World world        = makeWorld(3);
        const Entity owner = world.ecs().singleton<PlayerSlots>().entities.at(0);
        REQUIRE(owner.value != 0);
        const auto& identity = world.ecs().get<IdentityComponent>(owner);
        CHECK(identity.playerSlot.has_value());
        CHECK(identity.aiDifficulty == 3);
        checkInheritedDifficulty(world, owner, 3, 111148);
    }
}
