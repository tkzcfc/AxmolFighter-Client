#include "doctest.h"
#include "../support/AdmittedTransfer.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/MotionPlayer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/motion/DisplacementRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <algorithm>
#include <cstring>
#include <string>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 空输入也显式停止移动；按放同帧不留下按住重复。
void tick(World& world, InputKey key = InputKey::None, InputDirection direction = InputDirection::Neutral)
{
    PlayerInput player;
    player.direction = direction;
    player.pressed = player.released = key;
    world.tick(FrameInput{world.frame() + 1, {player}, {}, {}});
}

// 正式引导、真实资源与完整房间调度，关闭 AI 隔离状态机输入。
World makeWorld()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));

    WorldSetup setup;
    setup.seed = 31;
    setup.mode = WorldMode::Battle;
    setup.roomId = 2010101;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level = 1;
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    player.slot = 0;
    player.isAi = false;
    setup.players.push_back(player);
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    for (int frame = 0; frame < 128 &&
         world.ecs().singleton<mugen::sim::RoomState>().state != mugen::RoomState::Process; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<mugen::sim::RoomState>().state == mugen::RoomState::Process);

    // 使用真实可行走区内部，避免出生点贴边掩盖配置位移的符号。
    const auto& ranges = world.ecs().singleton<MapRegion>().moveRanges;
    REQUIRE_FALSE(ranges.empty());
    const auto range = std::max_element(ranges.begin(), ranges.end(), [](const auto& a, const auto& b) {
        return a.width * a.height < b.width * b.height;
    });
    const Entity entity = world.ecs().singleton<PlayerSlots>().entities.at(0);
    auto& transform = world.ecs().get<TransformComponent>(entity);
    transform.position = {range->x + range->width / "2"_fx, {}, range->y + range->height / "2"_fx};
    transform.towardX = 1;
    transform.vectorX = transform.vectorZ = "1"_fx;
    return world;
}

// 实体句柄跨帧保存，组件每次重新取得。
Entity hero(const World& world)
{
    const Entity entity = world.ecs().singleton<PlayerSlots>().entities.at(0);
    REQUIRE(world.ecs().alive(entity));
    return entity;
}

// 请求是配置标识，状态与曲线必须由后续完整帧建立。
void enterJostle(World& world, Entity entity, int32_t curveId = 3001)
{
    world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId = curveId;
    tick(world);
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Jostled);
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == curveId);
    REQUIRE(world.ecs().get<DisplacementComponent>(entity).curveId == curveId);
}

// 命中配置必须存在；-1 模拟没有角色位移覆盖的已接受首次命中。
void queueFirstHit(World& world, Entity entity, int32_t displacementId = -1)
{
    const auto& rows = conf::Config::instance().table<conf::battle::HitDef>();
    const auto found = std::find_if(rows.begin(), rows.end(), [](const auto& row) {
        return row.id > 0 && row.hitType == 0;
    });
    REQUIRE(found != rows.end());
    auto& hit = world.ecs().get<HitStateComponent>(entity);
    hit.pendingHitDefId = found->id;
    hit.pendingHitType = found->hitType;
    hit.pendingDisplacementId = displacementId;
    hit.pendingTowardX = 1;
    hit.stiffTime = "1000"_fx;
}

// 不注入完成位，等待真实动画、硬直与状态链自然结束。
void reachState(World& world, Entity entity, RoleStateId expected, int maxFrames = 240)
{
    for (int frame = 0; frame < maxFrames && world.ecs().get<RoleStateComponent>(entity).state != expected; ++frame)
        tick(world);
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == expected);
}

// 顿帧由计时器驱动，不能仅设置下一帧会被重算的 paused 位。
void freeze(World& world, Entity entity, Fixed duration = "1000"_fx)
{
    auto& pause = world.ecs().get<PauseComponent>(entity);
    pause.freezeMs = duration;
    pause.paused = true;
}

// 解除本夹具设置的顿帧，不保留过期暂停事实。
void unfreeze(World& world, Entity entity)
{
    world.ecs().get<PauseComponent>(entity) = PauseComponent{};
}

// 三轴分别断言，保留失败时的实际坐标且不要求向量提供比较运算符。
void checkVector(const FixedVec3& actual, const FixedVec3& expected)
{
    CHECK(actual.x == expected.x);
    CHECK(actual.y == expected.y);
    CHECK(actual.z == expected.z);
}

