#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/role/RoleSpawn.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/view/HudView.h"

#include <algorithm>
#include <cstring>

using namespace mugen;
using namespace mugen::sim;
using Room = mugen::sim::RoomState;

namespace
{
// 只加载真实资源；特殊规则组合在各用例作用域内覆盖现有配置行。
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

// 副本入口始终沿 Copy → Stage → Room 构造，不在运行时注入副本镜像。
WorldSetup copySetup(int32_t copyId = 101)
{
    loadAssets();
    const auto& config = conf::Config::instance();
    WorldSetup setup;
    setup.seed = 314159;
    setup.copyId = copyId;
    setup.roomId = config.get<conf::StageConfig>(config.get<conf::CopyConfig>(copyId).stageId).roomId;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.slot = 0;
    player.level = 1;
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    return setup;
}

// 所有用例通过真实引导入口装配世界。
World makeWorld(const WorldSetup& setup)
{
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

Entity hero(const World& world)
{
    return world.ecs().singleton<PlayerSlots>().entities.at(0);
}

const CopyRunState& run(const World& world)
{
    return world.ecs().singleton<CopyRunState>();
}

bool recorded(const World& world, mugen::RoomState state)
{
    const auto& states = world.ecs().singleton<Room>().recorded;
    return std::find(states.begin(), states.end(), state) != states.end();
}

// 完整世界帧保证 P12 物理传送、清队列与死亡事实均经过生产调用链。
void tick(World& world, int32_t count = 1)
{
    for (int32_t frame = 0; frame < count; ++frame)
        world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

void reachProcess(World& world)
{
    for (int32_t frame = 0; frame < 600 && world.ecs().singleton<Room>().state != mugen::RoomState::Process; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
}

// 死亡仍由生命规则、FSM、DeathSystem 产生；不直接注入死亡事实。
void kill(World& world, Entity entity)
{
    REQUIRE(world.ecs().alive(entity));
    health::rules::applyDelta(world, entity, -world.ecs().get<HealthComponent>(entity).hp, HpCause::Hit, hero(world), {});
    REQUIRE(world.ecs().get<HealthComponent>(entity).dead);
}

// 排除 Athena 等守护目标，只清理真正敌对的角色。
std::vector<Entity> enemies(const World& world)
{
    std::vector<Entity> result;
    const auto hostile = world.ecs().get<IdentityComponent>(hero(world)).hostileMask;
    world.ecs().each<IdentityComponent, HealthComponent>(
        [&](Entity entity, const IdentityComponent& identity, const HealthComponent&) {
            if (identity.kind == SpawnKind::Role && hasAny(hostile, identity.camp) &&
                !world.ecs().has<InactiveComponent>(entity) && !world.ecs().has<DespawningComponent>(entity))
                result.push_back(entity);
        });
    return result;
}

void killEnemies(World& world)
{
    const auto targets = enemies(world);
    REQUIRE_FALSE(targets.empty());
    for (const Entity entity : targets)
        kill(world, entity);
}

void finishVictory(World& world)
{
    for (int32_t frame = 0; frame < 900 && world.ecs().singleton<Room>().state != mugen::RoomState::End; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::End);
    REQUIRE(world.ecs().singleton<Room>().victory);
    REQUIRE_FALSE(world.ecs().singleton<Room>().failure);
}

void waitForRevive(World& world)
{
    for (int32_t frame = 0; frame < 360 && !world.ecs().singleton<Room>().reviving; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().reviving);
    REQUIRE_FALSE(world.ecs().singleton<Room>().failure);
}

void revive(World& world)
{
    FrameInput input{world.frame() + 1, {}, {}, {}};
    input.systemCommands.push_back(ReviveCommand{0});
    world.tick(input);
    REQUIRE_FALSE(world.ecs().singleton<Room>().reviving);
}

Entity portalTo(const World& world, int32_t roomId)
{
    Entity found;
    world.ecs().each<PortalStateComponent>([&](Entity entity, const PortalStateComponent& portal) {
        if (portal.roomId == roomId)
            found = entity;
    });
    REQUIRE(found.value != 0);
    return found;
}

// 触发门体积交叠，再等下一帧 P12 提交，保留完整的一帧延迟。
void transfer(World& world, int32_t target)
{
    const int32_t previous = world.ecs().singleton<Room>().roomId;
    const Entity portal = portalTo(world, target);
    REQUIRE(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
    const auto destination = world.ecs().get<PortalStateComponent>(portal).destination;
    const auto toward = world.ecs().get<PortalStateComponent>(portal).toward;
    world.ecs().get<TransformComponent>(hero(world)).position = world.ecs().get<TransformComponent>(portal).position;
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == previous);
    REQUIRE(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Transfer);
    REQUIRE(world.ecs().singleton<Room>().transferRoom == target);
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == target);
    CHECK(world.ecs().singleton<MapRegion>().enteredFrame == world.frame());
    CHECK(world.ecs().singleton<MapRegion>().mapKey == conf::Config::instance().get<conf::RoomConfig>(target).mapKey);
    const auto& transform = world.ecs().get<TransformComponent>(hero(world));
    CHECK(transform.position.x == destination.x);
    CHECK(transform.position.y == destination.y);
    CHECK(transform.position.z == destination.z);
    CHECK(transform.towardX == (toward < 0 ? -1 : 1));
}

Entity roleById(const World& world, int32_t id)
{
    Entity found;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.kind == SpawnKind::Role && identity.configId == id)
            found = entity;
    });
    REQUIRE(found.value != 0);
    return found;
}

