#include "InputTestSupport.h"
#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/core/serialize/Hash.h"

#include <string>

using namespace mugen;
using namespace mugen::sim;

// Wake 当帧施法竞态：SkillRequest 先于 RoleFSM，Wake 不属 isTobeHit，提交后 updateWake 不得 playIdle 覆盖已进段的技能动作。
namespace
{
// 挂载 VFS 并加载配置（幂等）。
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

// 构造战斗世界（剑士默认装配，关 AI）。
World makeWorld()
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed   = 31;
    setup.mode   = WorldMode::Battle;
    setup.roomId = 2010101;
    const auto* room = conf::Config::instance().find<conf::RoomConfig>(2010101);
    REQUIRE(room != nullptr);
    PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level  = 1;
    player.camp   = 2;
    player.slot   = 0;
    player.isAi   = false;
    setup.players.push_back(player);
    setup.aiEnabled = false;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

// 取得主控玩家实体。
Entity hero(World& world)
{
    const auto& slots = world.ecs().singleton<PlayerSlots>().entities;
    return slots.empty() ? Entity{} : slots.begin()->second;
}

// 显式空输入（Neutral，无按住），避免缺帧保留上一次按键。
FrameInput idleInput(uint64_t frame)
{
    return inputtest::frameWith(frame, inputtest::dirInput(0, InputDirection::Neutral));
}

// 点按一个键。
FrameInput tapKey(uint64_t frame, InputKey key)
{
    return inputtest::frameWith(frame, inputtest::tapInput(0, key));
}

// 按住一个键；first 为真时带 Pressed 边沿。
FrameInput holdKey(uint64_t frame, InputKey key, bool first)
{
    PlayerInput input = inputtest::dirInput(0, InputDirection::Neutral);
    input.held        = key;
    if (first)
        input.pressed = key;
    return inputtest::frameWith(frame, input);
}

// 推进直到进入期望状态（检查在 tick 之前，不跨过首帧）。
bool tickUntilState(World& world, Entity entity, RoleStateId expected, int maxFrames)
{
    for (int i = 0; i < maxFrames; ++i)
    {
        if (world.ecs().get<RoleStateComponent>(entity).state == expected)
            return true;
        world.tick(idleInput(world.frame() + 1));
    }
    return world.ecs().get<RoleStateComponent>(entity).state == expected;
}

// 位移曲线能产生 air/lie，击倒链才能从 HitUp/HitDown 落地。
bool knockdownDisplacementCanLand(const conf::DisplacementConfig& disp)
{
    const Fixed yVelocity = disp.velocity.size() > 1 ? disp.velocity[1] : Fixed{};
    return disp.gravity != Fixed{} || yVelocity != Fixed{};
}

// 查找 hitType=1 且位移可落地的击倒受击配置。
int32_t findKnockdownHitDefId()
{
    for (const auto& row : conf::Config::instance().table<conf::battle::HitDef>())
    {
        if (row.hitType != 1 || row.displacementId <= 0)
            continue;
        const auto* disp = conf::Config::instance().find<conf::DisplacementConfig>(row.displacementId);
        if (disp != nullptr && knockdownDisplacementCanLand(*disp))
            return row.id;
    }
    return 0;
}

// 真实击倒链：Idle 注入 hitType=1 挂起受击，必须在 World::tick 下经 Hit 族 → HitFloor → GetUp 进入首帧 Wake。
void driveKnockdownToWake(World& world, Entity entity)
{
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Idle);
    const int32_t hitDefId = findKnockdownHitDefId();
    REQUIRE(hitDefId > 0);
    const auto* data = conf::Config::instance().find<conf::battle::HitDef>(hitDefId);
    REQUIRE(data != nullptr);
    REQUIRE(data->hitType == 1);
    const auto* disp = conf::Config::instance().find<conf::DisplacementConfig>(data->displacementId);
    REQUIRE(disp != nullptr);
    REQUIRE(knockdownDisplacementCanLand(*disp));