// 取消不应执行自然制动出口的方向翻转。
void checkReset(const World& world, Entity entity)
{
    REQUIRE(world.ecs().alive(entity));
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == -1);
    const auto displacement = world.ecs().get<DisplacementComponent>(entity);
    CHECK(displacement.curveId == -1);
    CHECK(displacement.velocity.x == Fixed{});
    CHECK(displacement.velocity.y == Fixed{});
    CHECK(displacement.velocity.z == Fixed{});
    CHECK(world.ecs().get<TransformComponent>(entity).vectorX == "1"_fx);
}
}  // namespace

TEST_CASE("role jostle: no request leaves an idle role without a curve")
{
    World world = makeWorld();
    const Entity entity = hero(world);
    const auto before = world.ecs().get<TransformComponent>(entity);
    tick(world);
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
    checkReset(world, entity);
    checkVector(world.ecs().get<TransformComponent>(entity).position, before.position);
    CHECK(world.ecs().get<TransformComponent>(entity).towardX == before.towardX);
}

TEST_CASE("role jostle: authored curves enter once persist and finish after natural settle")
{
    int32_t curveId = 3001;
    int32_t facing = 1;
    SUBCASE("3001 horizontal") {}
    SUBCASE("3001 mirrored horizontal") { facing = -1; }
    SUBCASE("3000 depth without horizontal velocity") { curveId = 3000; }
    World world = makeWorld();
    const Entity entity = hero(world);
    const auto& row = conf::Config::instance().get<conf::DisplacementConfig>(curveId);
    REQUIRE(row.velocity.size() >= 3);
    REQUIRE(row.velocityTime.size() >= 3);
    REQUIRE(row.acceleration.size() >= 3);
    REQUIRE(row.accelerationTime.size() >= 3);
    const bool horizontal = row.velocity[0] != Fixed{};
    CHECK(horizontal == (curveId == 3001));
    const Fixed vector = Fixed::fromInt(facing);
    world.ecs().get<TransformComponent>(entity).towardX = facing;
    world.ecs().get<TransformComponent>(entity).vectorX = vector;
    const auto before = world.ecs().get<TransformComponent>(entity);
    {
        auto& motion = world.ecs().get<MotionStateComponent>(entity);
        motion.rate = "0.5"_fx;
        motion.timeMs = "73"_fx;
        motion.entryId = "stale-entry";
        motion.loop = false;
        motion.playing = false;
        motion.completedLoops = 4;
        motion.completedThisFrame = true;
    }
    enterJostle(world, entity, curveId);
    const auto enteredMotion = world.ecs().get<MotionStateComponent>(entity);
    CHECK(std::string(role::motionName(RoleStateId::Jostled)) == "running");
    CHECK(enteredMotion.motionName == "running");
    CHECK(enteredMotion.loop);
    CHECK(enteredMotion.playing);
    CHECK(enteredMotion.entryId.empty());
    CHECK(enteredMotion.completedLoops == 0);
    CHECK_FALSE(enteredMotion.completedThisFrame);
    CHECK(conf::kWalkScaleTime == "1.2"_fx);
    CHECK(enteredMotion.rate == conf::kWalkScaleTime);
    const Fixed dt = world.ecs().singleton<WorldClock>().dtMs;
    const Fixed actionScale = world.ecs().get<StatsComponent>(entity).finalStat(conf::battle::BuffStat::ActionScale);
    const Fixed motionStep = dt * conf::kWalkScaleTime * actionScale;
    MotionPlayer player;
    REQUIRE(player.bind(enteredMotion.motionFile));
    REQUIRE(player.play("running", {}, true));
    REQUIRE(Fixed::fromInt(player.getDurationMs()) > motionStep * "2"_fx);
    CHECK(enteredMotion.timeMs == motionStep);

    // 只核对首步真实积分；不为曲线总距离另造像素常量或积分器。
    const auto expectedX = displacement::integrate(dt, vector * row.velocity[0], vector * row.acceleration[0],
                                                  row.accelerationTime[0], row.velocityTime[0], dt);
    const auto expectedZ = displacement::integrate(dt, row.velocity[2], row.acceleration[2],
                                                  row.accelerationTime[2], row.velocityTime[2], dt);
    const auto enteredTransform = world.ecs().get<TransformComponent>(entity);
    CHECK(enteredTransform.position.x == before.position.x + expectedX.offset);
    CHECK(enteredTransform.position.z == before.position.z + expectedZ.offset * conf::kZRate);
    CHECK(enteredTransform.towardX == (horizontal ? -facing : facing));
    CHECK(enteredTransform.vectorX == vector);
    CHECK(world.ecs().get<DisplacementComponent>(entity).velocity.x == expectedX.velocity);
    CHECK_FALSE(world.ecs().get<DisplacementComponent>(entity).wall);
    if (horizontal)
        CHECK(expectedX.offset * vector < Fixed{});
    else
    {
        CHECK(expectedX.offset == Fixed{});
        CHECK(expectedZ.offset < Fixed{});
    }

    const Fixed enteredMs = world.ecs().get<RoleStateComponent>(entity).stateMs;
    const Fixed enteredCurveMs = world.ecs().get<DisplacementComponent>(entity).elapsedMs;
    tick(world);
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Jostled);
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == curveId);
    CHECK(world.ecs().get<RoleStateComponent>(entity).stateMs == enteredMs + dt);
    CHECK(world.ecs().get<MotionStateComponent>(entity).timeMs == enteredMotion.timeMs + motionStep);
    CHECK(world.ecs().get<DisplacementComponent>(entity).elapsedMs == enteredCurveMs + dt);
    CHECK(world.ecs().get<TransformComponent>(entity).towardX == enteredTransform.towardX);

    for (int frame = 0; frame < 64 && world.ecs().get<DisplacementComponent>(entity).curveId != -1; ++frame)
    {
        tick(world);
        REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Jostled);
        CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == curveId);
        CHECK(world.ecs().get<TransformComponent>(entity).vectorX == vector);
    }
    REQUIRE(world.ecs().get<DisplacementComponent>(entity).curveId == -1);
    REQUIRE(world.ecs().get<DisplacementComponent>(entity).brake);
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == curveId);
    const auto settled = world.ecs().get<TransformComponent>(entity);
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == -1);
    CHECK(world.ecs().get<DisplacementComponent>(entity).curveId == -1);
    checkVector(world.ecs().get<DisplacementComponent>(entity).velocity, {});
    checkVector(world.ecs().get<DisplacementComponent>(entity).acceleration, {});
    CHECK(world.ecs().get<TransformComponent>(entity).vectorX == (horizontal ? -vector : vector));
    CHECK(world.ecs().get<TransformComponent>(entity).towardX == settled.towardX);
    for (int frame = 0; frame < 3; ++frame)
    {
        tick(world);
        CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
        CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == -1);
        checkVector(world.ecs().get<TransformComponent>(entity).position, settled.position);
        CHECK(world.ecs().get<TransformComponent>(entity).vectorX == (horizontal ? -vector : vector));
    }
}