// 完整帧末死亡队列已清空；此持久位只在实际宣布 DeathEvent 时置位。
bool deathAnnounced(const World& world, Entity entity)
{
    return world.ecs().get<RoleStateComponent>(entity).deathAnnounced;
}

void waitForDeathCompletion(World& world, Entity entity)
{
    for (int32_t frame = 0; frame < 360 && world.ecs().alive(entity) &&
                             !world.ecs().get<RoleStateComponent>(entity).deathCompleted; ++frame)
        tick(world);
    bool completedOrDespawned = !world.ecs().alive(entity);
    if (!completedOrDespawned)
        completedOrDespawned = world.ecs().get<RoleStateComponent>(entity).deathCompleted;
    REQUIRE(completedOrDespawned);
}

// 比较完整 RNG 字节，并只在值副本上探测下一抽样，避免污染世界。
void checkRng(const World& first, const World& second)
{
    auto a = first.ecs().singleton<RngState>().random;
    auto b = second.ecs().singleton<RngState>().random;
    ByteBuffer aBytes;
    ByteBuffer bBytes;
    BinaryWriter aWriter(aBytes);
    BinaryWriter bWriter(bBytes);
    aWriter.write(a);
    bWriter.write(b);
    aWriter.finish();
    bWriter.finish();
    REQUIRE(aBytes.len() == bBytes.len());
    CHECK(std::memcmp(aBytes.data(), bBytes.data(), aBytes.len()) == 0);
    CHECK(a.next() == b.next());
}
}  // namespace

TEST_CASE("CopyRunState: setup queries are pure and direct entry has no revive budget")
{
    World world = makeWorld(copySetup());
    const auto before = world.hash();
    for (int32_t query = 0; query < 4; ++query)
    {
        REQUIRE(room::rules::selectedCopy(world) != nullptr);
        CHECK(room::rules::selectedCopy(world)->id == 101);
        CHECK(room::rules::selectedStage(world)->id == conf::Config::instance().get<conf::CopyConfig>(101).stageId);
        CHECK(room::rules::maxRevives(world) == conf::Config::instance().get<conf::CopyConfig>(101).maxRevive);
        CHECK(room::rules::canRevive(world));
        CHECK(room::rules::monsterLevelBonus(world) == conf::Config::instance().get<conf::CopyConfig>(101).addLevel);
        CHECK_FALSE(room::rules::isRoomVisited(world, world.setup().roomId));
    }
    CHECK(world.hash() == before);
    auto directSetup = world.setup();
    directSetup.copyId = 0;
    World direct = makeWorld(directSetup);
    CHECK(room::rules::selectedCopy(direct) == nullptr);
    CHECK(room::rules::selectedStage(direct) == nullptr);
    CHECK(room::rules::maxRevives(direct) == 0);
    CHECK_FALSE(room::rules::canRevive(direct));
    CHECK(room::rules::monsterLevelBonus(direct) == 0);
    reachProcess(direct);
    kill(direct, hero(direct));
    waitForDeathCompletion(direct, hero(direct));
    tick(direct);
    CHECK(direct.ecs().singleton<Room>().failure);
    CHECK_FALSE(direct.ecs().singleton<Room>().reviving);
    CHECK(run(direct).usedRevives == 0);
}

