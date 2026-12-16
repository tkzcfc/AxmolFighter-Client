#include "doctest.h"

#include "../support/ContentVfs.h"
#include "ui/dungeon/DungeonEntry.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/AttributeRules.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/core/serialize/BinaryArchive.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/view/AutoPortalView.h"
#include "mugen/sim/view/HudView.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

using namespace mugen;
using namespace gameui;

namespace
{
std::string readContent(const char* relative)
{
    std::ifstream input(std::string(MUGEN_CONTENT_DIR) + relative, std::ios::binary);
    REQUIRE(input.good());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

bool loadArchive(conf::Config& config, const conf::ConfigArchive& archive)
{
    ByteBuffer bytes;
    for (auto value : conf::kConfigMagic)
        bytes.writeByte(value);
    bytes.writeUint32(conf::kConfigVersion);
    bytes.writeUint64(conf::configSchemaHash());
    BinaryWriter writer(bytes);
    if (!writer.write(archive))
        return false;
    writer.finish();
    return config.loadBytes(std::vector<uint8_t>(bytes.data(), bytes.data() + bytes.len()));
}

conf::ConfigArchive archiveOf(const conf::Config& config)
{
    conf::ConfigArchive archive;
#define MG_COPY_DUNGEON_TABLE(kind, Type, Key) archive.kind = config.table<conf::Type>();
    MG_CONFIG_TABLES(MG_COPY_DUNGEON_TABLE)
#undef MG_COPY_DUNGEON_TABLE
    return archive;
}

std::string fixtureEntry(std::string_view identity,
                         std::string_view kind,
                         std::string_view category,
                         int level   = 1,
                         int chapter = 0,
                         int copy    = 0,
                         int stage   = 0,
                         int room    = 0)
{
    return "{\"entryId\":\"" + std::string(identity) +
           "\",\"name\":\"Source name\",\"groupName\":\"Source group\",\"source\":\"source[1]\","
           "\"category\":\"" +
           std::string(category) + "\",\"kind\":\"" + std::string(kind) +
           "\",\"reason\":\"Local room practice without mode, progress or rewards\",\"systemId\":19,\"openLevel\":" +
           std::to_string(level) + ",\"chapterId\":" + std::to_string(chapter) + ",\"copyId\":" + std::to_string(copy) +
           ",\"stageId\":" + std::to_string(stage) + ",\"roomId\":" + std::to_string(room) +
           ",\"recommendFighting\":0}";
}

DungeonEntryStore loadStore(const std::string& entries)
{
    DungeonEntryStore store;
    std::string error;
    REQUIRE(store.load("catalog", "{\"version\":1,\"entries\":[" + entries + "]}", error));
    CHECK(error.empty());
    return store;
}

const DungeonCopyEntry& entryById(const DungeonCatalog& catalog, const std::string& identity)
{
    const auto found = std::find_if(catalog.entries.begin(), catalog.entries.end(),
                                    [&](const auto& entry) { return entry.entryId == identity; });
    REQUIRE(found != catalog.entries.end());
    return *found;
}

void loadLiveConfig(conf::Config& config)
{
    const auto bytes = readContent("/mugen/config/config.bin");
    REQUIRE(config.loadBytes(std::vector<uint8_t>(bytes.begin(), bytes.end())));
}

// 世界引导与客户端使用同一份配置、动作资源及 VFS。
void loadPracticeAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
}

// 使用客户端普通本地 PvE 的设置，不携带活动驱动、所选副本或开发决斗对手。
sim::WorldSetup practiceSetup(int32_t roomId)
{
    sim::WorldSetup setup;
    setup.roomId = roomId;
    setup.copyId = 0;
    setup.pvp = false;
    setup.aiEnabled = true;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level = conf::kMaxHeroLevel;
    player.slot = 0;
    setup.players.push_back(std::move(player));
    return setup;
}

// 初始化成功不能替代规则支持；沿实际房间出口检查闭包，波次模板仅提供放置数据。
bool checkPracticeRuleClosure(const conf::Config& config, const DungeonCopyEntry& entry)
{
    bool supported = true;
    std::vector<int32_t> pending{entry.roomId};
    std::set<int32_t> visited;
    for (size_t head = 0; head < pending.size(); ++head)
    {
        const int32_t roomId = pending[head];
        if (!visited.insert(roomId).second)
            continue;
        const auto& room = config.get<conf::RoomConfig>(roomId);
        bool ruleSupported = false;
        switch (static_cast<EnumBattleRule>(room.battleRuleType))
        {
        case EnumBattleRule::None:
        case EnumBattleRule::Clear:
        case EnumBattleRule::Defense:
        case EnumBattleRule::Survive:
            ruleSupported = true;
            break;
        case EnumBattleRule::Chasm:
            break;
        }
        CHECK_MESSAGE(ruleSupported, "Ready practice entry " << entry.entryId << " reaches unsupported battle rule "
                                                              << room.battleRuleType << " in room " << room.id);
        supported &= ruleSupported;
        if (static_cast<EnumBattleRule>(room.battleRuleType) == EnumBattleRule::Defense)
            for (const int32_t waveRoomId : room.battleRuleParam)
            {
                const bool valid = waveRoomId > 0 && config.find<conf::RoomConfig>(waveRoomId);
                CHECK_MESSAGE(valid, "Ready practice entry " << entry.entryId << " reaches invalid Defense wave "
                                                             << waveRoomId << " in room " << room.id);
                supported &= valid;
            }
        for (size_t index = 0; index < room.portalIds.size(); ++index)
        {
            if (room.portalIds[index] <= 0 || index >= room.portalDestType.size() ||
                room.portalDestType[index] != PortalTransferType::Room || index >= room.portalDestRoomIds.size() ||
                room.portalDestRoomIds[index].empty())
                continue;
            const auto* portal = config.find<conf::PortalConfig>(room.portalIds[index]);
            const int32_t destination = room.portalDestRoomIds[index].front();
            if (!portal || portal->radius <= 0 || destination <= 0 || destination == room.id ||
                !config.find<conf::RoomConfig>(destination))
                continue;
            if (static_cast<EnumBattleRule>(room.battleRuleType) == EnumBattleRule::Defense &&
                std::find(room.battleRuleParam.begin(), room.battleRuleParam.end(), destination) !=
                    room.battleRuleParam.end())
                continue;
            const auto limit =
                portalLimitTypeFromCode(index < room.portalLimitType.size() ? room.portalLimitType[index] : 0);
            if (!limit || (*limit == PortalLimitType::Key &&
                           (index >= room.portalLimitValue.size() || room.portalLimitValue[index] < 0)))
                continue;
            pending.push_back(destination);
        }
    }
    return supported;
}

// 只承诺真实初始化和进入战斗，不伪造活动刷怪、结算或完整通关。
void checkPracticeWorld(const conf::Config& config, const DungeonCopyEntry& entry, std::set<int32_t>& checkedDestinations)
{
    using namespace sim;
    using BattleRoom = sim::RoomState;
    INFO("entry=" << entry.entryId << " source=" << entry.source << " room=" << entry.roomId);
    REQUIRE(entry.openLevel <= conf::kMaxHeroLevel);
    const auto& roomConfig = config.get<conf::RoomConfig>(entry.roomId);
    size_t expectedPortals = 0;
    for (size_t index = 0; index < roomConfig.portalIds.size(); ++index)
    {
        if (roomConfig.portalIds[index] <= 0 || index >= roomConfig.portalDestType.size() ||
            roomConfig.portalDestType[index] != PortalTransferType::Room)
            continue;
        CAPTURE(index);
        if (!config.find<conf::PortalConfig>(roomConfig.portalIds[index]))
            continue;
        ++expectedPortals;
    }
    const auto setup = practiceSetup(entry.roomId);
    std::string error;
    CHECK_MESSAGE(validateWorldSetup(setup, error), error);
    World world;
    const auto players = bootstrapBattle(world, setup);
    REQUIRE(world.initialized());
    REQUIRE(players.size() == 1);
    REQUIRE(world.ecs().singleton<PlayerSlots>().entities.size() == 1);
    CHECK(world.setup().mode == WorldMode::Battle);
    CHECK_FALSE(world.setup().pvp);
    CHECK(world.setup().aiEnabled);
    CHECK(world.setup().fightType == 0);
    CHECK_FALSE(world.setup().useScenarioHooks);
    CHECK(room::rules::selectedCopy(world) == nullptr);
    CHECK(room::rules::selectedStage(world) == nullptr);
    CHECK(room::rules::monsterLevelBonus(world) == 0);
    CHECK(room::rules::maxRevives(world) == 0);
    const auto& state = world.ecs().singleton<BattleRoom>();
    REQUIRE(state.enabled);
    CHECK_FALSE(state.pvp);
    CHECK(state.roomId == entry.roomId);
    CHECK(state.battleRuleType == static_cast<EnumBattleRule>(roomConfig.battleRuleType));
    CHECK(world.ecs().singleton<MapRegion>().mapKey == roomConfig.mapKey);
    REQUIRE_FALSE(world.ecs().singleton<MapRegion>().moveRanges.empty());
    if (state.battleRuleType == EnumBattleRule::Clear)
        CHECK(state.limitSeconds == Fixed{});

    // 单人出生保持作者坐标；不能以地图原点或竞技场位置填补缺失数据。
    REQUIRE_FALSE(roomConfig.actorPosX.empty());
    REQUIRE_FALSE(roomConfig.actorPosZ.empty());
    const Entity hero = players.front();
    const auto& position = world.ecs().get<TransformComponent>(hero).position;
    CHECK(position.x == Fixed::fromInt(roomConfig.actorPosX.front()));
    CHECK(position.z == Fixed::fromInt(roomConfig.actorPosZ.front()));
    const auto hostileMask = world.ecs().get<IdentityComponent>(hero).hostileMask;
    using MonsterPlacement = std::tuple<int32_t, Fixed, Fixed>;
    std::map<MonsterPlacement, size_t> expectedMonsters;
    for (size_t index = 0; index < roomConfig.monsterIds.size(); ++index)
    {
        const int32_t id = roomConfig.monsterIds[index];
        if (id <= 0)
            continue;
        REQUIRE(config.find<conf::battle::RoleDef>(id));
        REQUIRE(index < roomConfig.monsterPosX.size());
        REQUIRE(index < roomConfig.monsterPosZ.size());
        ++expectedMonsters[{id, Fixed::fromInt(roomConfig.monsterPosX[index]),
                           Fixed::fromInt(roomConfig.monsterPosZ[index])}];
    }
    std::map<MonsterPlacement, size_t> actualMonsters;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.kind != SpawnKind::Role || identity.playerSlot ||
            std::find(roomConfig.monsterIds.begin(), roomConfig.monsterIds.end(), identity.configId) ==
                roomConfig.monsterIds.end())
            return;
        const auto& spawnPosition = world.ecs().get<TransformComponent>(entity).position;
        ++actualMonsters[{identity.configId, spawnPosition.x, spawnPosition.z}];
        CHECK(identity.aiDifficulty == roomConfig.monsterAiDifficulty);
        CHECK(identity.level == room::rules::monsterBaseLevel(roomConfig, identity.roleType));
        CHECK(world.ecs().has<HealthComponent>(entity));
    });
    for (const auto& [placement, count] : expectedMonsters)
    {
        CAPTURE(std::get<0>(placement));
        CHECK(actualMonsters[placement] >= count);
    }

    // 限定活动类型的入场 Buff 必须在普通 PvE 中继续拒绝。
    for (const int32_t id : roomConfig.actorBuffIds)
    {
        if (id <= 0)
            continue;
        const auto* definition = config.find<conf::battle::BuffDef>(id);
        REQUIRE(definition);
        const auto& mask = definition->admission.areaMask;
        if (mask.empty() || mask.front() == -1)
            continue;
        const bool listed = std::find(mask.begin() + 1, mask.end(), setup.fightType) != mask.end();
        if ((mask.front() == 1 && !listed) || (mask.front() == 0 && listed))
        {
            CAPTURE(id);
            CHECK_FALSE(buff::rules::hasBuff(world, hero, id));
        }
    }

    // 无效目标由运行时忽略；只有存在的实际目标才检查地图初始化。
    size_t actualPortals = 0;
    world.ecs().each<PortalStateComponent>([&](Entity, const PortalStateComponent& portal) {
        ++actualPortals;
        CAPTURE(portal.configId);
        CAPTURE(portal.roomId);
        const auto* destination = config.find<conf::RoomConfig>(portal.roomId);
        if (!destination)
            return;
        CHECK_FALSE(destination->mapKey.empty());
        if (checkedDestinations.insert(destination->id).second)
        {
            World destinationWorld;
            REQUIRE(destinationWorld.init(practiceSetup(destination->id)));
            CHECK(destinationWorld.ecs().singleton<MapRegion>().mapKey == destination->mapKey);
        }
    });
    CHECK(actualPortals == expectedPortals);

    // 包含正常开场和 Boss 警告等待；Defense 的首波额外等待两秒，始终有硬上限。
    constexpr uint64_t kEntryTickLimit = 180;
    bool enteredProcess = false;
    bool hasLivingEnemy = false;
    for (uint64_t tick = 0; tick < kEntryTickLimit; ++tick)
    {
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {}, {}, {}}));
        const auto& current = world.ecs().singleton<BattleRoom>();
        REQUIRE(current.roomId == entry.roomId);
        REQUIRE_FALSE(current.failure);
        enteredProcess |= current.state == mugen::RoomState::Process;
        world.ecs().each<IdentityComponent, HealthComponent>(
            [&](Entity entity, const IdentityComponent& identity, const HealthComponent& health) {
                if (identity.kind == SpawnKind::Role && hasAny(hostileMask, identity.camp) && !health.dead &&
                    !world.ecs().has<InactiveComponent>(entity) && !world.ecs().has<DespawningComponent>(entity))
                    hasLivingEnemy = true;
            });
        if (enteredProcess && hasLivingEnemy)
            break;
        if (current.victory)
            break;
    }
    CHECK_MESSAGE(enteredProcess, "Practice room did not reach Process within the entry tick budget");
    CHECK_MESSAGE(hasLivingEnemy, "Practice room has no living PvE opponent from its authored spawn path");
}
}  // namespace

