#include "doctest.h"
#include "../support/AdmittedTransfer.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/BossWarningDef.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/replay/Replay.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/view/WorldView.h"

#include <algorithm>
#include <array>
#include <cstring>

using namespace mugen;
using namespace mugen::sim;
using Room = mugen::sim::RoomState;

namespace
{
// 复用房间测试的真实内容挂载与动作加载入口。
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

// 固定 id 只选择已有的房间夹具，不参与警告规则。
const conf::RoomConfig& initialRoom()
{
    loadAssets();
    return conf::Config::instance().get<conf::RoomConfig>(2010101);
}

// 按类型与资源引用选择首领骨骼，不从配置编号推断关系。
int32_t bossSpineId()
{
    const auto& config = conf::Config::instance();
    const auto& roles = config.table<conf::battle::RoleDef>();
    const auto found = std::find_if(roles.begin(), roles.end(), [&](const auto& role) {
        return static_cast<EntityRoleType>(role.roleType) == EntityRoleType::kBoss &&
               role.resSpineId > 0 && config.find<conf::ResSpineConfig>(role.resSpineId);
    });
    REQUIRE(found != roles.end());
    return found->resSpineId;
}

// 仅覆盖内存配置；提前断言退出也恢复房间标志和离线编译绑定。
class WarningFixture
{
public:
    // 时长为零时保留生产绑定，其余值只缩短本用例的等待。
    WarningFixture(bool ordinary = false, bool boss = true, int32_t durationFrames = 0)
        : m_room(initialRoom()),
          m_binding(conf::Config::instance().get<conf::battle::BossWarningDef>(conf::battle::kBossWarningId))
    {
        m_room.value().isWarning = {ordinary ? 1 : 0, boss ? bossSpineId() : 0};
        if (durationFrames > 0)
            m_binding.value().durationFrames = durationFrames;
    }

    // 正式引导入口创建带槽位玩家，怪物 AI 关闭以隔离房间时序。
    World makeWorld()
    {
        WorldSetup setup;
        setup.seed = 31;
        setup.mode = WorldMode::Battle;
        setup.roomId = m_room.value().id;
        setup.aiEnabled = false;
        auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
        player.level = 1;
        player.camp = static_cast<int32_t>(EntityCamp::Our);
        player.slot = 0;
        setup.players.push_back(player);
        World world;
        REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
        return world;
    }