TEST_CASE("CopyRunState: real copy101 P12 transfer preserves run counters and resets room facts")
{
    World world = makeWorld(copySetup());
    CHECK(run(world).elapsedSeconds == Fixed{});
    CHECK(run(world).visitedRooms.empty());
    reachProcess(world);
    REQUIRE(run(world).elapsedSeconds == kLogicDtSec);
    CHECK(run(world).visitedRooms == std::vector<int32_t>{2010101});
    tick(world, 11);
    CHECK(run(world).elapsedSeconds == kLogicDtSec * Fixed::fromInt(12));
    kill(world, hero(world));
    waitForRevive(world);
    const auto waiting = run(world).elapsedSeconds;
    tick(world, 15);
    CHECK(run(world).elapsedSeconds == waiting);
    revive(world);
    CHECK(run(world).usedRevives == 1);
    CHECK(run(world).elapsedSeconds == waiting + kLogicDtSec);
    tick(world);
    killEnemies(world);
    finishVictory(world);
    auto& room = world.ecs().singleton<Room>();
    room.wave = 7;
    room.waveReady = true;
    room.waveTimerMs = "5000"_fx;
    room.ko = true;
    room.pendingKo = true;
    room.haveBoss = true;
    room.roleDeaths.push_back(hero(world));
    room.warning.resourceId = 99;
    const Fixed firstRoom = run(world).elapsedSeconds;
    const auto oldFrame = world.frame();
    transfer(world, 2010102);
    CHECK(world.frame() == oldFrame + 2);
    CHECK(run(world).elapsedSeconds == firstRoom + kLogicDtSec * Fixed::fromInt(2));
    CHECK(run(world).usedRevives == 1);
    CHECK(run(world).visitedRooms == std::vector<int32_t>{2010101});
    CHECK(room.state == mugen::RoomState::Check);
    CHECK(room.recorded == std::vector<mugen::RoomState>{mugen::RoomState::Init});
    CHECK(room.wave == 0);
    CHECK_FALSE(room.waveReady);
    CHECK(room.waveTimerMs == Fixed{});
    CHECK_FALSE(room.ko);
    CHECK_FALSE(room.pendingKo);
    CHECK_FALSE(room.reviving);
    CHECK_FALSE(room.victory);
    CHECK_FALSE(room.failure);
    CHECK_FALSE(room.returnToTown);
    CHECK(room.roleDeaths.empty());
    CHECK(room.warning.resourceId == 0);
    CHECK(room.transferRoom == 0);
    CHECK(room.transferPosition.x == Fixed{});
    CHECK(room.transferPosition.y == Fixed{});
    CHECK(room.transferPosition.z == Fixed{});
    CHECK(room.transferToward == 1);
    CHECK(room.transferKeyCost == 0);
    CHECK(room.gameSeconds == Fixed{});
    const Fixed atEntry = run(world).elapsedSeconds;
    reachProcess(world);
    CHECK(run(world).elapsedSeconds == atEntry + kLogicDtSec);
    tick(world, 13);
    CHECK(run(world).elapsedSeconds == firstRoom + kLogicDtSec * Fixed::fromInt(16));
    CHECK(run(world).visitedRooms == std::vector<int32_t>{2010101, 2010102});
    const auto publicRoom = view::readBattleRoom(world, hero(world));
    CHECK(publicRoom.copyId == world.setup().copyId);
    CHECK(publicRoom.stageId == room::rules::selectedStage(world)->id);
    CHECK(publicRoom.usedRevives == 1);
    CHECK(publicRoom.maxRevives == room::rules::maxRevives(world));
    CHECK(publicRoom.gameSeconds == run(world).elapsedSeconds);

    // 第二次 init 复用同一个 World；默认单例必须独立重建。
    const auto setup = world.setup();
    REQUIRE(world.init(setup));
    CHECK(run(world).elapsedSeconds == Fixed{});
    CHECK(run(world).usedRevives == 0);
    CHECK(run(world).visitedRooms.empty());
    CHECK(run(world).portalKeys == 0);
    CHECK(run(world).releasedPlacements.empty());
    CHECK_FALSE(world.ecs().singleton<Room>().enabled);
}

