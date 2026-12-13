#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/SkillDef.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/sim/motion/DisplacementRules.h"
#include <string>

using namespace mugen;
using namespace mugen::sim;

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

World makeWorld()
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
    player.level  = 1;
    player.camp   = 2;
    player.slot   = 0;
    player.isAi   = false;
    setup.players.push_back(player);
    setup.copyId    = 0;
    setup.aiEnabled = false;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

Entity roleByConfig(World& world, int32_t configId)
{
    Entity found;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.configId == configId && identity.kind == SpawnKind::Role)
            found = entity;
    });
    return found;
}
}  // namespace

TEST_CASE("attack intent keeps stick quadrant after clearing run mode")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    REQUIRE(hero.value != 0);
    auto& intent = world.ecs().get<IntentComponent>(hero);
    intent.move.mode     = MoveMode::Run;
    intent.move.quadrant = ControlQuadrant::DownLeft;
    intent.move.angle    = 0;
    world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Attack;
    world.ecs().get<PlayerControlComponent>(hero).requests.clear();
    runPlayerIntent(world);
    CHECK(intent.move.mode == MoveMode::None);
    CHECK(intent.move.quadrant == ControlQuadrant::DownLeft);
    CHECK(intent.move.angle == 0);
}

TEST_CASE("free-move clip control faces the stick and writes control velocity")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    REQUIRE(hero.value != 0);
    const auto* clip = conf::Config::instance().find<conf::battle::ClipDef>(930780);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->control.mode == conf::battle::ClipControlMode::FreeMove);
    REQUIRE(clip->displacementId == -1);

    auto& transform = world.ecs().get<TransformComponent>(hero);
    transform.towardX = 1;
    transform.vectorX = Fixed::fromInt(1);
    auto& intent = world.ecs().get<IntentComponent>(hero);
    intent.move.mode     = MoveMode::None;
    intent.move.quadrant = ControlQuadrant::DownLeft;
    intent.move.angle    = 0;

    REQUIRE(timeline::rules::enterClip(world, hero, 930780, false, false));
    timeline::rules::applyClipControl(world, hero);
    CHECK(transform.towardX == -1);
    CHECK(world.ecs().get<DisplacementComponent>(hero).velocity.x < Fixed{});

    world.ecs().get<DisplacementComponent>(hero).velocity = {};
    auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
    timeline.animationEnd = true;
    timeline.clipMs       = world.ecs().singleton<WorldClock>().dtMs;
    timeline::rules::applyClipControl(world, hero);
    CHECK(world.ecs().get<DisplacementComponent>(hero).velocity.x < Fixed{});
}