TEST_CASE("DungeonEntry: explicit function categories reject unknown codes")
{
    CHECK(dungeonCategoryFromFunctionCode(14) == DungeonEntryCategory::Stage);
    CHECK(dungeonCategoryFromFunctionCode(19) == DungeonEntryCategory::Nest);
    CHECK(dungeonCategoryFromFunctionCode(152) == DungeonEntryCategory::Explore);
    CHECK(dungeonCategoryFromFunctionCode(52) == DungeonEntryCategory::Explore);
    for (const int code : {15, 16, 124, 182, 184, 82, 83, 84, 170})
        CHECK(dungeonCategoryFromFunctionCode(code) == DungeonEntryCategory::Challenge);
    for (const int code : {228, 237, 239})
        CHECK(dungeonCategoryFromFunctionCode(code) == DungeonEntryCategory::Activity);
    for (const int code : {0, -14, 1, 13, 18, 20, 999})
        CHECK_FALSE(dungeonCategoryFromFunctionCode(code));
}

TEST_CASE("DungeonEntry: live mainline preserves membership and special practice never claims Copy")
{
    conf::Config config;
    loadLiveConfig(config);
    DungeonEntryStore store;
    std::string error;
    REQUIRE(store.load("/UI/dungeon_entries.json", readContent("/UI/dungeon_entries.json"), error));
    const auto mainline = resolveDungeonCatalog(config, store, DungeonEntryCategory::Stage, 99);
    REQUIRE(mainline.entries.size() == 640);
    CHECK(mainline.entries.front().copyId == 101);
    CHECK(mainline.entries.front().groupName == "初次登场");
    CHECK(std::none_of(mainline.entries.begin(), mainline.entries.end(),
                       [](const auto& entry) { return entry.copyId == 106; }));
    for (const auto& entry : mainline.entries)
    {
        CHECK(entry.kind == DungeonEntryKind::Copy);
        REQUIRE(entry.status == DungeonEntryStatus::Ready);
        CHECK(findRunnableEntry(config, store, DungeonEntryCategory::Stage, entry.entryId, 99));
        const auto* chapter = config.find<conf::ChapterConfig>(entry.chapterId);
        REQUIRE(chapter);
        CHECK(std::find(chapter->mainCopys.begin(), chapter->mainCopys.end(), entry.copyId) !=
              chapter->mainCopys.end());
    }
    const auto nest      = resolveDungeonCatalog(config, store, DungeonEntryCategory::Nest, 50);
    const auto& practice = entryById(nest, "Nest:19:other_nest:0:slot:1:practice");
    CHECK(practice.kind == DungeonEntryKind::PracticeRoom);
    CHECK_FALSE(practice.groupName.empty());
    CHECK(practice.status == DungeonEntryStatus::Ready);
    CHECK(practice.stageId == 3011);
    CHECK(practice.roomId == 48001);
    CHECK(practice.copyId == 0);
    CHECK_FALSE(findRunnableEntry(config, store, DungeonEntryCategory::Nest, "Nest:19:other_nest:0:formal", 99));
    CHECK_FALSE(findRunnableEntry(config, store, DungeonEntryCategory::Stage, practice.entryId, 99));
    CHECK_FALSE(findRunnableEntry(config, store, DungeonEntryCategory::Nest, practice.entryId, 49));
    CHECK(entryById(resolveDungeonCatalog(config, store, DungeonEntryCategory::Nest, 49), practice.entryId).status ==
          DungeonEntryStatus::LevelLocked);
    for (auto category : {DungeonEntryCategory::Explore, DungeonEntryCategory::Challenge, DungeonEntryCategory::Nest,
                          DungeonEntryCategory::Activity})
    {
        for (const auto& entry : resolveDungeonCatalog(config, store, category, 999).entries)
        {
            CHECK(entry.copyId == 0);
            if (entry.openLevel == 0)
                CHECK(entry.status == DungeonEntryStatus::Disabled);
            if (entry.kind == DungeonEntryKind::Unavailable)
                CHECK_FALSE(findRunnableEntry(config, store, category, entry.entryId, 999));
        }
    }
}