    auto& hit                 = world.ecs().get<HitStateComponent>(entity);
    hit.pendingHitDefId       = data->id;
    hit.pendingHitType        = data->hitType;
    hit.pendingDisplacementId = data->displacementId;
    hit.pendingTowardX        = 1;
    hit.stiffTime             = Fixed::fromInt(data->stiffTime);

    CAPTURE(hitDefId);
    CAPTURE(data->displacementId);

    world.tick(idleInput(world.frame() + 1));
    REQUIRE(world.ecs().get<HitStateComponent>(entity).pendingHitDefId == 0);
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Hit);

    bool sawHitFloor = false;
    bool sawGetUp    = false;
    RoleStateId last = RoleStateId::Hit;
    constexpr int kMaxFrames = 480;
    for (int i = 0; i < kMaxFrames; ++i)
    {
        last = world.ecs().get<RoleStateComponent>(entity).state;
        if (last == RoleStateId::HitFloor)
            sawHitFloor = true;
        if (last == RoleStateId::GetUp)
            sawGetUp = true;
        if (last == RoleStateId::Wake)
            break;
        world.tick(idleInput(world.frame() + 1));
    }
    last = world.ecs().get<RoleStateComponent>(entity).state;
    if (last == RoleStateId::HitFloor)
        sawHitFloor = true;
    if (last == RoleStateId::GetUp)
        sawGetUp = true;

    CAPTURE(static_cast<int>(last));
    CAPTURE(sawHitFloor);
    CAPTURE(sawGetUp);
    REQUIRE(sawHitFloor);
    REQUIRE(sawGetUp);
    REQUIRE(last == RoleStateId::Wake);
    REQUIRE_FALSE(role::isTobeHit(last));
}

// 基本攻击在技能簿中的下标。
int32_t attackSkillIndex(const SkillBookComponent& book)
{
    return book.find(basicActionKey(conf::EnumBasicAction::Attack), 1);
}

// 当帧施法已提交：Attack、时间轴活跃、动作不是 stand。
void requireLiveSkillCast(World& world, Entity entity)
{
    const auto& state    = world.ecs().get<RoleStateComponent>(entity);
    const auto& cast     = world.ecs().get<SkillCastComponent>(entity);
    const auto& timeline = world.ecs().get<ActionTimelineComponent>(entity);
    const auto& motion   = world.ecs().get<MotionStateComponent>(entity);
    CAPTURE(static_cast<int>(state.state));
    CAPTURE(cast.skill);
    CAPTURE(timeline.clipId);
    CAPTURE(timeline.loops);
    CAPTURE(motion.motionName);
    CAPTURE(motion.loop);
    CHECK(state.state == RoleStateId::Attack);
    CHECK(cast.skill != kNoSkill);
    CHECK_FALSE(timeline.finished);
    CHECK(timeline.clipId != 0);
    CHECK(motion.motionName != std::string(role::motionName(RoleStateId::Idle)));
    CHECK(motion.motionName != std::string("stand"));
}

// World::tick 帧末会清空 StateEvent；用 prev/state 断言 Wake→Attack 合法。
void requireLegalWakeCastTransition(World& world, Entity entity)
{
    const auto& state = world.ecs().get<RoleStateComponent>(entity);
    CHECK(state.prev == RoleStateId::Wake);
    CHECK(state.state == RoleStateId::Attack);
}

// 等施法结束回到可控待机。
bool waitCastIdle(World& world, Entity entity, int maxFrames)
{
    for (int i = 0; i < maxFrames; ++i)
    {
        const auto& cast  = world.ecs().get<SkillCastComponent>(entity);
        const auto& state = world.ecs().get<RoleStateComponent>(entity);
        if (cast.skill == kNoSkill && state.state == RoleStateId::Idle)
            return true;
        world.tick(idleInput(world.frame() + 1));
    }
    const auto& cast  = world.ecs().get<SkillCastComponent>(entity);
    const auto& state = world.ecs().get<RoleStateComponent>(entity);
    return cast.skill == kNoSkill && state.state == RoleStateId::Idle;
}