TEST_CASE("Normal and extra cancel windows open together only past the shared threshold")
{
    auto world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    REQUIRE(hero.value != 0);
    auto& clock = world.ecs().singleton<WorldClock>();
    clock.frame = 1;
    const auto& book = world.ecs().get<SkillBookComponent>(hero);
    const int32_t attack = book.find(basicActionKey(conf::EnumBasicAction::Attack), 1);
    const int32_t dodge = book.find(basicActionKey(conf::EnumBasicAction::Dodge), 1);
    REQUIRE(attack != kNoSkill);
    REQUIRE(dodge != kNoSkill);
    auto& config = conf::Config::instance();
    const int32_t dodgeId = book.skills[static_cast<size_t>(dodge)].configId;
    test::ScopedConfigOverride dodgeDef(config.getById<conf::battle::SkillDef>(dodgeId));
    dodgeDef.value().sorder = -1;
    test::ScopedConfigOverride clip(config.getById<conf::battle::ClipDef>(930780));
    clip.value().rate = "1"_fx;
    clip.value().cancel.normalFrame = 2;
    clip.value().cancel.extraFrame = 2;
    const Fixed threshold = "1000"_fx * kLogicDtSec * "2"_fx;

    world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Attack;
    world.ecs().get<IntentComponent>(hero).move.quadrant = ControlQuadrant::DownLeft;
    auto& transform = world.ecs().get<TransformComponent>(hero);
    transform.towardX = 1;
    auto& cast = world.ecs().get<SkillCastComponent>(hero);
    cast.skill = attack;
    cast.nextSkill = dodge;
    cast.allowInterrupt = false;
    auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
    // 留一个后续片段，避免施法结束重置刚打开的许可。
    timeline.clips = {930780, 930780};
    REQUIRE(timeline::rules::enterClip(world, hero, 930780, false, false));
    timeline.clipMs = threshold - clock.dtMs;
    const auto& velocity = world.ecs().get<DisplacementComponent>(hero).velocity;
    SUBCASE("exactly at the threshold the current clip still controls movement")
    {
        runTimelineRoles(world);
        CHECK(timeline.clipMs == threshold);
        CHECK_FALSE(cast.allowInterrupt);
        CHECK_FALSE(cast.allowExtraInterrupt);
        CHECK_FALSE(cast.switched);
        CHECK(timeline.index == 0);
        CHECK(transform.towardX == -1);
        CHECK(velocity.x < Fixed{});
    }
    SUBCASE("one fixed unit later both permissions are set and the clip advances once")
    {
        timeline.clipMs += Fixed::fromRaw(1);
        runTimelineRoles(world);
        CHECK(cast.allowInterrupt);
        CHECK(cast.allowExtraInterrupt);
        CHECK(cast.switched);
        CHECK(timeline.index == 1);
        CHECK(timeline.clipMs == Fixed{});
        CHECK(transform.towardX == 1);
        CHECK(velocity.x == Fixed{});
    }
    CHECK(cast.skill == attack);
    CHECK(cast.nextSkill == dodge);
}

TEST_CASE("key request during attack keeps sticky stick")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    REQUIRE(hero.value != 0);
    auto& intent         = world.ecs().get<IntentComponent>(hero);
    intent.move.mode     = MoveMode::Run;
    intent.move.quadrant = ControlQuadrant::DownLeft;
    intent.move.angle    = 0;
    world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Attack;
    world.ecs().get<PlayerControlComponent>(hero).requests.push_back({InputDirection::Neutral, InputKey::Hotbar5});
    runPlayerIntent(world);
    const auto& move = intent.move;
    CHECK(move.mode == MoveMode::None);
    CHECK(move.quadrant == ControlQuadrant::DownLeft);
    CHECK(move.angle == 0);
    REQUIRE(intent.buttons.size() == 1);
    CHECK(intent.buttons[0].key == InputKey::Hotbar5);
}

TEST_CASE("ranger 930190 clip 10902 has six FreeMove displacement frames")
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed   = 31;
    setup.mode   = WorldMode::Battle;
    setup.roomId = 2071501;
    const auto* room = conf::Config::instance().find<conf::RoomConfig>(2071501);
    REQUIRE(room != nullptr);
    PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kRanger));
    player.level  = 1;
    player.camp   = 2;
    player.slot   = 0;
    player.isAi   = false;
    setup.players.push_back(player);
    setup.aiEnabled = false;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());

    const Entity hero = roleByConfig(world, 102);
    REQUIRE(hero.value != 0);
    auto& book = world.ecs().get<SkillBookComponent>(hero);
    int32_t index = kNoSkill;
    for (int32_t i = 0; i < static_cast<int32_t>(book.skills.size()); ++i)
        if (book.skills[static_cast<size_t>(i)].configId == 930190)
            index = i;
    REQUIRE(index != kNoSkill);

    world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Attack;
    auto& intent = world.ecs().get<IntentComponent>(hero);
    intent.move.mode     = MoveMode::None;
    intent.move.quadrant = ControlQuadrant::DownLeft;
    intent.move.angle    = 0;
    skill::rules::beginCast(world, hero, index, true);

    Fixed lastX = world.ecs().get<TransformComponent>(hero).position.x;
    int moves   = 0;
    std::string log;
    for (int step = 1; step <= 16; ++step)
    {
        world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
        const auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
        const auto& pos      = world.ecs().get<TransformComponent>(hero).position;
        const auto& vel      = world.ecs().get<DisplacementComponent>(hero).velocity;
        const Fixed dx       = pos.x - lastX;
        log += std::to_string(step) + " clip=" + std::to_string(timeline.clipId) +
               " clipMs=" + std::to_string(timeline.clipMs.toInt()) +
               " end=" + (timeline.animationEnd ? "1" : "0") +
               " defer=" + (timeline.deferAdvance ? "1" : "0") +
               " vel=" + std::to_string(vel.x.toInt()) +
               " dx=" + std::to_string(dx.toInt()) + "\n";
        if (timeline.clipId == 930780 && dx < Fixed{})
            ++moves;
        lastX = pos.x;
        intent.move.quadrant = ControlQuadrant::DownLeft;
        intent.move.angle    = 0;
        intent.move.mode     = MoveMode::None;
        world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Attack;
    }
    INFO(log);
    CHECK(moves == 6);
}