TEST_CASE("CopyRunState: clone and snapshot continue a revived midrun through physical P12 with identical RNG")
{
    World world = makeWorld(copySetup());
    reachProcess(world);
    kill(world, hero(world));
    waitForRevive(world);
    revive(world);
    tick(world);
    killEnemies(world);
    finishVictory(world);
    REQUIRE(run(world).elapsedSeconds > Fixed{});
    REQUIRE(run(world).usedRevives == 1);
    World cloned = world.clone();
    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    CHECK(cloned.hash() == world.hash());
    CHECK(restored.hash() == world.hash());
    checkRng(world, cloned);
    checkRng(world, restored);
    for (World* branch : {&world, &cloned, &restored})
        transfer(*branch, 2010102);
    for (int32_t frame = 0; frame < 24; ++frame)
    {
        CHECK(cloned.hash() == world.hash());
        CHECK(restored.hash() == world.hash());
        checkRng(world, restored);
        tick(world);
        tick(cloned);
        tick(restored);
    }
    CHECK(run(restored).usedRevives == 1);
    CHECK(run(restored).visitedRooms == std::vector<int32_t>{2010101, 2010102});
    CHECK(restored.hash() == world.hash());
    CHECK(cloned.hash() == world.hash());
}

TEST_CASE("CopyRunState: Process visit suppresses ordinary monsters on a real portal revisit")
{
    loadAssets();
    auto& config = conf::Config::instance();
    test::ScopedConfigOverride returnRoom(config.get<conf::RoomConfig>(2010102));
    // Copy101 的终点没有回程门；只补一扇配置门以驱动相同 P12 路径。
    const auto& forward = config.get<conf::RoomConfig>(2010101);
    returnRoom.value().portalIds = forward.portalIds;
    returnRoom.value().portalPosX = forward.portalPosX;
    returnRoom.value().portalPosZ = forward.portalPosZ;
    returnRoom.value().portalDestType = {PortalTransferType::Room};
    returnRoom.value().portalDestRoomIds = {{2010101}};
    returnRoom.value().portalDestPosX = {{300}};
    returnRoom.value().portalDestPosZ = {{130}};
    returnRoom.value().portalDestVectorX = {{1}};
    World world = makeWorld(copySetup());
    CHECK_FALSE(room::rules::isRoomVisited(world, 2010101));
    reachProcess(world);
    CHECK(room::rules::isRoomVisited(world, 2010101));
    CHECK_FALSE(world.ecs().singleton<Room>().victory);
    killEnemies(world);
    finishVictory(world);
    transfer(world, 2010102);
    reachProcess(world);
    killEnemies(world);
    finishVictory(world);
    transfer(world, 2010101);
    CHECK(enemies(world).empty());
    CHECK(run(world).visitedRooms == std::vector<int32_t>{2010101, 2010102});
    finishVictory(world);
    CHECK(run(world).visitedRooms == std::vector<int32_t>{2010101, 2010102});
}

TEST_CASE("CopyRunState: last enemy death during revive waiting cannot pass or advance the clock")
{
    World world = makeWorld(copySetup());
    reachProcess(world);
    kill(world, hero(world));
    waitForRevive(world);
    const auto waiting = run(world).elapsedSeconds;
    killEnemies(world);
    tick(world, 300);
    CHECK(enemies(world).empty());
    CHECK(run(world).elapsedSeconds == waiting);
    CHECK(world.ecs().singleton<Room>().reviving);
    CHECK_FALSE(recorded(world, mugen::RoomState::FightVictory));
    CHECK_FALSE(recorded(world, mugen::RoomState::FightFailure));
    revive(world);
    finishVictory(world);
    CHECK(run(world).usedRevives == 1);
}

