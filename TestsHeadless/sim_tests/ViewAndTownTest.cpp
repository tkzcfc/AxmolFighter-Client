#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/sim/World.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/replay/Replay.h"
#include "mugen/sim/view/WorldView.h"
#include "mugen/sim/view/HudView.h"
#include "mugen/sim/view/DebugView.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/RoleDef.h"

#include <algorithm>
#include <cstring>
#include <filesystem>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::sim::view;

namespace
{
// 挂载 VFS 并加载配置（幂等）。
void loadAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
}

// 把采样器本帧状态推进为一帧逻辑。
void step(World& world, InputSampler& sampler)
{
    FrameInput input;
    input.frame = world.frame() + 1;
    if (sampler.hasChange())
        input.players.push_back(sampler.sample(0));
    world.tick(input);
}

// 验证可视实体查询保持世界快照与哈希不变。
void collectVisualsWithoutMutation(const World& world, std::vector<VisualEntityView>& visuals)
{
    ByteBuffer before;
    world.serialize(before);
    const uint64_t hashBefore = world.hash();
    collectVisualEntities(world, visuals);
    CHECK(world.hash() == hashBefore);
    ByteBuffer after;
    world.serialize(after);
    REQUIRE(after.len() == before.len());
    CHECK(std::memcmp(before.data(), after.data(), before.len()) == 0);
}
}  // namespace

TEST_CASE("Replay save and load roundtrip")
{
    loadAssets();
    Replay replay;
    replay.configSchemaHash = 42;
    replay.setup.seed       = 7;
    replay.setup.mode       = WorldMode::Town;
    replay.setup.roomId     = 41;
    PlayerSetup player;
    player.roleId        = 101;
    player.professionId  = static_cast<conf::ProfessionId>(1);
    player.hotbarLeafIds = {mugen::conf::SkillLeafId{10050}, mugen::conf::SkillLeafId::None, mugen::conf::SkillLeafId{10070}};
    replay.setup.players.push_back(player);
    FrameInput frame;
    frame.frame = 1;
    PlayerInput played;
    played.direction = InputDirection::UpRight;
    played.held      = InputKey::Attack;
    played.pressed   = InputKey::Attack;
    frame.players.push_back(played);
    replay.frames.push_back(frame);
    replay.finalWorldHash = 99;

    ByteBuffer bytes;
    replay.serialize(bytes);
    REQUIRE(bytes.len() >= 4);
    CHECK(std::memcmp(bytes.data(), "MGRP", 4) == 0);

    std::string error;
    Replay decoded;
    bytes.resetPosition();
    REQUIRE(decoded.deserialize(bytes, 42, error));
    CHECK(decoded.configSchemaHash == 42);
    CHECK(decoded.setup.seed == 7);
    CHECK(decoded.setup.mode == WorldMode::Town);
    CHECK(decoded.setup.roomId == 41);
    REQUIRE(decoded.frames.size() == 1);
    REQUIRE(decoded.frames.front().players.size() == 1);
    CHECK(decoded.frames.front().players.front().direction == InputDirection::UpRight);
    CHECK(decoded.frames.front().players.front().held == InputKey::Attack);
    CHECK(decoded.frames.front().players.front().pressed == InputKey::Attack);
    CHECK(decoded.finalWorldHash == 99);
    REQUIRE(decoded.setup.players.size() == 1);
    CHECK(decoded.setup.players.front().professionId == player.professionId);
    CHECK(decoded.setup.players.front().hotbarLeafIds == player.hotbarLeafIds);

    const auto path = std::filesystem::temp_directory_path() / "axmol_replay_test.mgrp";
    REQUIRE(replay.save(path.string(), error));
    Replay loaded;
    REQUIRE(loaded.load(path.string(), 42, error));
    CHECK(loaded.finalWorldHash == 99);
    CHECK(loaded.frames.front().frame == 1);
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST_CASE("Town spawn walk puppet visual entities and destroy")
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed = 1;
    setup.mode = WorldMode::Town;
    REQUIRE(world.init(setup));
    world.ecs().singleton<MapRegion>().moveRanges = {{"-10000"_fx, "-10000"_fx, "20000"_fx, "20000"_fx}};

    const Entity hero =
        spawnTownRole(world, *character_class::defaultRoleId(CharacterClass::kSwordman), 1, {"10"_fx, {}, {}}, 1, 0);
    REQUIRE(world.ecs().alive(hero));
    CHECK(world.ecs().has<PlayerControlComponent>(hero));

    InputSampler control;
    control.setDirectionKey(DirectionKey::Right, true);
    const Fixed startX = world.ecs().get<TransformComponent>(hero).position.x;
    for (int i = 0; i < 6; ++i)
        step(world, control);
    const auto moved = readTownMovement(world, hero);
    CHECK(moved.valid);
    CHECK(moved.position.x > startX);
    CHECK(moved.moving);
    CHECK(world.ecs().get<RoleStateComponent>(hero).state == RoleStateId::Run);

    const Entity puppet = spawnTownPuppet(world, 1001, *character_class::defaultRoleId(CharacterClass::kSwordman),
                                         {"100"_fx, {}, "20"_fx}, -1);
    REQUIRE(world.ecs().alive(puppet));
    FrameInput puppetInput;
    puppetInput.frame = world.frame() + 1;
    PuppetUpdate update;
    update.entity     = puppet;
    update.position   = {"120"_fx, {}, "25"_fx};
    update.towardX    = -1;
    update.motionName = "walk";
    update.status     = EntityRoleStatus::Walk | EntityRoleStatus::Idle;
    puppetInput.puppetUpdates.push_back(update);
    world.tick(puppetInput);
    const auto puppetMove = readTownMovement(world, puppet);
    CHECK(puppetMove.valid);
    CHECK(puppetMove.position.x == "120"_fx);
    CHECK(puppetMove.towardX == -1);
    CHECK(puppetMove.moving);
    CHECK(world.ecs().get<RoleStateComponent>(puppet).state == RoleStateId::Walk);

    std::vector<VisualEntityView> visuals;
    collectVisualsWithoutMutation(world, visuals);
    CHECK(visuals.size() >= 2);
    bool foundHero = false;
    bool foundPuppet = false;
    for (const auto& visual : visuals)
    {
        if (visual.entity == hero)
        {
            foundHero = true;
            CHECK(visual.roleActivity == VisualRoleActivity::Moving);
        }
        if (visual.entity == puppet)
        {
            foundPuppet = true;
            CHECK(visual.roleActivity == VisualRoleActivity::Moving);
        }
        CHECK(visual.kind == VisualEntityKind::Role);
    }
    CHECK(foundHero);
    CHECK(foundPuppet);

    destroyTownEntity(world, hero);
    CHECK_FALSE(world.ecs().alive(hero));
    CHECK(world.ecs().singleton<PlayerSlots>().entities.find(0) ==
          world.ecs().singleton<PlayerSlots>().entities.end());
    collectVisualsWithoutMutation(world, visuals);
    CHECK(std::none_of(visuals.begin(), visuals.end(), [&](const auto& visual) { return visual.entity == hero; }));
    CHECK(std::any_of(visuals.begin(), visuals.end(), [&](const auto& visual) { return visual.entity == puppet; }));
}