    conf::RoomConfig& room() { return m_room.value(); }
    conf::battle::BossWarningDef& binding() { return m_binding.value(); }

private:
    // 本用例借用的真实房间行。
    test::ScopedConfigOverride<conf::RoomConfig> m_room;
    // 本用例借用的离线警告绑定。
    test::ScopedConfigOverride<conf::battle::BossWarningDef> m_binding;
};

// P12 清除原始事件队列，跨帧计数使用 P11 留下的表现事实。
struct RoomFacts
{
    // 普通警告的累计发出次数。
    int32_t ordinaryWarnings = 0;
    // 首领警告的累计发出次数。
    int32_t bossWarnings = 0;
    // ReadySpine 的累计进入次数。
    int32_t readySpineEntries = 0;
    // Tip 的累计进入次数。
    int32_t tipEntries = 0;
};

// 每次执行完整 World 调度，并保存本次调用观察到的房间事实。
void tick(World& world, RoomFacts& facts)
{
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
    for (const auto& event : view::worldEvents(world))
    {
        if (const auto* warning = std::get_if<RoomWarning>(&event.payload))
        {
            if (warning->boss)
            {
                ++facts.bossWarnings;
                CHECK(warning->id == view::readBossWarning(world).bossSpineId);
            }
            else
            {
                ++facts.ordinaryWarnings;
                CHECK(warning->id == 1);
            }
        }
        if (const auto* changed = std::get_if<RoomStateChanged>(&event.payload))
        {
            facts.readySpineEntries += changed->state == static_cast<int32_t>(mugen::RoomState::ReadySpine);
            facts.tipEntries += changed->state == static_cast<int32_t>(mugen::RoomState::Tip);
        }
    }
}

// 从正常 Init 队列推进到真实 ReadySpine 入口，并验证 P10 之前角色已推进。
BossWarningView enterReadySpine(World& world, RoomFacts& facts)
{
    const Entity hero = view::playerEntity(world, 0);
    REQUIRE(world.ecs().alive(hero));
    for (int32_t attempt = 0; attempt < 16; ++attempt)
    {
        const Fixed before = world.ecs().get<RoleStateComponent>(hero).stateMs;
        tick(world, facts);
        if (facts.readySpineEntries != 0)
        {
            CHECK(facts.readySpineEntries == 1);
            CHECK(world.ecs().get<RoleStateComponent>(hero).state == RoleStateId::Idle);
            CHECK(world.ecs().get<RoleStateComponent>(hero).stateMs == before + view::worldDtMs(world));
            return view::readBossWarning(world);
        }
    }
    FAIL("ReadySpine was not entered through World ticks");
    return {};
}

// 规范快照字节用于发现只读查询引入的缓存或隐式计时写入。
void checkSameBytes(ByteBuffer& actual, ByteBuffer& expected)
{
    REQUIRE(actual.len() == expected.len());
    CHECK(std::memcmp(actual.data(), expected.data(), expected.len()) == 0);
}

// 清除必须移除整条发生绑定，而不只是解除角色阻塞。
void checkWarningCleared(const World& world)
{
    const auto& warning = world.ecs().singleton<Room>().warning;
    CHECK(warning.phase == BossWarningPhase::Inactive);
    const auto current = view::readBossWarning(world);
    CHECK_FALSE(current.present);
    CHECK_FALSE(current.blocking);
    CHECK(current.startFrame == 0);
    CHECK(current.durationFrames == 0);
    CHECK(current.elapsedFrames == 0);
    CHECK(current.resourceId == 0);
    CHECK(current.animation.empty());
    CHECK(current.bossSpineId == 0);
    CHECK_FALSE(room::rules::bossWarningBlocking(world));
}
}  // namespace

TEST_CASE("boss warning state: ordinary warning never blocks roles or waits for completion")
{
    WarningFixture fixture(true, false);
    World world = fixture.makeWorld();
    RoomFacts facts;
    checkWarningCleared(world);
    const auto entered = enterReadySpine(world, facts);
    CHECK_FALSE(entered.present);
    CHECK(facts.ordinaryWarnings == 1);
    CHECK(facts.bossWarnings == 0);
    const Entity hero = view::playerEntity(world, 0);
    const auto& roomState = world.ecs().singleton<Room>();
    REQUIRE(roomState.pending == std::vector{mugen::RoomState::Tip});
    CHECK(roomState.waitMs == Fixed::fromInt(30));
    for (int32_t frame = 0; frame < 8; ++frame)
    {
        const Fixed before = world.ecs().get<RoleStateComponent>(hero).stateMs;
        CHECK_FALSE(room::rules::roleUpdatesBlocked(world, hero));
        tick(world, facts);
        CHECK(world.ecs().get<RoleStateComponent>(hero).stateMs == before + view::worldDtMs(world));
        checkWarningCleared(world);
    }
    CHECK(facts.tipEntries == 1);
    CHECK(roomState.state == mugen::RoomState::Process);
    CHECK(facts.ordinaryWarnings == 1);
}