TEST_CASE("role jostle: SkillRequest rejects attack and movement cannot replace the action")
{
    World world = makeWorld();
    const Entity entity = hero(world);
    World control = world.clone();
    tick(control, InputKey::Attack);
    REQUIRE(control.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Attack);
    REQUIRE(control.ecs().get<SkillCastComponent>(entity).skill != kNoSkill);
    enterJostle(world, entity);
    const Fixed elapsed = world.ecs().get<DisplacementComponent>(entity).elapsedMs;
    tick(world, InputKey::Attack, InputDirection::Right);
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Jostled);
    CHECK(world.ecs().get<SkillCastComponent>(entity).skill == kNoSkill);
    CHECK(world.ecs().get<SkillCastComponent>(entity).nextSkill == kNoSkill);
    CHECK(world.ecs().get<DisplacementComponent>(entity).curveId == 3001);
    CHECK(world.ecs().get<DisplacementComponent>(entity).elapsedMs > elapsed);
    CHECK(world.ecs().get<TransformComponent>(entity).towardX == -1);
    CHECK(world.ecs().get<TransformComponent>(entity).vectorX == "1"_fx);
    CHECK(world.ecs().get<DisplacementComponent>(entity).velocity.x < Fixed{});
    const std::string expected = "player cast rejected entity " + std::to_string(entity.value) + " key " +
                                 std::to_string(static_cast<uint32_t>(InputKey::Attack)) + " reason Jostled";
    CHECK(std::find(world.debugLines().begin(), world.debugLines().end(), expected) != world.debugLines().end());
}