TEST_CASE("WorldView role activity follows state and resets reused non-role views")
{
    World world;
    const Entity role = world.ecs().create();
    IdentityComponent identity;
    identity.kind = SpawnKind::Role;
    world.ecs().add(role, identity);
    world.ecs().add(role, RoleStateComponent{});
    world.ecs().add(role, TransformComponent{});
    MotionStateComponent motion;
    motion.motionName = "walk";
    world.ecs().add(role, motion);
    DisplacementComponent displacement;
    displacement.velocity.x = "10"_fx;
    world.ecs().add(role, displacement);

    const std::pair<RoleStateId, VisualRoleActivity> activities[] = {
        {RoleStateId::Idle, VisualRoleActivity::Idle},
        {RoleStateId::Walk, VisualRoleActivity::Moving},
        {RoleStateId::Patrol, VisualRoleActivity::Other},
        {RoleStateId::Chase, VisualRoleActivity::Other},
        {RoleStateId::Alert, VisualRoleActivity::Other},
        {RoleStateId::Finding, VisualRoleActivity::Other},
        {RoleStateId::Jostled, VisualRoleActivity::Other},
        {RoleStateId::Attack, VisualRoleActivity::Other},
        {RoleStateId::Hit, VisualRoleActivity::Other},
        {RoleStateId::HitSwitch, VisualRoleActivity::Other},
        {RoleStateId::HitUp, VisualRoleActivity::Other},
        {RoleStateId::HitDown, VisualRoleActivity::Other},
        {RoleStateId::HitFloor, VisualRoleActivity::Other},
        {RoleStateId::GetUp, VisualRoleActivity::Other},
        {RoleStateId::Wake, VisualRoleActivity::Other},
        {RoleStateId::Death, VisualRoleActivity::Other},
        {RoleStateId::Revive, VisualRoleActivity::Other},
        {RoleStateId::Puppet, VisualRoleActivity::Other},
        {RoleStateId::Run, VisualRoleActivity::Moving},
    };
    std::vector<VisualEntityView> visuals;
    for (const auto& [state, activity] : activities)
    {
        CAPTURE(state);
        world.ecs().get<RoleStateComponent>(role).state = state;
        collectVisualsWithoutMutation(world, visuals);
        REQUIRE(visuals.size() == 1);
        CHECK(visuals.front().entity == role);
        CHECK(visuals.front().kind == VisualEntityKind::Role);
        CHECK(visuals.front().roleActivity == activity);
        CHECK(readTownMovement(world, role).moving == (activity == VisualRoleActivity::Moving));
    }

    for (const auto kind : {SpawnKind::Effect, SpawnKind::Obstacle, SpawnKind::Goods, SpawnKind::Portal})
    {
        const Entity entity = world.ecs().create();
        identity.kind = kind;
        world.ecs().add(entity, identity);
        RoleStateComponent state;
        state.state = RoleStateId::Run;
        world.ecs().add(entity, state);
    }
    destroyTownEntity(world, role);
    collectVisualsWithoutMutation(world, visuals);
    REQUIRE(visuals.size() == 4);
    for (const auto& visual : visuals)
    {
        CHECK(visual.entity != role);
        CHECK(visual.kind != VisualEntityKind::Role);
        CHECK(visual.roleActivity == VisualRoleActivity::Other);
    }
}