TEST_CASE("DungeonEntry: every Ready live practice room boots ordinary PvE and reaches combat")
{
    loadPracticeAssets();
    auto& config = conf::Config::instance();
    DungeonEntryStore store;
    std::string error;
    REQUIRE(store.load("/UI/dungeon_entries.json", readContent("/UI/dungeon_entries.json"), error));
    std::set<int32_t> checkedRooms;
    std::set<int32_t> checkedDestinations;
    std::map<int32_t, bool> supportedClosures;
    std::set<int32_t> unsupportedStartingRooms;
    size_t unsupportedEntries = 0;
    size_t readyEntries = 0;
    for (const auto category : {DungeonEntryCategory::Explore, DungeonEntryCategory::Challenge,
                                DungeonEntryCategory::Nest, DungeonEntryCategory::Activity})
    {
        const auto catalog = resolveDungeonCatalog(config, store, category, std::numeric_limits<int32_t>::max());
        for (const auto& listed : catalog.entries)
        {
            if (listed.kind != DungeonEntryKind::PracticeRoom || listed.status != DungeonEntryStatus::Ready)
                continue;
            INFO("entry=" << listed.entryId << " source=" << listed.source);
            const auto runnable = findRunnableEntry(config, store, category, listed.entryId,
                                                     std::numeric_limits<int32_t>::max());
            REQUIRE(runnable);
            CHECK(runnable->kind == DungeonEntryKind::PracticeRoom);
            CHECK(runnable->copyId == 0);
            CHECK(runnable->stageId == listed.stageId);
            CHECK(runnable->roomId == listed.roomId);
            CHECK(runnable->openLevel <= conf::kMaxHeroLevel);
            ++readyEntries;
            auto [closure, inserted] = supportedClosures.try_emplace(runnable->roomId, false);
            if (inserted)
                closure->second = checkPracticeRuleClosure(config, *runnable);
            if (!closure->second)
            {
                ++unsupportedEntries;
                unsupportedStartingRooms.insert(runnable->roomId);
                continue;
            }
            // stageId 只参与目录引用校验；copyId=0 的 WorldSetup 不携带 Stage。
            if (checkedRooms.insert(runnable->roomId).second)
                checkPracticeWorld(config, *runnable, checkedDestinations);
        }
    }
    CHECK(readyEntries > 0);
    CHECK_MESSAGE(unsupportedEntries == 0, "Unsupported rule closures affect " << unsupportedEntries
                              << " Ready practice entries across " << unsupportedStartingRooms.size()
                              << " distinct starting rooms");
    CHECK_FALSE(checkedRooms.empty());
}