TEST_CASE("CopyRunState: real defense wave countdown and ready spawn both pause while reviving")
{
    bool ready = false;
    SUBCASE("countdown") {}
    SUBCASE("ready wave") { ready = true; }
    World world = makeWorld(copySetup(305));
    REQUIRE(world.ecs().singleton<Room>().roomId == 2021301);
    reachProcess(world);
    auto& room = world.ecs().singleton<Room>();
    REQUIRE(room.waveTimerMs > Fixed{});
    if (ready)
    {
        // 死亡演出期间倒计时仍推进；用克隆测出这段时长，
        // 让真实首波在进入复活等待前一帧就绪，避免提前刷出。
        World dying = world.clone();
        kill(dying, hero(dying));
        waitForRevive(dying);
        const auto dyingCountdown = room.waveTimerMs - dying.ecs().singleton<Room>().waveTimerMs;
        REQUIRE(dyingCountdown > Fixed{});
        for (int32_t frame = 0; frame < 120 && room.waveTimerMs > dyingCountdown; ++frame)
            tick(world);
    }
    else
        tick(world, 8);
    kill(world, hero(world));
    waitForRevive(world);
    REQUIRE(room.waveReady == ready);
    REQUIRE(room.wave == 0);
    // 暂停约束从真实复活等待开始，不覆盖此前的死亡演出。
    const auto remaining = room.waveTimerMs;
    if (!ready)
        REQUIRE(remaining > Fixed{});
    const auto waiting = run(world).elapsedSeconds;
    tick(world, 100);
    CHECK(room.waveTimerMs == remaining);
    CHECK(room.waveReady == ready);
    CHECK(room.wave == 0);
    CHECK(run(world).elapsedSeconds == waiting);
    CHECK_FALSE(recorded(world, mugen::RoomState::FightVictory));
    revive(world);
    if (ready)
        CHECK(room.wave == 1);
    else
        CHECK(room.waveTimerMs < remaining);
    CHECK(run(world).elapsedSeconds == waiting + kLogicDtSec);
}

TEST_CASE("CopyRunState: KO detection pauses for revive and its eventual trigger frame counts time")
{
    loadAssets();
    test::ScopedConfigOverride roomOverride(conf::Config::instance().get<conf::RoomConfig>(2010101));
    // 把已有怪物与 Boss 放在同一配置房间，保留一只杂兵阻止提前清场。
    roomOverride.value().roomType = EnumRoomType::StageBoss;
    roomOverride.value().monsterIds = {61300, 21881};
    World world = makeWorld(copySetup());
    reachProcess(world);
    kill(world, hero(world));
    waitForRevive(world);
    const auto waiting = run(world).elapsedSeconds;
    kill(world, roleById(world, 61300));
    tick(world, 180);
    auto& room = world.ecs().singleton<Room>();
    CHECK_FALSE(room.pendingKo);
    CHECK_FALSE(room.ko);
    CHECK_FALSE(world.ecs().singleton<SlowMotion>().ko.active);
    CHECK(run(world).elapsedSeconds == waiting);
    CHECK_FALSE(recorded(world, mugen::RoomState::FightVictory));
    revive(world);
    REQUIRE(room.pendingKo);
    REQUIRE_FALSE(room.ko);
    const auto beforeKo = run(world).elapsedSeconds;
    tick(world);
    CHECK(room.ko);
    CHECK_FALSE(room.pendingKo);
    CHECK(world.ecs().singleton<SlowMotion>().ko.active);
    CHECK(run(world).elapsedSeconds == beforeKo + world.ecs().singleton<WorldClock>().dtSec);
}

TEST_CASE("CopyRunState: Normal clock continues after victory while a non-Normal clock stops")
{
    EnumRoomType type = EnumRoomType::Normal;
    SUBCASE("Normal") {}
    SUBCASE("StageBoss") { type = EnumRoomType::StageBoss; }
    SUBCASE("FinalBoss") { type = EnumRoomType::FinalBoss; }
    loadAssets();
    test::ScopedConfigOverride roomOverride(conf::Config::instance().get<conf::RoomConfig>(2010101));
    // 只改变房间类型，沿相同清怪、胜利与状态队列排除 KO 曲线差异。
    roomOverride.value().roomType = type;
    World world = makeWorld(copySetup());
    reachProcess(world);
    killEnemies(world);
    finishVictory(world);
    const auto atVictory = run(world).elapsedSeconds;
    tick(world, 12);
    const auto expected = type == EnumRoomType::Normal ? atVictory + kLogicDtSec * Fixed::fromInt(12) : atVictory;
    CHECK(run(world).elapsedSeconds == expected);
    CHECK(world.ecs().singleton<Room>().gameSeconds == Fixed{});
}

