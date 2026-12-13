#include "doctest.h"
#include "mugen/sim/town/TownCommands.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/input/ClickRunMode.h"
#include "mugen/sim/net/NetCodec.h"
#include "mugen/sim/replay/Replay.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/view/WorldView.h"

#include <string>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::sim::net;
using namespace mugen::sim::view;

namespace
{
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

WorldSetup battleSetup(ClickRunMode mode)
{
    loadAssets();
    WorldSetup setup;
    setup.seed      = 31;
    setup.mode      = WorldMode::Battle;
    setup.roomId    = 30002;
    setup.aiEnabled = false;
    PlayerSetup player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.slot         = 0;
    player.camp         = 2;
    player.clickRunMode = mode;
    setup.players.push_back(player);
    return setup;
}

WorldSetup townSetup(ClickRunMode mode)
{
    loadAssets();
    WorldSetup setup;
    setup.seed = 7;
    setup.mode = WorldMode::Town;
    PlayerSetup player;
    player.slot         = 0;
    player.roleId       = *character_class::defaultRoleId(CharacterClass::kSwordman);
    player.level        = 1;
    player.clickRunMode = mode;
    setup.players.push_back(player);
    return setup;
}

ClickRunMode controlMode(const World& world, uint32_t slot)
{
    const Entity entity = world.ecs().singleton<PlayerSlots>().entities.at(slot);
    return world.ecs().get<PlayerControlComponent>(entity).clickMode;
}
}  // namespace

TEST_CASE("Battle setup-v3 round-trips Run and WalkThenRun")
{
    CHECK(kWorldSetupCodecVersion == 3);
    const auto runSetup  = battleSetup(ClickRunMode::Run);
    const auto walkSetup = battleSetup(ClickRunMode::WalkThenRun);
    WorldSetup decoded;
    REQUIRE(decodeWorldSetup(encodeWorldSetup(runSetup), decoded));
    CHECK(decoded.players[0].clickRunMode == ClickRunMode::Run);
    REQUIRE(decodeWorldSetup(encodeWorldSetup(walkSetup), decoded));
    CHECK(decoded.players[0].clickRunMode == ClickRunMode::WalkThenRun);
}

TEST_CASE("Town setup-v2 preserves Run and WalkThenRun")
{
    WorldSetup decoded;
    REQUIRE(decodeWorldSetup(encodeWorldSetup(townSetup(ClickRunMode::Run)), decoded));
    CHECK(decoded.players[0].clickRunMode == ClickRunMode::Run);
    REQUIRE(decodeWorldSetup(encodeWorldSetup(townSetup(ClickRunMode::WalkThenRun)), decoded));
    CHECK(decoded.players[0].clickRunMode == ClickRunMode::WalkThenRun);
}

TEST_CASE("Unknown click run mode is rejected before early returns without replacing decode state")
{
    const ClickRunMode unknowns[] = {
        static_cast<ClickRunMode>(-1),
        static_cast<ClickRunMode>(2),
        static_cast<ClickRunMode>(255),
    };
    for (const auto unknown : unknowns)
    {
        auto town = townSetup(ClickRunMode::Run);
        town.players[0].clickRunMode = unknown;
        std::string error;
        CHECK_FALSE(validateWorldSetup(town, error));

        auto battle = battleSetup(ClickRunMode::Run);
        battle.copyId                  = 0;
        battle.players[0].clickRunMode = unknown;
        CHECK_FALSE(validateWorldSetup(battle, error));

        WorldSetup decoded = townSetup(ClickRunMode::WalkThenRun);
        CHECK_FALSE(decodeWorldSetup(encodeWorldSetup(town), decoded));
        CHECK(decoded.players[0].clickRunMode == ClickRunMode::WalkThenRun);
    }
}

TEST_CASE("Setup envelope v1 is rejected")
{
    std::string encoded = encodeWorldSetup(battleSetup(ClickRunMode::Run));
    REQUIRE(encoded.size() >= 8);
    if (static_cast<unsigned char>(encoded[4]) == 3)
        encoded[4] = 1;
    else if (static_cast<unsigned char>(encoded[7]) == 3)
        encoded[7] = 1;
    else
        FAIL("setup envelope version is not 3");
    WorldSetup decoded;
    CHECK_FALSE(decodeWorldSetup(encoded, decoded));
}

TEST_CASE("findPlayerSetup returns null for a missing slot")
{
    const auto setup = townSetup(ClickRunMode::Run);
    CHECK(findPlayerSetup(setup, 1) == nullptr);
    CHECK(findPlayerSetup(setup, 0) != nullptr);
}

TEST_CASE("Battle and Town spawn copy the setup click run mode")
{
    World battleRun;
    REQUIRE_FALSE(bootstrapBattle(battleRun, battleSetup(ClickRunMode::Run)).empty());
    CHECK(controlMode(battleRun, 0) == ClickRunMode::Run);

    World battleWalk;
    REQUIRE_FALSE(bootstrapBattle(battleWalk, battleSetup(ClickRunMode::WalkThenRun)).empty());
    CHECK(controlMode(battleWalk, 0) == ClickRunMode::WalkThenRun);

    const auto town = townSetup(ClickRunMode::WalkThenRun);
    World townWorld;
    REQUIRE(townWorld.init(town));
    REQUIRE(town::spawnTownRole(townWorld, town.players[0].roleId, town.players[0].level, {}, 1, 0).value != 0);
    CHECK(controlMode(townWorld, 0) == ClickRunMode::WalkThenRun);
}

TEST_CASE("Clone and replay keep each mode hash and modes differ")
{
    const auto runSetup  = battleSetup(ClickRunMode::Run);
    const auto walkSetup = battleSetup(ClickRunMode::WalkThenRun);
    World runWorld;
    World walkWorld;
    REQUIRE_FALSE(bootstrapBattle(runWorld, runSetup).empty());
    REQUIRE_FALSE(bootstrapBattle(walkWorld, walkSetup).empty());

    FrameInput frame;
    frame.frame = runWorld.frame() + 1;
    PlayerInput input;
    input.slot      = 0;
    input.direction = InputDirection::Right;
    frame.players.push_back(input);

    World runClone  = runWorld.clone();
    World walkClone = walkWorld.clone();
    runWorld.tick(frame);
    runClone.tick(frame);
    walkWorld.tick(frame);
    walkClone.tick(frame);
    CHECK(runClone.hash() == runWorld.hash());
    CHECK(walkClone.hash() == walkWorld.hash());
    CHECK(runWorld.hash() != walkWorld.hash());

    const auto replayMode = [&](const WorldSetup& setup, const World& world, ClickRunMode mode) {
        Replay replay;
        replay.configSchemaHash = 123;
        replay.setup            = setup;
        replay.frames.push_back(frame);
        replay.finalWorldHash   = world.hash();
        ByteBuffer bytes;
        replay.serialize(bytes);
        bytes.resetPosition();
        Replay decoded;
        std::string error;
        REQUIRE(decoded.deserialize(bytes, 123, error));
        CHECK(decoded.setup.players[0].clickRunMode == mode);
        World replayed;
        REQUIRE_FALSE(bootstrapBattle(replayed, decoded.setup).empty());
        replayed.tick(decoded.frames[0]);
        CHECK(replayed.hash() == replay.finalWorldHash);
    };
    replayMode(runSetup, runWorld, ClickRunMode::Run);
    replayMode(walkSetup, walkWorld, ClickRunMode::WalkThenRun);
}