TEST_CASE("role jostle: pending request waits behind Attack or an existing hit without resetting its curve")
{
    bool attacking = false;
    SUBCASE("already casting") { attacking = true; }
    SUBCASE("already in Hit") {}
    World world = makeWorld();
    const Entity entity = hero(world);
    if (attacking)
    {
        tick(world, InputKey::Attack);
        REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Attack);
        REQUIRE(displacement::rules::set(world, entity, 3001));
        world.ecs().get<ActionTimelineComponent>(entity).deferAdvance = true;
    }
    else
    {
        queueFirstHit(world, entity, 3001);
        tick(world);
        REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Hit);
    }
    world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId = 3000;
    const Fixed elapsed = world.ecs().get<DisplacementComponent>(entity).elapsedMs;
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == (attacking ? RoleStateId::Attack : RoleStateId::Hit));
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == 3000);
    CHECK(world.ecs().get<DisplacementComponent>(entity).curveId == 3001);
    CHECK(world.ecs().get<DisplacementComponent>(entity).elapsedMs > elapsed);
    CHECK(world.ecs().get<DisplacementComponent>(entity).velocity.x < Fixed{});
    for (int frame = 0; frame < 240 && world.ecs().get<RoleStateComponent>(entity).state != RoleStateId::Jostled; ++frame)
    {
        CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == 3000);
        tick(world);
    }
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Jostled);
    CHECK(world.ecs().get<DisplacementComponent>(entity).curveId == 3000);
    CHECK(world.ecs().get<TransformComponent>(entity).towardX == 1);
}

TEST_CASE("role jostle: a new first hit cancels pending or active jostle including deferred entry")
{
    bool active = false;
    bool paused = false;
    SUBCASE("pending request") {}
    SUBCASE("active curve") { active = true; }
    SUBCASE("paused pending request") { paused = true; }
    SUBCASE("paused active curve") { active = paused = true; }
    World world = makeWorld();
    const Entity entity = hero(world);
    if (active)
        enterJostle(world, entity);
    else
        world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId = 3001;
    queueFirstHit(world, entity);
    if (paused)
        freeze(world, entity);
    const auto before = world.ecs().get<TransformComponent>(entity);
    tick(world);
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Hit);
    checkReset(world, entity);
    checkVector(world.ecs().get<TransformComponent>(entity).position, before.position);
    CHECK(world.ecs().get<TransformComponent>(entity).towardX == before.towardX);
    CHECK(world.ecs().get<HitStateComponent>(entity).enterPending == paused);
    if (paused)
    {
        unfreeze(world, entity);
        tick(world);
        CHECK_FALSE(world.ecs().get<HitStateComponent>(entity).enterPending);
        checkReset(world, entity);
    }
    CHECK(world.ecs().get<HitStateComponent>(entity).pendingHitDefId == 0);
    reachState(world, entity, RoleStateId::Idle);
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == -1);
}