TEST_CASE("CopyRunState: Survive compares the global clock after physical transfer with enemies still alive")
{
    loadAssets();
    test::ScopedConfigOverride destination(conf::Config::instance().get<conf::RoomConfig>(2010102));
    // 现有两房间路径终点为 Clear；仅替换规则以验证第二房的全局生存门槛。
    destination.value().battleRuleType = static_cast<int32_t>(EnumBattleRule::Survive);
    destination.value().battleRuleParam = {1};
    World world = makeWorld(copySetup());
    reachProcess(world);
    tick(world, 35);
    killEnemies(world);
    finishVictory(world);
    transfer(world, 2010102);
    REQUIRE(run(world).elapsedSeconds > "1"_fx);
    for (int32_t frame = 0; frame < 30 && !recorded(world, mugen::RoomState::FightVictory); ++frame)
        tick(world);
    CHECK(room::rules::isRoomVisited(world, 2010102));
    CHECK(recorded(world, mugen::RoomState::FightVictory));
    CHECK_FALSE(enemies(world).empty());
    CHECK_FALSE(recorded(world, mugen::RoomState::FightFailure));
}

TEST_CASE("CopyRunState: global Clear timeout precedes Process and wipeout gates after P12")
{
    bool emptyDestination = false;
    SUBCASE("living enemies") {}
    SUBCASE("empty room cannot win") { emptyDestination = true; }
    loadAssets();
    auto& config = conf::Config::instance();
    test::ScopedConfigOverride stage(config.get<conf::StageConfig>(config.get<conf::CopyConfig>(101).stageId));
    test::ScopedConfigOverride origin(config.get<conf::RoomConfig>(2010101));
    test::ScopedConfigOverride destination(config.get<conf::RoomConfig>(2010102));
    stage.value().openTime = 1;
    origin.value().battleRuleType = static_cast<int32_t>(EnumBattleRule::None);
    if (emptyDestination)
        destination.value().monsterIds.clear();
    World world = makeWorld(copySetup());
    reachProcess(world);
    tick(world, 35);
    killEnemies(world);
    finishVictory(world);
    transfer(world, 2010102);
    REQUIRE(run(world).elapsedSeconds > "1"_fx);
    REQUIRE_FALSE(recorded(world, mugen::RoomState::Process));
    tick(world);
    CHECK(recorded(world, mugen::RoomState::FightFailure));
    CHECK_FALSE(recorded(world, mugen::RoomState::Process));
    CHECK_FALSE(recorded(world, mugen::RoomState::FightVictory));
    tick(world, 3);
    CHECK(world.ecs().singleton<Room>().failure);
    CHECK_FALSE(world.ecs().singleton<Room>().victory);
}

TEST_CASE("CopyRunState: lingering in a victorious Normal Clear room can fail the run")
{
    loadAssets();
    const auto& config = conf::Config::instance();
    test::ScopedConfigOverride stage(config.get<conf::StageConfig>(config.get<conf::CopyConfig>(101).stageId));
    stage.value().openTime = 8;
    World world = makeWorld(copySetup());
    reachProcess(world);
    killEnemies(world);
    finishVictory(world);
    REQUIRE(run(world).elapsedSeconds < "8"_fx);
    for (int32_t frame = 0; frame < 400 && !world.ecs().singleton<Room>().failure; ++frame)
        tick(world);
    CHECK(run(world).elapsedSeconds > "8"_fx);
    CHECK(world.ecs().singleton<Room>().victory);
    CHECK(world.ecs().singleton<Room>().failure);
    CHECK(view::readBattleRoom(world, hero(world)).failure);
    CHECK(recorded(world, mugen::RoomState::FightFailure));
}

TEST_CASE("CopyRunState: completed Athena5004 death fails copy305 at the Process phase gate")
{
    bool beforeProcess = false;
    SUBCASE("Process") {}
    SUBCASE("death begins during the room-entry queue") { beforeProcess = true; }
    World world = makeWorld(copySetup(305));
    REQUIRE(world.ecs().singleton<Room>().roomId == 2021301);
    if (!beforeProcess)
        reachProcess(world);
    const Entity athena = roleById(world, 5004);
    REQUIRE(world.ecs().get<IdentityComponent>(athena).roleType == EntityRoleType::kAthena);
    const auto counter = world.ecs().singleton<Room>().waveTimerMs;
    kill(world, athena);
    REQUIRE_FALSE(deathAnnounced(world, athena));
    REQUIRE_FALSE(recorded(world, mugen::RoomState::FightFailure));
    tick(world);
    CHECK(deathAnnounced(world, athena));
    CHECK_FALSE(recorded(world, mugen::RoomState::FightFailure));
    CHECK_FALSE(recorded(world, mugen::RoomState::FightVictory));
    if (!beforeProcess)
    {
        REQUIRE(counter > Fixed{});
        CHECK(world.ecs().singleton<Room>().waveTimerMs < counter);
    }
    else
        CHECK(world.ecs().singleton<Room>().state < mugen::RoomState::Process);
    waitForDeathCompletion(world, athena);
    CHECK(recorded(world, mugen::RoomState::FightFailure));
    tick(world, 3);
    CHECK(world.ecs().singleton<Room>().failure);
}