TEST_CASE("DungeonEntry: explicit local practice gates do not reopen closed formal challenges")
{
    conf::Config config;
    loadLiveConfig(config);
    DungeonEntryStore store;
    std::string error;
    REQUIRE(store.load("/UI/dungeon_entries.json", readContent("/UI/dungeon_entries.json"), error));
    const auto category = DungeonEntryCategory::Challenge;
    const auto catalog = resolveDungeonCatalog(config, store, category, 999);
    for (const auto& [systemId, roomId] :
         {std::pair<int32_t, int32_t>{82, 45401}, {83, 45301}, {170, 42010}})
    {
        CAPTURE(systemId);
        const std::string prefix = "Challenge:" + std::to_string(systemId) + ":system:";
        const auto& formal = entryById(catalog, prefix + "formal");
        CHECK(formal.openLevel == 0);
        CHECK(formal.status == DungeonEntryStatus::Disabled);
        CHECK_FALSE(findRunnableEntry(config, store, category, formal.entryId, 999));
        const auto& practice = entryById(catalog, prefix + "practice");
        CHECK(practice.kind == DungeonEntryKind::PracticeRoom);
        CHECK(practice.status == DungeonEntryStatus::Ready);
        CHECK(practice.openLevel == 1);
        CHECK(practice.roomId == roomId);
        CHECK(practice.stageId == 0);
        CHECK(practice.copyId == 0);
        CHECK_FALSE(practice.reason.empty());
        CHECK(entryById(resolveDungeonCatalog(config, store, category, 0), practice.entryId).status ==
              DungeonEntryStatus::LevelLocked);
        CHECK_FALSE(findRunnableEntry(config, store, category, practice.entryId, 0));
        const auto runnable = findRunnableEntry(config, store, category, practice.entryId, 1);
        REQUIRE(runnable);
        CHECK(runnable->roomId == roomId);
        const auto rule = static_cast<EnumBattleRule>(config.get<conf::RoomConfig>(roomId).battleRuleType);
        CHECK((rule == EnumBattleRule::None || rule == EnumBattleRule::Clear));
    }
}