TEST_CASE("boss warning state: boss only and combined flags emit each warning once and retain the occurrence")
{
    bool ordinary = false;
    SUBCASE("boss only") {}
    SUBCASE("ordinary and boss") { ordinary = true; }
    WarningFixture fixture(ordinary);
    const auto binding = fixture.binding();
    REQUIRE(binding.durationFrames > 0);
    World world = fixture.makeWorld();
    RoomFacts facts;
    const auto entered = enterReadySpine(world, facts);
    CHECK(entered.present);
    CHECK_FALSE(entered.blocking);
    CHECK(entered.roomId == fixture.room().id);
    CHECK(entered.startFrame == world.frame());
    CHECK(entered.durationFrames == static_cast<uint64_t>(binding.durationFrames));
    CHECK(entered.elapsedFrames == 0);
    CHECK(entered.resourceId == binding.resourceId);
    CHECK(entered.animation == binding.animation);
    CHECK(entered.bossSpineId == fixture.room().isWarning.at(1));
    CHECK(world.ecs().singleton<Room>().state == mugen::RoomState::ReadySpine);
    CHECK(world.ecs().singleton<Room>().pending.empty());
    for (uint64_t elapsed = 1; elapsed <= entered.durationFrames + 8; ++elapsed)
    {
        tick(world, facts);
        auto expected = entered;
        expected.blocking = elapsed < entered.durationFrames;
        expected.elapsedFrames = elapsed;
        CHECK(view::readBossWarning(world) == expected);
    }
    CHECK(world.ecs().singleton<Room>().warning.phase == BossWarningPhase::Inactive);
    CHECK(facts.ordinaryWarnings == (ordinary ? 1 : 0));
    CHECK(facts.bossWarnings == 1);
    CHECK(facts.readySpineEntries == 1);
    CHECK(facts.tipEntries == 1);
}

TEST_CASE("boss warning state: P10 entry and expiry bracket exactly the autonomous blocked role passes")
{
    WarningFixture fixture(false, true, 4);
    World world = fixture.makeWorld();
    RoomFacts facts;
    const auto entered = enterReadySpine(world, facts);
    const Entity hero = view::playerEntity(world, 0);
    const Fixed roleAtEntry = world.ecs().get<RoleStateComponent>(hero).stateMs;
    CHECK_FALSE(room::rules::bossWarningBlocking(world));
    CHECK_FALSE(room::rules::roleUpdatesBlocked(world, hero));
    for (uint64_t elapsed = 1; elapsed <= entered.durationFrames; ++elapsed)
    {
        tick(world, facts);
        CHECK(world.frame() == entered.startFrame + elapsed);
        CHECK(world.ecs().get<RoleStateComponent>(hero).stateMs == roleAtEntry);
        CHECK_FALSE(world.ecs().singleton<Room>().paused);
        CHECK_FALSE(world.ecs().get<PauseComponent>(hero).paused);
        CHECK(facts.tipEntries == 0);
        const auto& roomState = world.ecs().singleton<Room>();
        if (elapsed < entered.durationFrames)
        {
            CHECK(roomState.warning.phase == BossWarningPhase::BossBlocking);
            CHECK(room::rules::bossWarningBlocking(world));
            CHECK(room::rules::roleUpdatesBlocked(world, hero));
            CHECK(roomState.pending.empty());
        }
        else
        {
            CHECK(roomState.warning.phase == BossWarningPhase::Inactive);
            CHECK_FALSE(room::rules::bossWarningBlocking(world));
            CHECK_FALSE(room::rules::roleUpdatesBlocked(world, hero));
            CHECK(roomState.state == mugen::RoomState::Check);
            REQUIRE(roomState.pending == std::vector{mugen::RoomState::Tip});
            CHECK(roomState.waitMs == Fixed::fromInt(30));
            CHECK(std::count(roomState.recorded.begin(), roomState.recorded.end(), mugen::RoomState::Tip) == 1);
        }
    }
    tick(world, facts);
    CHECK(world.frame() == entered.startFrame + entered.durationFrames + 1);
    CHECK(world.ecs().get<RoleStateComponent>(hero).stateMs == roleAtEntry + view::worldDtMs(world));
    CHECK(view::readBossWarning(world).elapsedFrames == entered.durationFrames + 1);
    CHECK(facts.tipEntries == 1);
    CHECK(facts.bossWarnings == 1);
}