TEST_CASE("disp- uses end-of-frame position after a replacement curve")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    REQUIRE(hero.value != 0);
    auto& transform      = world.ecs().get<TransformComponent>(hero);
    transform.position = {Fixed::fromInt(100), {}, Fixed::fromInt(250)};
    transform.towardX  = -1;
    transform.vectorX  = "-1"_fx;
    REQUIRE(displacement::rules::set(world, hero, 934660));
    runDisplacement(world);
    displacement::rules::reset(world, hero);
    REQUIRE(displacement::rules::set(world, hero, 922030));
    runDisplacement(world);
    const Fixed liveX = world.ecs().get<TransformComponent>(hero).position.x;
    runDebugSink(world);
    const auto toMilli = [](Fixed value) {
        const int64_t scaled = value.raw * 1000;
        int64_t result       = scaled / Fixed::kOne;
        if (scaled % Fixed::kOne != 0 && scaled < 0)
            --result;
        return result;
    };
    bool found = false;
    for (const auto& line : world.traceLines())
    {
        if (line.find("disp- ") != 0 || line.find(" 934660 ") == std::string::npos)
            continue;
        found = true;
        CHECK(line.find(' ' + std::to_string(toMilli(liveX)) + ' ') != std::string::npos);
    }
    CHECK(found);
}

TEST_CASE("wall policy Pass skips map clamp")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    REQUIRE(hero.value != 0);
    // bootstrap 出生阶段是 Room，出生帧位移会被跳过；推一帧后再积分。
    world.ecs().singleton<WorldClock>().frame = 1;

    auto& region = world.ecs().singleton<MapRegion>();
    region.moveRanges = {{Fixed::fromInt(33), Fixed::fromInt(200), Fixed::fromInt(400), Fixed::fromInt(100)}};

    auto place = [&] {
        auto& transform      = world.ecs().get<TransformComponent>(hero);
        transform.position = {Fixed::fromInt(80), {}, Fixed::fromInt(250)};
        transform.towardX  = -1;
        transform.vectorX  = "-1"_fx;
        world.ecs().get<HitboxesComponent>(hero).radius = Fixed::fromInt(20);
        REQUIRE(displacement::rules::set(world, hero, 980071));
    };

    place();
    world.ecs().get<DisplacementComponent>(hero).wallPolicy =
        static_cast<int32_t>(conf::battle::ClipWallPolicy::Default);
    for (int i = 0; i < 8; ++i)
        runDisplacement(world);
    const Fixed clamped = world.ecs().get<TransformComponent>(hero).position.x;
    CHECK(clamped == Fixed::fromInt(53));
    CHECK(world.ecs().get<DisplacementComponent>(hero).wall);

    place();
    world.ecs().get<DisplacementComponent>(hero).wallPolicy =
        static_cast<int32_t>(conf::battle::ClipWallPolicy::Pass);
    for (int i = 0; i < 8; ++i)
        runDisplacement(world);
    const auto& passDisp = world.ecs().get<DisplacementComponent>(hero);
    CHECK(world.ecs().get<TransformComponent>(hero).position.x < Fixed::fromInt(53));
    CHECK_FALSE(passDisp.wall);
}