TEST_CASE("role jostle: pause and warning retain pending and active requests until eligible")
{
    bool active = false;
    bool warning = false;
    SUBCASE("paused pending") {}
    SUBCASE("paused active") { active = true; }
    SUBCASE("warning pending") { warning = true; }
    SUBCASE("warning active") { active = warning = true; }
    World world = makeWorld();
    const Entity entity = hero(world);
    if (active)
        enterJostle(world, entity);
    else
        world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId = 3001;
    if (warning)
    {
        // 注入已发生的警告入口事实，不修改任何配置行。
        auto& occurrence = world.ecs().singleton<mugen::sim::RoomState>().warning;
        occurrence.phase = BossWarningPhase::BossBlocking;
        occurrence.startFrame = world.frame();
        occurrence.durationFrames = 3;
    }
    else
        freeze(world, entity, world.ecs().singleton<WorldClock>().dtMs * "4"_fx);
    const auto role = world.ecs().get<RoleStateComponent>(entity);
    const auto motion = world.ecs().get<MotionStateComponent>(entity);
    const auto displacement = world.ecs().get<DisplacementComponent>(entity);
    const auto transform = world.ecs().get<TransformComponent>(entity);
    for (int frame = 0; frame < 3; ++frame)
    {
        tick(world);
        CHECK(world.ecs().get<RoleStateComponent>(entity).state == role.state);
        CHECK(world.ecs().get<RoleStateComponent>(entity).stateMs == role.stateMs);
        CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == 3001);
        CHECK(world.ecs().get<MotionStateComponent>(entity).timeMs == motion.timeMs);
        CHECK(world.ecs().get<MotionStateComponent>(entity).rate == motion.rate);
        CHECK(world.ecs().get<DisplacementComponent>(entity).curveId == displacement.curveId);
        CHECK(world.ecs().get<DisplacementComponent>(entity).elapsedMs == displacement.elapsedMs);
        checkVector(world.ecs().get<DisplacementComponent>(entity).velocity, displacement.velocity);
        checkVector(world.ecs().get<TransformComponent>(entity).position, transform.position);
        CHECK(world.ecs().get<TransformComponent>(entity).towardX == transform.towardX);
    }
    tick(world);
    CHECK_FALSE(room::rules::roleUpdatesBlocked(world, entity));
    CHECK_FALSE(world.ecs().get<PauseComponent>(entity).paused);
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Jostled);
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == 3001);
    CHECK(world.ecs().get<DisplacementComponent>(entity).curveId == 3001);
    const auto resumed = world.ecs().get<DisplacementComponent>(entity);
    const Fixed resumedStep = world.ecs().singleton<WorldClock>().dtMs * resumed.extraTimeScale;
    CHECK(resumed.elapsedMs == (active ? displacement.elapsedMs : Fixed{}) + resumedStep);
    CHECK(world.ecs().get<TransformComponent>(entity).towardX == -1);
}

TEST_CASE("role jostle: puppet cancellation resets only an active jostle curve")
{
    RoleStateId prior = RoleStateId::Jostled;
    SUBCASE("active jostle") {}
    SUBCASE("pending behind Attack keeps its curve") { prior = RoleStateId::Attack; }
    SUBCASE("pending behind Hit keeps its curve") { prior = RoleStateId::Hit; }
    World world = makeWorld();
    const Entity entity = hero(world);
    if (prior == RoleStateId::Jostled)
        enterJostle(world, entity);
    else if (prior == RoleStateId::Attack)
    {
        tick(world, InputKey::Attack);
        REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Attack);
        REQUIRE(displacement::rules::set(world, entity, 3001));
    }
    else
    {
        queueFirstHit(world, entity, 3001);
        tick(world);
        REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Hit);
    }
    if (prior != RoleStateId::Jostled)
        world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId = 3000;
    const Fixed elapsed = world.ecs().get<DisplacementComponent>(entity).elapsedMs;
    const auto before = world.ecs().get<TransformComponent>(entity);
    world.ecs().get<RoleStateComponent>(entity).puppetRequested = true;
    world.ecs().get<RoleStateComponent>(entity).puppetState = RoleStateId::Puppet;
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Puppet);
    CHECK_FALSE(world.ecs().get<RoleStateComponent>(entity).puppetRequested);
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == -1);
    CHECK(world.ecs().get<TransformComponent>(entity).vectorX == before.vectorX);
    if (prior == RoleStateId::Jostled)
    {
        checkReset(world, entity);
        checkVector(world.ecs().get<TransformComponent>(entity).position, before.position);
    }
    else
    {
        CHECK(world.ecs().get<DisplacementComponent>(entity).curveId == 3001);
        CHECK(world.ecs().get<DisplacementComponent>(entity).elapsedMs > elapsed);
        CHECK(world.ecs().get<DisplacementComponent>(entity).velocity.x < Fixed{});
    }
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Puppet);
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == -1);
}