TEST_CASE("boss warning state: unscaled deadline queues a fresh Tip delay under slow and fast clocks")
{
    Fixed scale;
    SUBCASE("quarter speed") { scale = "0.25"_fx; }
    SUBCASE("four times speed") { scale = "4"_fx; }
    WarningFixture fixture(false, true, 4);
    World world = fixture.makeWorld();
    RoomFacts facts;
    const auto entered = enterReadySpine(world, facts);
    const Entity hero = view::playerEntity(world, 0);
    const Fixed roleAtEntry = world.ecs().get<RoleStateComponent>(hero).stateMs;
    auto& slow = world.ecs().singleton<SlowMotion>();
    slow.scale = scale;
    slow.remainingFrames = 32;
    for (uint64_t elapsed = 1; elapsed <= entered.durationFrames; ++elapsed)
    {
        tick(world, facts);
        CHECK(view::worldDtMs(world) == kLogicDtMs * scale);
        CHECK(world.ecs().get<RoleStateComponent>(hero).stateMs == roleAtEntry);
        CHECK(view::readBossWarning(world).elapsedFrames == elapsed);
        CHECK(facts.tipEntries == 0);
    }
    const auto& roomState = world.ecs().singleton<Room>();
    CHECK(roomState.warning.phase == BossWarningPhase::Inactive);
    REQUIRE(roomState.pending == std::vector{mugen::RoomState::Tip});
    CHECK(roomState.waitMs == Fixed::fromInt(30));
    tick(world, facts);
    CHECK(world.ecs().get<RoleStateComponent>(hero).stateMs == roleAtEntry + view::worldDtMs(world));
    if (view::worldDtMs(world) < Fixed::fromInt(30))
    {
        CHECK(facts.tipEntries == 0);
        REQUIRE(roomState.pending == std::vector{mugen::RoomState::Tip});
        CHECK(roomState.waitMs == Fixed::fromInt(30) - view::worldDtMs(world));
        for (int32_t attempt = 0; attempt < 8 && facts.tipEntries == 0; ++attempt)
            tick(world, facts);
    }
    CHECK(facts.tipEntries == 1);
    CHECK(facts.bossWarnings == 1);
}

TEST_CASE("boss warning state: role gate includes newborn roles but excludes every nonrole kind")
{
    WarningFixture fixture(false, true, 4);
    World world = fixture.makeWorld();
    RoomFacts facts;
    const auto entered = enterReadySpine(world, facts);
    tick(world, facts);
    REQUIRE(room::rules::bossWarningBlocking(world));
    SpawnRequest request;
    request.kind = SpawnKind::Role;
    request.configId = world.setup().players.front().roleId;
    request.level = 1;
    request.camp = static_cast<int32_t>(EntityCamp::Our);
    request.position = world.ecs().get<TransformComponent>(view::playerEntity(world, 0)).position;
    const Entity newborn = life::rules::materialize(world, request, SpawnStage::Room);
    REQUIRE(world.ecs().alive(newborn));
    CHECK(room::rules::roleUpdatesBlocked(world, newborn));
    const auto newbornState = world.ecs().get<RoleStateComponent>(newborn);
    const Entity withoutIdentity = world.ecs().create();
    CHECK_FALSE(room::rules::roleUpdatesBlocked(world, withoutIdentity));
    CHECK_FALSE(room::rules::roleUpdatesBlocked(world, Entity{}));
    std::array<Entity, 4> nonroles;
    size_t index = 0;
    for (const SpawnKind kind : {SpawnKind::Effect, SpawnKind::Obstacle, SpawnKind::Goods, SpawnKind::Portal})
    {
        const Entity entity = world.ecs().create();
        IdentityComponent identity;
        identity.kind = kind;
        world.ecs().add(entity, identity);
        nonroles[index++] = entity;
        CHECK_FALSE(room::rules::roleUpdatesBlocked(world, entity));
    }
    while (world.frame() < entered.startFrame + entered.durationFrames)
    {
        tick(world, facts);
        CHECK(world.ecs().get<RoleStateComponent>(newborn).stateMs == newbornState.stateMs);
        CHECK(world.ecs().get<RoleStateComponent>(newborn).state == newbornState.state);
        for (const Entity entity : nonroles)
            CHECK_FALSE(room::rules::roleUpdatesBlocked(world, entity));
    }
    tick(world, facts);
    CHECK_FALSE(room::rules::roleUpdatesBlocked(world, newborn));
    CHECK(world.ecs().get<RoleStateComponent>(newborn).stateMs > newbornState.stateMs);
}