TEST_CASE("HudView kit cooldown buffs and battle room combo")
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed = 2;
    setup.mode = WorldMode::Town;
    REQUIRE(world.init(setup));
    const Entity player =
        spawnTownRole(world, *character_class::defaultRoleId(CharacterClass::kSwordman), 1, {}, 1, 0);
    REQUIRE(world.ecs().alive(player));

    const auto basic = basicActionRows(world, player);
    REQUIRE(basic.size() == 4);
    CHECK(basic.front().action == conf::EnumBasicAction::Attack);
    CHECK(basic.front().entry == basicActionKey(conf::EnumBasicAction::Attack));
    CHECK(basic.front().skillId > 0);
    const auto hotbar = hotbarRows(world, player);
    REQUIRE(hotbar.size() == 12);
    CHECK(hotbar.front().page == 1);
    CHECK(hotbar.front().entry == SkillEntryKey{SkillEntryKind::Hotbar, 1});
    CHECK(hotbar.front().skillId > 0);
    CHECK(hotbar[7].leafId == mugen::conf::SkillLeafId{0});
    CHECK(!hotbar[7].entry.has_value());

    const auto hud = readPlayerHud(world, player);
    CHECK(hud.valid);
    CHECK(hud.roleId == *character_class::defaultRoleId(CharacterClass::kSwordman));
    CHECK(hud.maxHp > Fixed{});

    const auto cd = readSlotCooldown(world, player, basicActionKey(conf::EnumBasicAction::Attack));
    CHECK_FALSE(cd.cooling);

    std::vector<ActiveBuffView> buffs;
    collectActiveBuffs(world, player, buffs);
    if (const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(hud.roleId))
        if (!role->buffIds.empty() && role->buffIds.front() > 0)
        {
            buff::rules::admit(world, player, role->buffIds.front());
            collectActiveBuffs(world, player, buffs);
            CHECK_FALSE(buffs.empty());
        }

    auto& combo      = world.ecs().get<ComboMeterComponent>(player);
    combo.maxCount = 7;
    combo.maxGrade = 3;
    const auto room  = readBattleRoom(world, player);
    CHECK_FALSE(room.enabled);
    CHECK(room.maxCombo == 7);
    CHECK(room.maxEvaluate == 3);
    CHECK(room.pendingEmpty);
    CHECK(room.state == mugen::RoomState::None);
}

TEST_CASE("DebugView colliders role debug and role effect spines")
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed = 3;
    setup.mode = WorldMode::Town;
    REQUIRE(world.init(setup));
    const Entity player =
        spawnTownRole(world, *character_class::defaultRoleId(CharacterClass::kSwordman), 1, {"5"_fx, {}, {}}, 1, 0);
    REQUIRE(playerEntity(world, 0) == player);

    std::vector<ColliderDebugView> colliders;
    collectColliders(world, colliders);
    REQUIRE_FALSE(colliders.empty());
    CHECK(colliders.front().entity == player);

    std::vector<RoleDebugView> roles;
    collectRoleDebug(world, roles);
    REQUIRE_FALSE(roles.empty());
    CHECK(roles.front().roleId == *character_class::defaultRoleId(CharacterClass::kSwordman));
    CHECK(roles.front().position.x == "5"_fx);

    const auto ids = collectRoleEffectSpineIds(101);
    REQUIRE_FALSE(ids.empty());
    CHECK(std::is_sorted(ids.begin(), ids.end()));
    CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end());
    for (const int32_t id : ids)
        CHECK(conf::Config::instance().find<conf::ResSpineConfig>(id) != nullptr);
    CHECK(collectRoleEffectSpineIds(0).empty());

    const auto playerIds =
        collectPlayerEffectSpineIds(loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman)));
    REQUIRE_FALSE(playerIds.empty());
    CHECK(std::is_sorted(playerIds.begin(), playerIds.end()));
    CHECK(std::adjacent_find(playerIds.begin(), playerIds.end()) == playerIds.end());
}