TEST_CASE("CopyRunState: an unrelated real wave death does not fail defense while Athena lives")
{
    World world = makeWorld(copySetup(305));
    reachProcess(world);
    for (int32_t frame = 0; frame < 120 && world.ecs().singleton<Room>().wave == 0; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().wave == 1);
    const auto targets = enemies(world);
    REQUIRE_FALSE(targets.empty());
    kill(world, targets.front());
    REQUIRE_FALSE(deathAnnounced(world, targets.front()));
    REQUIRE_FALSE(recorded(world, mugen::RoomState::FightFailure));
    tick(world);
    CHECK(deathAnnounced(world, targets.front()));
    waitForDeathCompletion(world, targets.front());
    CHECK_FALSE(world.ecs().get<HealthComponent>(roleById(world, 5004)).dead);
    CHECK_FALSE(recorded(world, mugen::RoomState::FightFailure));
}

TEST_CASE("CopyRunState: only a living active allied objective prevents defense failure")
{
    EntityCamp camp = EntityCamp::Our;
    bool objective = true;
    bool inactive = false;
    bool despawning = false;
    bool dying = false;
    bool deathState = false;
    SUBCASE("living Our Athena") {}
    SUBCASE("living OurFriend Athena") { camp = EntityCamp::OurFriend; }
    SUBCASE("enemy Athena") { camp = EntityCamp::Enemy; }
    SUBCASE("nonobjective ally") { objective = false; }
    SUBCASE("inactive Athena") { inactive = true; }
    SUBCASE("despawning Athena") { despawning = true; }
    SUBCASE("dying Athena") { dying = true; }
    SUBCASE("Death state with remaining HP") { deathState = true; }
    World world = makeWorld(copySetup(305));
    reachProcess(world);
    const Entity original = roleById(world, 5004);
    const auto position = world.ecs().get<TransformComponent>(original).position;
    RoleSpawnParams params;
    params.roleId = objective ? 5004 : 21881;
    params.level = objective ? 0 : 14;
    params.camp = static_cast<int32_t>(camp);
    params.position = position;
    role::rules::spawnRole(world, params);
    tick(world);
    Entity replacement;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (entity != original && identity.configId == params.roleId)
            replacement = entity;
    });
    REQUIRE(replacement.value != 0);
    if (inactive)
        world.ecs().add(replacement, InactiveComponent{});
    if (despawning)
        world.ecs().add(replacement, DespawningComponent{});
    if (dying)
        kill(world, replacement);
    if (deathState)
        world.ecs().get<RoleStateComponent>(replacement).state = RoleStateId::Death;
    kill(world, original);
    REQUIRE_FALSE(deathAnnounced(world, original));
    REQUIRE_FALSE(recorded(world, mugen::RoomState::FightFailure));
    tick(world);
    CHECK(deathAnnounced(world, original));
    waitForDeathCompletion(world, original);
    const bool survives = objective && (camp == EntityCamp::Our || camp == EntityCamp::OurFriend) &&
                          !inactive && !despawning && !dying && !deathState;
    CHECK(recorded(world, mugen::RoomState::FightFailure) == !survives);
}

TEST_CASE("CopyRunState: defense with no authored Athena still checks the first real death")
{
    loadAssets();
    test::ScopedConfigOverride roomOverride(conf::Config::instance().get<conf::RoomConfig>(2021301));
    roomOverride.value().monsterIds = {21881};
    World world = makeWorld(copySetup(305));
    reachProcess(world);
    const auto targets = enemies(world);
    REQUIRE(targets.size() == 1);
    kill(world, targets.front());
    REQUIRE_FALSE(deathAnnounced(world, targets.front()));
    REQUIRE_FALSE(recorded(world, mugen::RoomState::FightFailure));
    tick(world);
    CHECK(deathAnnounced(world, targets.front()));
    waitForDeathCompletion(world, targets.front());
    CHECK(recorded(world, mugen::RoomState::FightFailure));
}