TEST_CASE("boss warning state: P12 room transfer clears active and expired occurrences")
{
    bool expired = false;
    SUBCASE("active occurrence") {}
    SUBCASE("expired occurrence") { expired = true; }
    WarningFixture fixture(false, true, 3);
    World world = fixture.makeWorld();
    RoomFacts facts;
    const auto entered = enterReadySpine(world, facts);
    const uint64_t advance = expired ? entered.durationFrames + 1 : 1;
    for (uint64_t frame = 0; frame < advance; ++frame)
        tick(world, facts);
    REQUIRE(view::readBossWarning(world).present);
    REQUIRE(view::readBossWarning(world).blocking == !expired);
    const auto& rooms = conf::Config::instance().table<conf::RoomConfig>();
    const auto destination = std::find_if(rooms.begin(), rooms.end(), [&](const auto& room) {
        return room.id != fixture.room().id && room.mapKey == fixture.room().mapKey;
    });
    REQUIRE(destination != rooms.end());
    const Entity hero = view::playerEntity(world, 0);
    // 胜利位与活跃警告独立；此处只为 P12 准入播种 Transfer 门。
    test::admitTransferRequest(world, destination->id);
    tick(world, facts);
    CHECK(world.ecs().singleton<Room>().roomId == destination->id);
    CHECK(view::readBossWarning(world).roomId == destination->id);
    CHECK(view::readMapPresentation(world).enteredFrame == world.frame());
    CHECK(view::playerEntity(world, 0) == hero);
    checkWarningCleared(world);
    CHECK_FALSE(room::rules::roleUpdatesBlocked(world, hero));
}

TEST_CASE("boss warning state: P12 self transfer and world reset clear the full warning binding")
{
    bool selfTransfer = false;
    SUBCASE("world reset") {}
    SUBCASE("P12 self transfer") { selfTransfer = true; }
    WarningFixture fixture(false, true, 3);
    World world = fixture.makeWorld();
    RoomFacts facts;
    enterReadySpine(world, facts);
    tick(world, facts);
    REQUIRE(view::readBossWarning(world).blocking);
    if (selfTransfer)
    {
        const auto previousEntry = view::readMapPresentation(world);
        const Entity hero = view::playerEntity(world, 0);
        // 自身换房同样只播种准入门，不消耗警告时钟额外帧。
        test::admitTransferRequest(world, fixture.room().id);
        tick(world, facts);
        const auto currentEntry = view::readMapPresentation(world);
        CHECK(currentEntry.roomId == previousEntry.roomId);
        CHECK(currentEntry.mapKey == previousEntry.mapKey);
        CHECK(currentEntry.enteredFrame == world.frame());
        CHECK(currentEntry != previousEntry);
        CHECK(view::playerEntity(world, 0) == hero);
        CHECK(world.ecs().alive(hero));
        const auto& roomState = world.ecs().singleton<Room>();
        CHECK(roomState.enabled);
        CHECK(roomState.roomId == fixture.room().id);
        CHECK(roomState.state == mugen::RoomState::Check);
        CHECK(roomState.pending == std::vector{mugen::RoomState::Init});
        CHECK(roomState.waitMs == Fixed::fromInt(30));
    }
    else
    {
        const auto setup = world.setup();
        REQUIRE(world.init(setup));
        CHECK(world.frame() == 0);
        CHECK_FALSE(world.ecs().singleton<Room>().enabled);
    }
    checkWarningCleared(world);
}