TEST_CASE("role jostle: external displacement reset cancels instead of restarting a stale request")
{
    World world = makeWorld();
    const Entity entity = hero(world);
    enterJostle(world, entity);
    REQUIRE_FALSE(world.ecs().get<DisplacementComponent>(entity).brake);
    const auto before = world.ecs().get<TransformComponent>(entity);
    displacement::rules::reset(world, entity);
    REQUIRE(world.ecs().get<DisplacementComponent>(entity).curveId == -1);
    REQUIRE_FALSE(world.ecs().get<DisplacementComponent>(entity).brake);
    for (int frame = 0; frame < 4; ++frame)
    {
        tick(world);
        CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
        checkReset(world, entity);
        checkVector(world.ecs().get<TransformComponent>(entity).position, before.position);
        CHECK(world.ecs().get<TransformComponent>(entity).towardX == before.towardX);
    }
}

TEST_CASE("role jostle: admitted room transfer clears the retained role request")
{
    bool active = false;
    SUBCASE("pending at transfer") {}
    SUBCASE("active at transfer") { active = true; }
    World world = makeWorld();
    const Entity entity = hero(world);
    if (active)
        enterJostle(world, entity);
    else
    {
        world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId = 3001;
        freeze(world, entity);
    }
    const auto current = world.ecs().singleton<mugen::sim::RoomState>().config;
    const auto& rooms = conf::Config::instance().table<conf::RoomConfig>();
    const auto destination = std::find_if(rooms.begin(), rooms.end(), [&](const auto& room) {
        return room.id != current.id && room.mapKey == current.mapKey;
    });
    REQUIRE(destination != rooms.end());
    const int32_t target = destination->id;
    const auto arrival = world.ecs().get<TransformComponent>(entity).position;
    test::admitTransferRequest(world, target, arrival);
    tick(world);
    CHECK(world.ecs().singleton<mugen::sim::RoomState>().roomId == target);
    CHECK(world.ecs().singleton<MapRegion>().enteredFrame == world.frame());
    CHECK(hero(world) == entity);
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
    checkReset(world, entity);
    checkVector(world.ecs().get<TransformComponent>(entity).position, arrival);
    unfreeze(world, entity);
    for (int frame = 0; frame < 4; ++frame)
    {
        tick(world);
        CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
        CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == -1);
        CHECK(world.ecs().get<DisplacementComponent>(entity).curveId == -1);
    }
}

TEST_CASE("role jostle: Death clears requests and resets nonunit motion rate through immediate hit and deferred paths")
{
    bool active = false;
    bool hit = false;
    bool paused = false;
    SUBCASE("immediate pending request") {}
    SUBCASE("immediate active jostle") { active = true; }
    SUBCASE("death waits for an existing hit curve") { hit = true; }
    SUBCASE("paused death defers animation entry") { paused = true; }
    World world = makeWorld();
    const Entity entity = hero(world);
    if (active)
        enterJostle(world, entity);
    else if (hit)
    {
        queueFirstHit(world, entity, 3001);
        tick(world);
        REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Hit);
    }
    if (!active)
        world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId = 3000;
    world.ecs().get<MotionStateComponent>(entity).rate = "0.5"_fx;
    world.ecs().get<RoleStateComponent>(entity).deathRequested = true;
    if (paused)
        freeze(world, entity);
    const Fixed elapsed = world.ecs().get<DisplacementComponent>(entity).elapsedMs;
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == -1);
    if (hit)
    {
        CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Hit);
        CHECK(world.ecs().get<DisplacementComponent>(entity).curveId == 3001);
        CHECK(world.ecs().get<DisplacementComponent>(entity).elapsedMs > elapsed);
        reachState(world, entity, RoleStateId::Death);
    }
    if (paused)
    {
        CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Death);
        CHECK(world.ecs().get<HitStateComponent>(entity).enterPending);
        CHECK(world.ecs().get<MotionStateComponent>(entity).rate == "0.5"_fx);
        unfreeze(world, entity);
        tick(world);
    }
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Death);
    CHECK(world.ecs().get<MotionStateComponent>(entity).motionName == "death");
    CHECK_FALSE(world.ecs().get<MotionStateComponent>(entity).loop);
    CHECK(world.ecs().get<MotionStateComponent>(entity).rate == "1"_fx);
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == -1);
    CHECK_FALSE(world.ecs().get<HitStateComponent>(entity).enterPending);

    // 死亡期间新到的旧请求也不能越过复活生命周期再次进入。
    world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId = 3001;
    world.ecs().get<RoleStateComponent>(entity).reviveRequested = true;
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
    CHECK_FALSE(world.ecs().get<RoleStateComponent>(entity).reviveRequested);
    CHECK_FALSE(world.ecs().get<RoleStateComponent>(entity).deathRequested);
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == -1);
    CHECK_FALSE(world.ecs().get<HealthComponent>(entity).dead);
    CHECK(world.ecs().get<HealthComponent>(entity).hp == world.ecs().get<HealthComponent>(entity).maxHp);
    tick(world);
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == -1);
}