// 右移 bounded 帧产生正向水平位移，再 Neutral 停止回 Idle。
void requireMovedRightThenIdle(World& world, Entity entity)
{
    const Fixed startX = world.ecs().get<TransformComponent>(entity).position.x;
    bool sawMove       = false;
    for (int i = 0; i < 10; ++i)
    {
        world.tick(inputtest::frameWith(world.frame() + 1, inputtest::dirInput(0, InputDirection::Right)));
        if (role::isMoveState(world.ecs().get<RoleStateComponent>(entity).state))
            sawMove = true;
    }
    const Fixed afterX = world.ecs().get<TransformComponent>(entity).position.x;
    CAPTURE(startX);
    CAPTURE(afterX);
    CHECK(sawMove);
    REQUIRE(afterX > startX);

    world.tick(idleInput(world.frame() + 1));
    REQUIRE(tickUntilState(world, entity, RoleStateId::Idle, 30));
    CHECK(world.ecs().get<MotionStateComponent>(entity).motionName == std::string(role::motionName(RoleStateId::Idle)));
}

// 施法结束后不需再受击即可移动与再施法。
void requireControlRestored(World& world, Entity entity)
{
    REQUIRE(waitCastIdle(world, entity, 360));
    const auto& idleMotion = world.ecs().get<MotionStateComponent>(entity);
    CHECK(idleMotion.motionName == std::string(role::motionName(RoleStateId::Idle)));

    requireMovedRightThenIdle(world, entity);

    world.tick(tapKey(world.frame() + 1, InputKey::Attack));
    requireLiveSkillCast(world, entity);
    REQUIRE(waitCastIdle(world, entity, 360));
}

// 克隆续跑在同步输入步上保持 hash / RNG / frame 一致。
void requireMatchedWorld(const World& a, const World& b)
{
    CHECK(a.frame() == b.frame());
    CHECK(hashCanonical(a.ecs().singleton<RngState>()) == hashCanonical(b.ecs().singleton<RngState>()));
    CHECK(a.hash() == b.hash());
}
}  // namespace

TEST_CASE("wake recovery: wake-frame cast keeps skill motion and restores control")
{
    auto run = [](InputKey key, bool held) {
        World world    = makeWorld();
        const Entity h = hero(world);
        REQUIRE(h.value != 0);
        const auto& book       = world.ecs().get<SkillBookComponent>(h);
        const int32_t attackIx = attackSkillIndex(book);
        REQUIRE(attackIx != kNoSkill);
        REQUIRE_FALSE(book.hotbar.empty());
        REQUIRE(book.hotbar[0] != kNoSkill);

        driveKnockdownToWake(world, h);
        CHECK(skill::rules::queryCastAvailability(world, h, attackIx, CastSource::PlayerKey) ==
              skill::rules::CastAvailability::Ok);
        CHECK(skill::rules::queryCastAvailability(world, h, book.hotbar[0], CastSource::PlayerKey) ==
              skill::rules::CastAvailability::Ok);

        if (held)
            world.tick(holdKey(world.frame() + 1, key, true));
        else
            world.tick(tapKey(world.frame() + 1, key));

        requireLegalWakeCastTransition(world, h);
        requireLiveSkillCast(world, h);

        if (held)
        {
            for (int i = 0; i < 8; ++i)
            {
                world.tick(holdKey(world.frame() + 1, key, false));
                CHECK(world.ecs().get<MotionStateComponent>(h).motionName != std::string("stand"));
                CHECK(world.ecs().get<SkillCastComponent>(h).skill != kNoSkill);
            }
            world.tick(idleInput(world.frame() + 1));
        }

        requireControlRestored(world, h);
    };

    SUBCASE("pressed attack")
    {
        run(InputKey::Attack, false);
    }
    SUBCASE("pressed hotbar1")
    {
        run(InputKey::Hotbar1, false);
    }
    SUBCASE("held hotbar1")
    {
        run(InputKey::Hotbar1, true);
    }
    SUBCASE("held attack")
    {
        run(InputKey::Attack, true);
    }
}