TEST_CASE("CopyRunState: ordinary PvP preserves the round clock and timeout or KO result")
{
    bool ko = false;
    SUBCASE("timeout draw") {}
    SUBCASE("KO") { ko = true; }
    auto setup = copySetup();
    setup.copyId = 0;
    setup.roomId = 30002;
    setup.pvp = true;
    setup.pvpTimeLimit = "1"_fx;
    auto opponent = setup.players.front();
    opponent.slot = 1;
    opponent.camp = static_cast<int32_t>(EntityCamp::Enemy);
    setup.players.push_back(opponent);
    World world = makeWorld(setup);
    reachProcess(world);
    CHECK(room::rules::maxRevives(world) == 0);
    CHECK_FALSE(room::rules::canRevive(world));
    CHECK(run(world).elapsedSeconds == Fixed{});
    CHECK(run(world).visitedRooms.empty());
    auto& room = world.ecs().singleton<Room>();
    const auto roundStart = room.gameSeconds;
    tick(world, 3);
    CHECK(room.gameSeconds == roundStart + kLogicDtSec * Fixed::fromInt(3));
    CHECK(view::readBattleRoom(world, hero(world)).gameSeconds == room.gameSeconds);
    if (ko)
    {
        const Entity target = world.ecs().singleton<PlayerSlots>().entities.at(1);
        // 竞技场出生 Buff 40010 将生命锁在 10%；先验证拦截，再仅撤掉它以隔离真实死亡边界。
        constexpr int32_t kArenaHpLockBuff = 40010;
        REQUIRE(std::find(room.config.actorBuffIds.begin(), room.config.actorBuffIds.end(), kArenaHpLockBuff) !=
                room.config.actorBuffIds.end());
        REQUIRE(buff::rules::hasBuff(world, target, kArenaHpLockBuff));
        REQUIRE(world.ecs().get<HealthComponent>(target).beHitEnabled);
        REQUIRE(world.ecs().get<HealthComponent>(target).shield == Fixed{});
        const Fixed floor = world.ecs().get<StatsComponent>(target).finalStat(conf::battle::BuffStat::HpLock);
        REQUIRE(floor > Fixed{});
        health::rules::applyDelta(world, target, -world.ecs().get<HealthComponent>(target).hp, HpCause::Hit, hero(world), {});
        CHECK(world.ecs().get<HealthComponent>(target).hp == floor);
        CHECK_FALSE(world.ecs().get<HealthComponent>(target).dead);
        CHECK_FALSE(room.ko);
        buff::rules::remove(world, target, kArenaHpLockBuff);
        REQUIRE_FALSE(buff::rules::hasBuff(world, target, kArenaHpLockBuff));
        REQUIRE(world.ecs().get<StatsComponent>(target).finalStat(conf::battle::BuffStat::HpLock) == Fixed{});
        CHECK(world.ecs().get<HealthComponent>(target).hp == floor);
        kill(world, target);
        REQUIRE_FALSE(deathAnnounced(world, target));
    }
    bool sawOutcome = false;
    for (int32_t frame = 0; frame < 200 && !sawOutcome; ++frame)
    {
        tick(world);
        if (ko)
            CHECK(deathAnnounced(world, world.ecs().singleton<PlayerSlots>().entities.at(1)));
        for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
            if (const auto* outcome = std::get_if<PvpRoundEnd>(&event.payload))
            {
                sawOutcome = true;
                CHECK(outcome->reason == (ko ? PvpRoundEndReason::Ko : PvpRoundEndReason::Timeout));
                CHECK(outcome->winnerCamp == (ko ? static_cast<int32_t>(EntityCamp::Our) : 0));
            }
    }
    CHECK(sawOutcome);
    CHECK(run(world).elapsedSeconds == Fixed{});
    CHECK(run(world).usedRevives == 0);
    CHECK(run(world).visitedRooms.empty());
    CHECK_FALSE(room.reviving);
}