TEST_CASE("DungeonEntry: temporary mine practice clears ore and ends without an invalid portal transfer")
{
    using namespace sim;
    using BattleRoom = sim::RoomState;
    loadPracticeAssets();
    const auto& config = conf::Config::instance();
    DungeonEntryStore store;
    std::string error;
    REQUIRE(store.load("/UI/dungeon_entries.json", readContent("/UI/dungeon_entries.json"), error));
    const auto category = DungeonEntryCategory::Explore;
    const std::string identity = "Explore:52:system:practice";
    const auto catalog = resolveDungeonCatalog(config, store, category, 55);
    const auto& listed = entryById(catalog, identity);
    REQUIRE(listed.kind == DungeonEntryKind::PracticeRoom);
    REQUIRE(listed.status == DungeonEntryStatus::Ready);
    CHECK(listed.systemId == 52);
    CHECK(listed.openLevel == 55);
    CHECK(listed.copyId == 0);
    CHECK(listed.stageId == 0);
    CHECK(listed.roomId == 44001);
    CHECK(listed.name.find("临时关卡练习") != std::string::npos);
    CHECK_FALSE(listed.reason.empty());
    CHECK(entryById(catalog, "Explore:52:system:formal").status == DungeonEntryStatus::Unsupported);
    CHECK_FALSE(findRunnableEntry(config, store, category, identity, 54));
    const auto runnable = findRunnableEntry(config, store, category, identity, 55);
    REQUIRE(runnable);
    auto setup = practiceSetup(runnable->roomId);
    setup.players.front().level = 55;
    World world;
    const auto players = bootstrapBattle(world, setup);
    REQUIRE(world.initialized());
    REQUIRE(players.size() == 1);
    const Entity hero = players.front();
    CHECK_FALSE(world.setup().pvp);
    CHECK(world.setup().aiEnabled);
    CHECK_FALSE(world.setup().useScenarioHooks);
    CHECK(world.setup().fightType == 0);
    CHECK(world.setup().copyId == 0);
    CHECK(room::rules::selectedStage(world) == nullptr);
    CHECK_FALSE(room::rules::autoPickDelay(world.setup()));
    CHECK(world.ecs().singleton<MapRegion>().mapKey == config.get<conf::RoomConfig>(44001).mapKey);

    const auto tick = [&] {
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {}, {}, {}}));
        const auto& room = world.ecs().singleton<BattleRoom>();
        REQUIRE(room.roomId == runnable->roomId);
        REQUIRE_FALSE(room.failure);
        REQUIRE(room.transferRoom == 0);
    };
    for (int frame = 0; frame < 180 && world.ecs().singleton<BattleRoom>().state != mugen::RoomState::Process; ++frame)
        tick();
    REQUIRE(world.ecs().singleton<BattleRoom>().state == mugen::RoomState::Process);

    std::vector<Entity> monsters;
    std::vector<Entity> ores;
    const auto hostileMask = world.ecs().get<IdentityComponent>(hero).hostileMask;
    world.ecs().each<IdentityComponent, HealthComponent>(
        [&](Entity entity, const IdentityComponent& role, const HealthComponent&) {
            if (role.kind != SpawnKind::Role || !hasAny(hostileMask, role.camp))
                return;
            if (role.roleType >= EntityRoleType::kMonster && role.roleType <= EntityRoleType::kBoss)
                monsters.push_back(entity);
            if (role.roleType >= EntityRoleType::kCopperOre && role.roleType <= EntityRoleType::kGoldOre)
                ores.push_back(entity);
        });
    REQUIRE_FALSE(monsters.empty());
    REQUIRE(ores.size() == 1);
    CHECK(world.ecs().get<IdentityComponent>(ores.front()).configId == 301260);
    const auto kill = [&](Entity entity) {
        const auto hp = world.ecs().get<HealthComponent>(entity).hp;
        REQUIRE(hp > Fixed{});
        health::rules::applyDelta(world, entity, -hp, HpCause::Hit, hero, {});
        REQUIRE(world.ecs().get<HealthComponent>(entity).dead);
    };
    for (const Entity monster : monsters)
        kill(monster);
    const auto monstersRemoved = [&] {
        return std::all_of(monsters.begin(), monsters.end(), [&](Entity monster) {
            return !world.ecs().alive(monster) || world.ecs().has<DespawningComponent>(monster);
        });
    };
    for (int frame = 0; frame < 600 && !monstersRemoved(); ++frame)
        tick();
    REQUIRE(monstersRemoved());
    // 怪物真正退场后仍须等待矿石，不能仅凭普通怪清空而提前结算。
    for (int frame = 0; frame < 12; ++frame)
    {
        tick();
        REQUIRE(world.ecs().alive(ores.front()));
        CHECK_FALSE(world.ecs().get<HealthComponent>(ores.front()).dead);
        CHECK(world.ecs().singleton<BattleRoom>().state == mugen::RoomState::Process);
        CHECK_FALSE(view::readBattleRoom(world, hero).victory);
    }
    kill(ores.front());
    for (int frame = 0; frame < 900 && world.ecs().singleton<BattleRoom>().state != mugen::RoomState::End; ++frame)
        tick();
    REQUIRE(world.ecs().singleton<BattleRoom>().state == mugen::RoomState::End);
    const auto result = view::readBattleRoom(world, hero);
    REQUIRE(result.victory);
    CHECK_FALSE(result.failure);
    CHECK_FALSE(result.hasNextRoom);
    CHECK(result.copyId == 0);
    CHECK_FALSE(view::hasRoomExit(world));
    CHECK_FALSE(view::readAutoPortal(world, hero));
    CHECK(world.ecs().singleton<BattleRoom>().autoPickRemainingMs == Fixed::fromInt(-1));

    // 原始门体保留，但无效目标既不能成为下一房间，也不能在真实接触后提交换房。
    std::vector<Entity> portals;
    world.ecs().each<PortalStateComponent>([&](Entity entity, const PortalStateComponent& portal) {
        REQUIRE(portal.roomId > 0);
        REQUIRE_FALSE(config.find<conf::RoomConfig>(portal.roomId));
        CHECK_FALSE(room::rules::queryPortalAdmission(world, portal, PortalPhase::Active).keyCost);
        portals.push_back(entity);
    });
    REQUIRE_FALSE(portals.empty());
    for (const Entity portal : portals)
    {
        world.ecs().get<TransformComponent>(hero).position = world.ecs().get<TransformComponent>(portal).position;
        tick();
        const auto& contacts = world.ecs().get<ContactMemoryComponent>(portal).contacts;
        REQUIRE(std::find(contacts.begin(), contacts.end(), hero) != contacts.end());
        CHECK(world.ecs().get<PortalStateComponent>(portal).phase != PortalPhase::Transfer);
        tick();
        CHECK_FALSE(view::readBattleRoom(world, hero).hasNextRoom);
        CHECK_FALSE(view::readAutoPortal(world, hero));
    }
}