TEST_CASE("wake recovery: idle death and ordinary recovery stay intact")
{
    SUBCASE("no cast on Wake returns Idle stand")
    {
        World world    = makeWorld();
        const Entity h = hero(world);
        REQUIRE(h.value != 0);
        driveKnockdownToWake(world, h);
        world.tick(idleInput(world.frame() + 1));
        CHECK(world.ecs().get<RoleStateComponent>(h).state == RoleStateId::Idle);
        CHECK(world.ecs().get<SkillCastComponent>(h).skill == kNoSkill);
        CHECK(world.ecs().get<ActionTimelineComponent>(h).clipId == 0);
        CHECK(world.ecs().get<MotionStateComponent>(h).motionName == std::string("stand"));
        requireMovedRightThenIdle(world, h);
    }

    SUBCASE("Wake deathRequested enters Death")
    {
        World world    = makeWorld();
        const Entity h = hero(world);
        REQUIRE(h.value != 0);
        driveKnockdownToWake(world, h);
        world.ecs().get<RoleStateComponent>(h).deathRequested = true;
        world.tick(idleInput(world.frame() + 1));
        CHECK(world.ecs().get<RoleStateComponent>(h).state == RoleStateId::Death);
        CHECK(world.ecs().get<SkillCastComponent>(h).skill == kNoSkill);
    }

    SUBCASE("ordinary knockdown recovery reaches Idle without a second hit")
    {
        World world    = makeWorld();
        const Entity h = hero(world);
        REQUIRE(h.value != 0);
        driveKnockdownToWake(world, h);
        REQUIRE(tickUntilState(world, h, RoleStateId::Idle, 5));
        CHECK(world.ecs().get<SkillCastComponent>(h).skill == kNoSkill);
        CHECK(world.ecs().get<MotionStateComponent>(h).motionName == std::string("stand"));
        requireMovedRightThenIdle(world, h);
        world.tick(tapKey(world.frame() + 1, InputKey::Attack));
        requireLiveSkillCast(world, h);
        REQUIRE(waitCastIdle(world, h, 360));
    }
}

TEST_CASE("wake recovery: snapshot clone of wake-frame cast continues to completion")
{
    World world    = makeWorld();
    const Entity h = hero(world);
    REQUIRE(h.value != 0);
    driveKnockdownToWake(world, h);
    world.tick(tapKey(world.frame() + 1, InputKey::Attack));
    requireLiveSkillCast(world, h);

    World cloned            = world.clone();
    const Entity clonedHero = hero(cloned);
    REQUIRE(clonedHero.value != 0);
    requireLiveSkillCast(cloned, clonedHero);
    requireMatchedWorld(world, cloned);

    bool liveIdle   = false;
    bool clonedIdle = false;
    for (int i = 0; i < 360; ++i)
    {
        liveIdle = world.ecs().get<SkillCastComponent>(h).skill == kNoSkill &&
                   world.ecs().get<RoleStateComponent>(h).state == RoleStateId::Idle;
        clonedIdle = cloned.ecs().get<SkillCastComponent>(clonedHero).skill == kNoSkill &&
                     cloned.ecs().get<RoleStateComponent>(clonedHero).state == RoleStateId::Idle;
        if (liveIdle && clonedIdle)
            break;
        REQUIRE(cloned.frame() == world.frame());
        const uint64_t next = world.frame() + 1;
        world.tick(idleInput(next));
        cloned.tick(idleInput(next));
        requireMatchedWorld(world, cloned);
    }
    REQUIRE(liveIdle);
    REQUIRE(clonedIdle);
    CHECK(world.ecs().get<MotionStateComponent>(h).motionName == std::string("stand"));
    CHECK(cloned.ecs().get<MotionStateComponent>(clonedHero).motionName == std::string("stand"));
    requireMatchedWorld(world, cloned);

    REQUIRE(cloned.frame() == world.frame());
    const uint64_t recastFrame = world.frame() + 1;
    world.tick(tapKey(recastFrame, InputKey::Attack));
    cloned.tick(tapKey(recastFrame, InputKey::Attack));
    requireLiveSkillCast(world, h);
    requireLiveSkillCast(cloned, clonedHero);
    requireMatchedWorld(world, cloned);
}