TEST_CASE("role jostle: paused timed expiry cancels before deferred Death entry and restores rate one")
{
    bool active = false;
    bool retainedHero = true;
    SUBCASE("pending request")
    {
        SUBCASE("Hero identity is retained") {}
        SUBCASE("controlled non-Hero identity is cleaned up") { retainedHero = false; }
    }
    SUBCASE("active curve")
    {
        active = true;
        SUBCASE("Hero identity is retained") {}
        SUBCASE("controlled non-Hero identity is cleaned up") { retainedHero = false; }
    }
    World world = makeWorld();
    const Entity owner = hero(world);
    SpawnRequest request;
    request.kind = SpawnKind::Role;
    request.configId = world.ecs().get<IdentityComponent>(owner).configId;
    request.owner = owner;
    request.lifetimeMs = 1000000;
    request.level = 1;
    request.camp = static_cast<int32_t>(EntityCamp::Our);
    request.position = world.ecs().get<TransformComponent>(owner).position;
    request.vectorX = "1"_fx;
    const Entity entity = life::rules::materialize(world, request, SpawnStage::Lifecycle);
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(world.ecs().has<SummonComponent>(entity));
    REQUIRE_FALSE(world.ecs().get<IdentityComponent>(entity).playerSlot.has_value());
    REQUIRE(world.ecs().get<IdentityComponent>(entity).roleType == EntityRoleType::kHero);
    // 沿用已装配的英雄动作资源，只控制生命周期身份，不声称自然的非英雄出生路径。
    if (!retainedHero)
        world.ecs().get<IdentityComponent>(entity).roleType = EntityRoleType::kSummon;
    tick(world);
    REQUIRE(world.ecs().alive(entity));
    if (active)
        enterJostle(world, entity);
    else
        world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId = 3001;
    queueFirstHit(world, entity);
    world.ecs().get<MotionStateComponent>(entity).rate = "0.5"_fx;
    world.ecs().get<SummonComponent>(entity).remainingMs = world.ecs().singleton<WorldClock>().dtMs;
    freeze(world, entity);
    const auto before = world.ecs().get<TransformComponent>(entity);
    const auto motion = world.ecs().get<MotionStateComponent>(entity);
    tick(world);
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Death);
    CHECK(world.ecs().get<SummonComponent>(entity).remainingMs == "-1"_fx);
    CHECK(world.ecs().get<HealthComponent>(entity).dead);
    CHECK(world.ecs().get<HealthComponent>(entity).hp == Fixed{});
    CHECK(world.ecs().get<HitStateComponent>(entity).pendingHitDefId == 0);
    CHECK(world.ecs().get<HitStateComponent>(entity).enterPending);
    checkReset(world, entity);
    checkVector(world.ecs().get<TransformComponent>(entity).position, before.position);
    CHECK(world.ecs().get<MotionStateComponent>(entity).motionName == motion.motionName);
    CHECK(world.ecs().get<MotionStateComponent>(entity).timeMs == motion.timeMs);
    CHECK(world.ecs().get<MotionStateComponent>(entity).rate == "0.5"_fx);
    unfreeze(world, entity);
    tick(world);
    REQUIRE(world.ecs().alive(entity));
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Death);
    CHECK_FALSE(world.ecs().get<HitStateComponent>(entity).enterPending);
    CHECK(world.ecs().get<HitStateComponent>(entity).displacementId == -1);
    CHECK(world.ecs().get<MotionStateComponent>(entity).motionName == "death");
    CHECK(world.ecs().get<MotionStateComponent>(entity).rate == "1"_fx);
    checkReset(world, entity);
    // 动作已完成，但完成事实仍要等待下一真实帧的严格死亡时钟门槛。
    REQUIRE(world.ecs().get<MotionStateComponent>(entity).completedLoops > 0);
    const auto identity = world.ecs().get<IdentityComponent>(entity);
    const std::string completion = "deathcompleted role:" + std::to_string(identity.configId) + '#' +
                                   std::to_string(identity.ordinal);
    CHECK_FALSE(world.ecs().get<RoleStateComponent>(entity).deathCompleted);
    tick(world);
    int completed = static_cast<int>(std::count(world.traceLines().begin(), world.traceLines().end(), completion));
    CHECK(completed == 1);
    for (int frame = 0; frame < 20; ++frame)
    {
        if (retainedHero)
        {
            REQUIRE(world.ecs().alive(entity));
            CHECK(world.ecs().get<RoleStateComponent>(entity).deathCompleted);
            CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Death);
            CHECK_FALSE(world.ecs().has<DespawningComponent>(entity));
        }
        else
            CHECK_FALSE(world.ecs().alive(entity));
        tick(world);
        completed += static_cast<int>(std::count(world.traceLines().begin(), world.traceLines().end(), completion));
    }
    CHECK(completed == 1);
    CHECK(world.ecs().alive(entity) == retainedHero);
    if (retainedHero)
        CHECK(world.ecs().get<RoleStateComponent>(entity).deathCompleted);
}