TEST_CASE("DungeonEntry: launch rechecks current chapter Copy Stage Room and map chain")
{
    conf::Config live;
    loadLiveConfig(live);
    const auto* copy = live.find<conf::CopyConfig>(101);
    REQUIRE(copy);
    const auto* stage = live.find<conf::StageConfig>(copy->stageId);
    REQUIRE(stage);
    const auto store = loadStore(fixtureEntry("copy", "Copy", "Stage", 1, 1, 101, stage->id, stage->roomId) + "," +
                                 fixtureEntry("practice", "PracticeRoom", "Nest", 50, 0, 0, stage->id, stage->roomId));
    REQUIRE(findRunnableEntry(live, store, DungeonEntryCategory::Stage, "copy", 99));
    REQUIRE(findRunnableEntry(live, store, DungeonEntryCategory::Nest, "practice", 99));
    auto archive                 = archiveOf(live);
    bool practiceResourceChanged = false;
    SUBCASE("hidden chapter")
    {
        archive.chapter.front().isHide = 1;
    }
    SUBCASE("removed mainCopys membership")
    {
        archive.chapter.front().mainCopys.clear();
    }
    SUBCASE("Copy points to another Stage")
    {
        const auto found =
            std::find_if(archive.copy.begin(), archive.copy.end(), [](const auto& row) { return row.id == 101; });
        REQUIRE(found != archive.copy.end());
        found->stageId = 0;
    }
    SUBCASE("Room map no longer available")
    {
        const auto found = std::find_if(archive.room.begin(), archive.room.end(),
                                        [&](const auto& row) { return row.id == stage->roomId; });
        REQUIRE(found != archive.room.end());
        found->mapKey.clear();
        practiceResourceChanged = true;
    }
    SUBCASE("Stage room chain changed")
    {
        const auto found = std::find_if(archive.stage.begin(), archive.stage.end(),
                                        [&](const auto& row) { return row.id == stage->id; });
        REQUIRE(found != archive.stage.end());
        found->roomId           = 0;
        practiceResourceChanged = true;
    }
    conf::Config changed;
    REQUIRE(loadArchive(changed, archive));
    CHECK_FALSE(findRunnableEntry(changed, store, DungeonEntryCategory::Stage, "copy", 99));
    CHECK(entryById(resolveDungeonCatalog(changed, store, DungeonEntryCategory::Stage, 99), "copy").status ==
          DungeonEntryStatus::MissingResource);
    CHECK(findRunnableEntry(changed, store, DungeonEntryCategory::Nest, "practice", 99).has_value() ==
          !practiceResourceChanged);
}