TEST_CASE("boss warning state: entry and preexpiry clone snapshot restores replay the same boundary")
{
    bool beforeExpiry = false;
    SUBCASE("just entered") {}
    SUBCASE("one tick before expiry") { beforeExpiry = true; }
    WarningFixture fixture(true, true, 4);
    World world = fixture.makeWorld();
    RoomFacts facts;
    const auto entered = enterReadySpine(world, facts);
    if (beforeExpiry)
        for (uint64_t elapsed = 1; elapsed < entered.durationFrames; ++elapsed)
            tick(world, facts);
    const auto savedView = view::readBossWarning(world);
    const auto savedHash = world.hash();
    ByteBuffer snapshot;
    world.serialize(snapshot);
    World cloned = world.clone();
    World restored;
    snapshot.resetPosition();
    REQUIRE(restored.deserialize(snapshot));
    CHECK(cloned.hash() == savedHash);
    CHECK(restored.hash() == savedHash);
    CHECK(view::readBossWarning(cloned) == savedView);
    CHECK(view::readBossWarning(restored) == savedView);
    ByteBuffer restoredBytes;
    restored.serialize(restoredBytes);
    checkSameBytes(restoredBytes, snapshot);
    const Entity hero = view::playerEntity(world, 0);
    const Fixed roleAtSave = world.ecs().get<RoleStateComponent>(hero).stateMs;
    RoomFacts afterSave, afterClone, afterRestore;
    while (world.frame() <= entered.startFrame + entered.durationFrames)
    {
        tick(world, afterSave);
        tick(cloned, afterClone);
        tick(restored, afterRestore);
        CHECK(cloned.hash() == world.hash());
        CHECK(restored.hash() == world.hash());
        CHECK(view::readBossWarning(cloned) == view::readBossWarning(world));
        CHECK(view::readBossWarning(restored) == view::readBossWarning(world));
        if (world.frame() <= entered.startFrame + entered.durationFrames)
            CHECK(world.ecs().get<RoleStateComponent>(hero).stateMs == roleAtSave);
        else
            CHECK(world.ecs().get<RoleStateComponent>(hero).stateMs == roleAtSave + view::worldDtMs(world));
    }
    CHECK(afterSave.bossWarnings == 0);
    CHECK(afterClone.bossWarnings == 0);
    CHECK(afterRestore.bossWarnings == 0);
    CHECK(afterSave.tipEntries == 1);
    CHECK(afterClone.tipEntries == 1);
    CHECK(afterRestore.tipEntries == 1);
    snapshot.resetPosition();
    REQUIRE(world.deserialize(snapshot));
    CHECK(world.hash() == savedHash);
    CHECK(view::readBossWarning(world) == savedView);
}

TEST_CASE("boss warning state: snapshot v29 rejects older versions without replacing the warning")
{
    WarningFixture fixture(false, true, 4);
    World world = fixture.makeWorld();
    RoomFacts facts;
    const auto entered = enterReadySpine(world, facts);
    ByteBuffer snapshot;
    world.serialize(snapshot);
    BinaryReader header(snapshot);
    uint32_t version = 0;
    REQUIRE(header.read(version));
    CHECK(kWorldSnapshotVersion == 29);
    CHECK(version == 29);

    tick(world, facts);
    const auto before = view::readBossWarning(world);
    REQUIRE(before.elapsedFrames > entered.elapsedFrames);
    const auto beforeHash = world.hash();
    for (const uint32_t rejected : {27u, kWorldSnapshotVersion - 1})
    {
        CAPTURE(rejected);
        snapshot.resetPosition();
        snapshot.writeUint32(rejected);
        snapshot.resetPosition();
        CHECK_FALSE(world.deserialize(snapshot));
        CHECK(world.hash() == beforeHash);
        CHECK(view::readBossWarning(world) == before);
    }
}