TEST_CASE("role jostle: pending and active clone snapshot continuations match every tick through exit")
{
    bool active = false;
    SUBCASE("pending behind ordinary pause") {}
    SUBCASE("partially advanced active curve") { active = true; }
    World world = makeWorld();
    const Entity entity = hero(world);
    if (active)
    {
        enterJostle(world, entity);
        tick(world);
        REQUIRE(world.ecs().get<DisplacementComponent>(entity).elapsedMs > Fixed{});
        REQUIRE(world.ecs().get<DisplacementComponent>(entity).curveId == 3001);
        REQUIRE(world.ecs().get<MotionStateComponent>(entity).rate == conf::kWalkScaleTime);
    }
    else
    {
        world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId = 3001;
        world.ecs().get<MotionStateComponent>(entity).rate = "0.5"_fx;
        freeze(world, entity, world.ecs().singleton<WorldClock>().dtMs * "3"_fx);
        tick(world);
        REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
        REQUIRE(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == 3001);
    }
    World cloned = world.clone();
    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    CHECK(cloned.hash() == world.hash());
    CHECK(restored.hash() == world.hash());
    ByteBuffer again;
    restored.serialize(again);
    REQUIRE(again.len() == snapshot.len());
    CHECK(std::memcmp(again.data(), snapshot.data(), snapshot.len()) == 0);
    bool sawJostled = active;
    for (int frame = 0; frame < 24; ++frame)
    {
        tick(world);
        tick(cloned);
        tick(restored);
        CHECK(cloned.hash() == world.hash());
        CHECK(restored.hash() == world.hash());
        const auto state = world.ecs().get<RoleStateComponent>(entity);
        sawJostled = sawJostled || state.state == RoleStateId::Jostled;
        for (const World* continuation : {&cloned, &restored})
        {
            CHECK(continuation->ecs().get<RoleStateComponent>(entity).state == state.state);
            CHECK(continuation->ecs().get<RoleStateComponent>(entity).jostleDisplacementId == state.jostleDisplacementId);
            CHECK(continuation->ecs().get<DisplacementComponent>(entity).curveId ==
                  world.ecs().get<DisplacementComponent>(entity).curveId);
            checkVector(continuation->ecs().get<TransformComponent>(entity).position,
                        world.ecs().get<TransformComponent>(entity).position);
            CHECK(continuation->ecs().get<MotionStateComponent>(entity).timeMs ==
                  world.ecs().get<MotionStateComponent>(entity).timeMs);
            CHECK(continuation->ecs().get<MotionStateComponent>(entity).rate ==
                  world.ecs().get<MotionStateComponent>(entity).rate);
        }
    }
    CHECK(sawJostled);
    CHECK(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
    CHECK(world.ecs().get<RoleStateComponent>(entity).jostleDisplacementId == -1);
    CHECK(world.ecs().get<DisplacementComponent>(entity).curveId == -1);
    CHECK(world.ecs().get<TransformComponent>(entity).towardX == -1);
    CHECK(world.ecs().get<TransformComponent>(entity).vectorX == "-1"_fx);
}