TEST_CASE("DungeonEntry: closed and unsupported entries remain closed at any level")
{
    conf::Config config;
    const auto store   = loadStore(fixtureEntry("closed", "PracticeRoom", "Nest", 0, 0, 0, 0, 20) + "," +
                                   fixtureEntry("formal", "Unavailable", "Nest", 1) + "," +
                                   fixtureEntry("missing", "PracticeRoom", "Nest", 1, 0, 0, 10, 20));
    const auto catalog = resolveDungeonCatalog(config, store, DungeonEntryCategory::Nest, 999);
    CHECK(entryById(catalog, "closed").status == DungeonEntryStatus::Disabled);
    CHECK(entryById(catalog, "formal").status == DungeonEntryStatus::Unsupported);
    CHECK(entryById(catalog, "missing").status == DungeonEntryStatus::MissingResource);
    for (const auto* id : {"closed", "formal", "missing", "absent"})
        CHECK_FALSE(findRunnableEntry(config, store, DungeonEntryCategory::Nest, id, 999));
}

TEST_CASE("DungeonEntry: malformed catalog fails closed and clears previous publication")
{
    const auto valid = fixtureEntry("practice", "PracticeRoom", "Nest", 50, 0, 0, 0, 20);
    auto store       = loadStore(valid);
    std::string error;
    for (const auto& invalid :
         {std::string("{}"), std::string("{\"version\":2,\"entries\":[]}"),
          std::string("{\"version\":1,\"entries\":[") + valid + "," + valid + "]}",
          std::string("{\"version\":1,\"entries\":[") + fixtureEntry("bad", "PracticeRoom", "Unknown", 1, 0, 0, 0, 20) +
              "]}",
          std::string("{\"version\":1,\"entries\":[") + fixtureEntry("bad", "PracticeRoom", "Nest", 1, 0, 123, 0, 20) +
              "]}",
          std::string("{\"version\":1,\"entries\":[") + fixtureEntry("bad", "Copy", "Nest", 1, 1, 123, 20, 30) + "]}"})
    {
        CHECK_FALSE(store.load("bad-catalog", invalid, error));
        CHECK_FALSE(error.empty());
        CHECK_FALSE(store.loaded());
        CHECK(store.entries().empty());
        conf::Config config;
        CHECK(resolveDungeonCatalog(config, store, DungeonEntryCategory::Nest, 99).entries.empty());
        CHECK_FALSE(findRunnableEntry(config, store, DungeonEntryCategory::Nest, "practice", 99));
    }
}