TEST_CASE("boss warning state: public queries preserve hash and snapshot bytes in every phase")
{
    uint64_t elapsed = 0;
    bool entered = true;
    SUBCASE("no occurrence") { entered = false; }
    SUBCASE("entry frame") {}
    SUBCASE("blocking frame") { elapsed = 1; }
    SUBCASE("expired occurrence") { elapsed = 7; }
    WarningFixture fixture(false, true, 4);
    World world = fixture.makeWorld();
    RoomFacts facts;
    if (entered)
        enterReadySpine(world, facts);
    for (uint64_t frame = 0; frame < elapsed; ++frame)
        tick(world, facts);
    const auto expected = view::readBossWarning(world);
    const auto beforeHash = world.hash();
    ByteBuffer before;
    world.serialize(before);
    const Entity hero = view::playerEntity(world, 0);
    const World& readOnly = world;
    for (int32_t read = 0; read < 8; ++read)
    {
        CHECK(view::readBossWarning(readOnly) == expected);
        CHECK(room::rules::bossWarningBlocking(readOnly) == expected.blocking);
        CHECK(room::rules::roleUpdatesBlocked(readOnly, hero) == expected.blocking);
    }
    ByteBuffer after;
    world.serialize(after);
    CHECK(world.hash() == beforeHash);
    checkSameBytes(after, before);
}

TEST_CASE("boss warning state: replay v24 needs no completion command and rejects v23")
{
    WarningFixture fixture(true, true, 4);
    World world = fixture.makeWorld();
    Replay replay;
    replay.configSchemaHash = conf::configSchemaHash();
    replay.setup = world.setup();
    std::vector<uint64_t> hashes;
    int32_t warnings = 0;
    for (int32_t frame = 0; frame < 20; ++frame)
    {
        FrameInput input{world.frame() + 1, {}, {}, {}};
        replay.frames.push_back(input);
        world.tick(input);
        hashes.push_back(world.hash());
        for (const auto& event : view::worldEvents(world))
            if (const auto* warning = std::get_if<RoomWarning>(&event.payload); warning && warning->boss)
                ++warnings;
    }
    REQUIRE(warnings == 1);
    REQUIRE(view::readBossWarning(world).present);
    CHECK_FALSE(view::readBossWarning(world).blocking);
    CHECK(view::readBossWarning(world).elapsedFrames > view::readBossWarning(world).durationFrames);
    replay.finalWorldHash = world.hash();
    ByteBuffer bytes;
    replay.serialize(bytes);
    REQUIRE(bytes.len() > 8);
    CHECK(std::memcmp(bytes.data(), "MGRP", 4) == 0);
    bytes.resetPosition(4);
    BinaryReader header(bytes);
    uint32_t version = 0;
    REQUIRE(header.read(version));
    CHECK(kReplayVersion == 24);
    CHECK(version == 24);
    bytes.resetPosition();
    Replay restored;
    std::string error;
    REQUIRE(restored.deserialize(bytes, replay.configSchemaHash, error));
    CHECK(error.empty());
    REQUIRE(restored.frames.size() == hashes.size());
    World replayed;
    REQUIRE_FALSE(bootstrapBattle(replayed, restored.setup).empty());
    for (size_t index = 0; index < restored.frames.size(); ++index)
    {
        CHECK(restored.frames[index].systemCommands.empty());
        replayed.tick(restored.frames[index]);
        CHECK(replayed.hash() == hashes[index]);
    }
    CHECK(replayed.hash() == restored.finalWorldHash);
    CHECK(view::readBossWarning(replayed) == view::readBossWarning(world));
    ByteBuffer accepted;
    restored.serialize(accepted);
    bytes.resetPosition(4);
    bytes.writeUint32(23);
    bytes.resetPosition();
    CHECK_FALSE(restored.deserialize(bytes, replay.configSchemaHash, error));
    CHECK(error == "Unsupported or truncated replay header");
    ByteBuffer afterRejected;
    restored.serialize(afterRejected);
    checkSameBytes(afterRejected, accepted);
}