TEST_CASE("DungeonEntry: catalog rejects duplicate fields invalid Unicode and invalid scalar values")
{
    const auto valid = fixtureEntry("practice", "PracticeRoom", "Nest", 50, 0, 0, 0, 20);
    for (const auto& mutation : {std::pair<std::string, std::string>{"\"openLevel\":50", "\"openLevel\":-1"},
                                 {"\"openLevel\":50", "\"openLevel\":50.0"},
                                 {"\"roomId\":20", "\"roomId\":0"},
                                 {"\"kind\":\"PracticeRoom\"", "\"kind\":\"FormalMode\""},
                                 {"\"entryId\":\"practice\"", "\"entryId\":\"\\ud800\""},
                                 {"\"entryId\":\"practice\"", "\"entryId\":\"a\\u0000b\""},
                                 {"\"groupName\":\"Source group\"", "\"groupName\":\"\""},
                                 {"\"groupName\":\"Source group\"", "\"group\":\"Source group\""},
                                 {"\"groupName\":\"Source group\"", "\"groupName\":\"\\ud800\""},
                                 {"\"source\":\"source[1]\"", "\"name\":\"duplicate\""}})
    {
        auto entry          = valid;
        const auto position = entry.find(mutation.first);
        REQUIRE(position != std::string::npos);
        entry.replace(position, mutation.first.size(), mutation.second);
        DungeonEntryStore store;
        std::string error;
        CHECK_FALSE(store.load("invalid", "{\"version\":1,\"entries\":[" + entry + "]}", error));
        CHECK_FALSE(store.loaded());
    }
}
