#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/anim/HitboxRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <algorithm>
#include <concepts>
#include <limits>
#include <optional>
#include <variant>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using Room = mugen::sim::RoomState;

namespace
{
// 缺少新字段时仍编译，由显式能力断言报告契约未实现。
template <class Payload>
void checkCapturedPortal(const Payload& payload, Entity portal)
{
    constexpr bool hasPortalEntity = requires(Payload& value) {
        { value.portalEntity } -> std::same_as<Entity&>;
    };
    CHECK_MESSAGE(hasPortalEntity, "PortalDenied requires a typed portalEntity handle");
    if constexpr (hasPortalEntity)
        CHECK(payload.portalEntity == portal);
}

// 实际副本入口和原生动作；不安装抽样策略，不改配置或碰撞框。
World makeWorld(int32_t copyId = 306, bool twoHeroes = false)
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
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
    if (twoHeroes)
    {
        player.slot = 1;
        setup.players.push_back(player);
    }
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    REQUIRE(world.drawPolicy() == nullptr);
    return world;
}

Entity hero(const World& world, uint32_t slot = 0)
{
    return world.ecs().singleton<PlayerSlots>().entities.at(slot);
}

void tick(World& world, int count = 1)
{
    for (int frame = 0; frame < count; ++frame)
        world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

std::vector<uint8_t> bytes(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    return {buffer.data(), buffer.data() + buffer.len()};
}

World restore(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    REQUIRE(bytes(restored) == bytes(world));
    return restored;
}

void matchedTick(World& world, World& cloned, World& restored)
{
    const FrameInput input{world.frame() + 1, {}, {}, {}};
    world.tick(input);
    cloned.tick(input);
    restored.tick(input);
    for (const World* branch : {&cloned, &restored})
    {
        CHECK(branch->hash() == world.hash());
        CHECK(bytes(*branch) == bytes(world));
        CHECK(hashCanonical(branch->ecs().singleton<RngState>()) == hashCanonical(world.ecs().singleton<RngState>()));
        CHECK(branch->traceLines() == world.traceLines());
    }
}

void away(World& world, uint32_t slot = 0)
{
    world.ecs().get<TransformComponent>(hero(world, slot)).position = {"950"_fx, {}, "600"_fx};
}

void process(World& world)
{
    for (int frame = 0; frame < 600 && world.ecs().singleton<Room>().state != mugen::RoomState::Process; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
}

void finish(World& world)
{
    away(world);
    for (int frame = 0; frame < 900 && world.ecs().singleton<Room>().state != mugen::RoomState::End; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::End);
    REQUIRE(world.ecs().singleton<Room>().victory);
    REQUIRE_FALSE(world.ecs().singleton<Room>().failure);
}

// 统一 HP 边界产生逻辑死亡；尸体清理和胜利仍经完整调度。
void clear(World& world)
{
    process(world);
    away(world);
    std::vector<Entity> targets;
    const auto mask = world.ecs().get<IdentityComponent>(hero(world)).hostileMask;
    world.ecs().each<IdentityComponent, HealthComponent>(
        [&](Entity entity, const IdentityComponent& identity, const HealthComponent& health) {
            if (identity.kind == SpawnKind::Role && hasAny(mask, identity.camp) && !health.dead &&
                !world.ecs().has<InactiveComponent>(entity) && !world.ecs().has<DespawningComponent>(entity))
                targets.push_back(entity);
        });
    REQUIRE_FALSE(targets.empty());
    for (Entity entity : targets)
    {
        health::rules::applyDelta(world, entity, -world.ecs().get<HealthComponent>(entity).hp, HpCause::Hit, hero(world), {});
        REQUIRE(world.ecs().get<HealthComponent>(entity).dead);
    }
    finish(world);
}

Entity portalTo(const World& world, int32_t target)
{
    Entity result;
    world.ecs().each<PortalStateComponent>([&](Entity entity, const PortalStateComponent& portal) {
        if (portal.roomId == target)
            result = entity;
    });
    REQUIRE(world.ecs().alive(result));
    return result;
}

// 原生门框和角色本帧受击框的真实三轴正交集。
bool overlap(const World& world, Entity portal, Entity role)
{
    const auto& bodies = world.ecs().get<HitboxesComponent>(role);
    const auto& door = world.ecs().get<HitboxesComponent>(portal);
    REQUIRE_FALSE(bodies.damage.empty());
    REQUIRE_FALSE(door.damage.empty());
    for (const auto& first : door.damage)
        for (const auto& second : bodies.damage)
            if (worldBoxesOverlap(first, second, nullptr))
                return true;
    return false;
}

std::vector<Entity> denials(const World& world)
{
    std::vector<Entity> result;
    for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
        if (const auto* denied = std::get_if<PortalDenied>(&event.payload))
        {
            CHECK(denied->reason == PortalDenialReason::KeyShortage);
            CHECK(denied->contentTextId == 89);
            result.push_back(event.entity);
        }
    return result;
}

void transfer(World& world, int32_t target, int32_t cost = 0)
{
    const Entity portal = portalTo(world, target);
    const auto state = world.ecs().get<PortalStateComponent>(portal);
    const int32_t source = world.ecs().singleton<Room>().roomId;
    const int32_t balance = world.ecs().singleton<CopyRunState>().portalKeys;
    REQUIRE(room::rules::queryPortalAdmission(world, state, PortalPhase::Active).keyCost == cost);
    world.ecs().get<TransformComponent>(hero(world)).position = world.ecs().get<TransformComponent>(portal).position;
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == source);
    REQUIRE(world.ecs().singleton<Room>().transferRoom == target);
    CHECK(world.ecs().singleton<Room>().transferKeyCost == cost);
    CHECK(world.ecs().singleton<CopyRunState>().portalKeys == balance);
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == target);
    CHECK(world.ecs().singleton<CopyRunState>().portalKeys == balance - cost);
    CHECK(world.ecs().singleton<MapRegion>().enteredFrame == world.frame());
    CHECK(world.ecs().get<TransformComponent>(hero(world)).position.x == state.destination.x);
    CHECK(world.ecs().get<TransformComponent>(hero(world)).position.z == state.destination.z);
    away(world);
}

World atKeyDoor(bool earnKey = false)
{
    World world = makeWorld();
    clear(world);
    transfer(world, 2021403);
    clear(world);
    if (earnKey)
    {
        transfer(world, 2021404);
        process(world);
        Entity key;
        world.ecs().each<GoodsStateComponent>([&](Entity entity, const GoodsStateComponent& state) {
            if (state.configId == 24)
                key = entity;
        });
        REQUIRE(world.ecs().alive(key));
        REQUIRE(world.ecs().has<RoomPlacementComponent>(key));
        world.ecs().get<TransformComponent>(hero(world)).position = world.ecs().get<TransformComponent>(key).position;
        tick(world);
        REQUIRE(world.ecs().get<GoodsStateComponent>(key).phase == GoodsPhase::Collect);
        REQUIRE(world.ecs().singleton<CopyRunState>().portalKeys == 1);
        clear(world);
        transfer(world, 2021403);
        finish(world);
    }
    transfer(world, 2021405);
    clear(world);
    REQUIRE(world.ecs().get<PortalStateComponent>(portalTo(world, 2021402)).configId == 151);
    REQUIRE_FALSE(room::rules::isRoomVisited(world, 2021402));
    return world;
}
}  // namespace

TEST_CASE("S6 room rules: portal admission distinguishes allowed cost, KeyShortage and unavailable inputs purely")
{
    World world = makeWorld(101);
    process(world);
    // 局部门记录与结算位只用于纯查询边界，不声称是已通关房间。
    auto& room = world.ecs().singleton<Room>();
    room.victory = true;
    PortalStateComponent portal;
    portal.configId = 151;
    portal.roomId = 2021402;
    portal.phase = PortalPhase::Active;
    portal.limit = PortalLimitType::Key;
    portal.limitValue = 1;
    auto expect = [&](std::optional<int32_t> cost, PortalPhase phase = PortalPhase::Active,
                      std::optional<PortalDenialReason> denial = std::nullopt) {
        const auto saved = bytes(world);
        const auto hash = world.hash();
        const auto rng = hashCanonical(world.ecs().singleton<RngState>());
        for (int repeat = 0; repeat < 3; ++repeat)
        {
            const auto admission = room::rules::queryPortalAdmission(world, portal, phase);
            CHECK(admission.keyCost == cost);
            CHECK(admission.denial == denial);
        }
        CHECK(bytes(world) == saved);
        CHECK(world.hash() == hash);
        CHECK(hashCanonical(world.ecs().singleton<RngState>()) == rng);
    };
    expect(std::nullopt, PortalPhase::Active, PortalDenialReason::KeyShortage);
    world.ecs().singleton<CopyRunState>().portalKeys = 1;
    expect(1);
    portal.limitValue = 0;
    expect(0);
    portal.limitValue = 1;
    portal.phase = PortalPhase::Close;
    expect(std::nullopt);
    portal.phase = PortalPhase::Transfer;
    expect(std::nullopt);
    expect(1, PortalPhase::Transfer);
    expect(std::nullopt, PortalPhase::Close);
    portal.phase = PortalPhase::Active;
    for (int gate = 0; gate < 4; ++gate)
    {
        room.enabled = gate != 0;
        room.victory = gate != 1;
        room.failure = gate == 2;
        room.returnToTown = gate == 3;
        expect(std::nullopt);
    }
    room.enabled = room.victory = true;
    room.failure = room.returnToTown = false;
    portal.roomId = std::numeric_limits<int32_t>::max();
    expect(std::nullopt);
    portal.roomId = 0;
    expect(std::nullopt);
    portal.roomId = 2021402;
    portal.limitValue = -1;
    expect(std::nullopt);
    portal.limitValue = 1;
    portal.limit = static_cast<PortalLimitType>(255);
    expect(std::nullopt);
    for (auto limit : {PortalLimitType::None, PortalLimitType::Idle, PortalLimitType::Active, PortalLimitType::Level,
                       PortalLimitType::Job, PortalLimitType::Close, PortalLimitType::Difficulty, PortalLimitType::Task})
    {
        portal.limit = limit;
        portal.limitValue = -7;
        expect(0);
    }
    portal.limit = PortalLimitType::Key;
    portal.limitValue = 1;
    room::rules::markRoomVisited(world, portal.roomId);
    world.ecs().singleton<CopyRunState>().portalKeys = 0;
    expect(0);
    portal.limitValue = -1;
    expect(std::nullopt);
    portal.limitValue = 1;
    world.ecs().singleton<CopyRunState>().portalKeys = -1;
    expect(std::nullopt);
}

TEST_CASE("S6 room rules: real door151 shortage latches once across jostle restore and gaining a key")
{
    World world = atKeyDoor();
    const Entity own = hero(world);
    const Entity portal = portalTo(world, 2021402);
    const auto& config = conf::Config::instance().get<conf::PortalConfig>(151);
    REQUIRE(config.closeSystemPx == std::vector<int32_t>{3000, 89});
    world.ecs().get<TransformComponent>(own).vectorZ = Fixed::fromInt(1);
    const auto position = world.ecs().get<TransformComponent>(portal).position;
    world.ecs().get<TransformComponent>(own).position = position;
    tick(world);
    REQUIRE(overlap(world, portal, own));
    CHECK(denials(world) == std::vector<Entity>{own});
    REQUIRE(portal != own);
    const auto& denialEvents = world.ecs().singleton<PresentationEvents>().events;
    const auto denied = std::find_if(denialEvents.begin(), denialEvents.end(), [](const auto& event) {
        return std::holds_alternative<PortalDenied>(event.payload);
    });
    REQUIRE(denied != denialEvents.end());
    CHECK(denied->entity == own);
    checkCapturedPortal(std::get<PortalDenied>(denied->payload), portal);
    CHECK(world.ecs().get<RoleStateComponent>(own).jostleDisplacementId == 3000);
    CHECK(world.ecs().get<RoleStateComponent>(own).state == RoleStateId::Idle);
    CHECK(world.ecs().get<ContactMemoryComponent>(portal).contacts == std::vector<Entity>{own});
    CHECK(world.ecs().singleton<Room>().transferRoom == 0);
    World cloned = world.clone();
    World restored = restore(world);
    matchedTick(world, cloned, restored);
    CHECK(world.ecs().get<RoleStateComponent>(own).state == RoleStateId::Jostled);
    CHECK(world.ecs().get<DisplacementComponent>(own).curveId == 3000);
    for (int frame = 0; frame < 5; ++frame)
    {
        matchedTick(world, cloned, restored);
        REQUIRE(overlap(world, portal, own));
        CHECK(denials(world).empty());
        CHECK(world.ecs().get<ContactMemoryComponent>(portal).contacts == std::vector<Entity>{own});
    }
    // 这是受控运行时钥匙出生；拾取仍使用真实门内身体接触与原生物品事务。
    TransformComponent transform;
    transform.position = world.ecs().get<TransformComponent>(own).position;
    const Entity key = room::rules::spawnGoods(world, 24, transform, false);
    REQUIRE(world.ecs().alive(key));
    tick(world);
    REQUIRE(world.ecs().get<GoodsStateComponent>(key).phase == GoodsPhase::Collect);
    REQUIRE(world.ecs().singleton<CopyRunState>().portalKeys == 1);
    CHECK(world.ecs().singleton<Room>().transferRoom == 0);
    CHECK(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
    tick(world);
    CHECK(world.ecs().singleton<Room>().roomId == 2021405);
    if (world.ecs().singleton<Room>().roomId != 2021405)
        return;
    CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 1);
    REQUIRE(overlap(world, portal, own));
    away(world);
    tick(world);
    CHECK(world.ecs().get<ContactMemoryComponent>(portal).contacts.empty());
    world.ecs().get<TransformComponent>(own).position = position;
    tick(world);
    CHECK(denials(world).empty());
    CHECK(world.ecs().singleton<Room>().transferRoom == 2021402);
    CHECK(world.ecs().singleton<Room>().transferKeyCost == 1);
    CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 1);
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().roomId == 2021402);
    CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 0);
    away(world);
    tick(world, 3);
    CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 0);
}

TEST_CASE("S6 room rules: closed physical occurrences keep creation order and require leaving after opening")
{
    int excluded = 0;
    SUBCASE("two living Heroes") {}
    SUBCASE("second Hero inactive") { excluded = 1; }
    SUBCASE("second role canonically dead with positive HP") { excluded = 2; }
    SUBCASE("second role already in Death") { excluded = 3; }
    SUBCASE("second role has a pending death") { excluded = 4; }
    SUBCASE("second role is neither Hero nor controlled") { excluded = 5; }
    World world = makeWorld(101, true);
    process(world);
    // 受控结算/身份边界；门和身体来自实际工厂与 P6 原生采样。
    auto& room = world.ecs().singleton<Room>();
    room.state = mugen::RoomState::End;
    room.pending.clear();
    room.limitSeconds = {};
    room.victory = false;
    TransformComponent transform;
    transform.position = {"800"_fx, {}, "130"_fx};
    const Entity portal = room::rules::spawnPortal(world, 151, transform, 2021402, 1, PortalLimitType::Key, 1, {});
    const Entity first = hero(world);
    const Entity second = hero(world, 1);
    if (excluded == 1)
        world.ecs().add(second, InactiveComponent{});
    if (excluded == 2)
        world.ecs().get<HealthComponent>(second).dead = true;
    if (excluded == 3)
        world.ecs().get<RoleStateComponent>(second).state = RoleStateId::Death;
    if (excluded == 4)
        world.ecs().get<RoleStateComponent>(second).deathRequested = true;
    if (excluded == 5)
    {
        auto& identity = world.ecs().get<IdentityComponent>(second);
        identity.roleType = EntityRoleType::kMonster;
        identity.playerSlot.reset();
    }
    world.ecs().get<TransformComponent>(first).position = transform.position;
    world.ecs().get<TransformComponent>(second).position = transform.position;
    tick(world);
    REQUIRE(overlap(world, portal, first));
    REQUIRE_FALSE(world.ecs().get<HitboxesComponent>(first).attack.empty());
    const auto& incoming = world.ecs().get<ContactMemoryComponent>(first).contacts;
    CHECK(std::find(incoming.begin(), incoming.end(), portal) != incoming.end());
    std::vector<Entity> expected{first};
    if (excluded == 0)
        expected.push_back(second);
    CHECK(world.ecs().get<ContactMemoryComponent>(portal).contacts == expected);
    CHECK(denials(world).empty());
    world.ecs().get<PortalStateComponent>(portal).phase = PortalPhase::Active;
    room.victory = true;
    tick(world);
    CHECK(denials(world).empty());
    CHECK(world.ecs().get<ContactMemoryComponent>(portal).contacts == expected);
    // 只改变深度，不以屏幕投影或空身体证明离开。
    world.ecs().get<TransformComponent>(first).position.z += "500"_fx;
    world.ecs().get<TransformComponent>(second).position.z += "500"_fx;
    tick(world);
    REQUIRE_FALSE(overlap(world, portal, first));
    CHECK(world.ecs().get<ContactMemoryComponent>(portal).contacts.empty());
    world.ecs().get<TransformComponent>(first).position = transform.position;
    if (excluded == 0)
        world.ecs().get<TransformComponent>(second).position = transform.position;
    tick(world);
    CHECK(denials(world) == expected);
    CHECK(world.ecs().get<ContactMemoryComponent>(portal).contacts == expected);
    tick(world);
    CHECK(denials(world).empty());
    CHECK(world.ecs().get<ContactMemoryComponent>(portal).contacts == expected);
}

TEST_CASE("S6 room rules: real key placement captured debit cancellation and visited return remain transactional")
{
    World world = atKeyDoor(true);
    const Entity portal = portalTo(world, 2021402);
    const auto placement = world.ecs().singleton<CopyRunState>().releasedPlacements;
    REQUIRE(placement == std::vector<RoomPlacement>{{2021404, RoomPlacementKind::Goods, 0}});
    const auto visited = world.ecs().singleton<CopyRunState>().visitedRooms;
    const auto entered = world.ecs().singleton<MapRegion>().enteredFrame;
    world.ecs().get<TransformComponent>(hero(world)).position = world.ecs().get<TransformComponent>(portal).position;
    tick(world);
    REQUIRE(world.ecs().singleton<Room>().transferRoom == 2021402);
    CHECK(world.ecs().singleton<Room>().transferKeyCost == 1);
    CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 1);
    World cloned = world.clone();
    World restored = restore(world);
    // 捕获后的受控余额变化只测试 P12 再验证，不伪称正常经济消费路径。
    for (World* branch : {&world, &cloned, &restored})
        branch->ecs().singleton<CopyRunState>().portalKeys = 0;
    matchedTick(world, cloned, restored);
    REQUIRE(world.ecs().singleton<Room>().roomId == 2021405);
    CHECK(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
    CHECK(world.ecs().singleton<Room>().transferRoom == 0);
    CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 0);
    CHECK(world.ecs().singleton<CopyRunState>().releasedPlacements == placement);
    CHECK(world.ecs().singleton<CopyRunState>().visitedRooms == visited);
    CHECK(world.ecs().singleton<MapRegion>().enteredFrame == entered);
    away(world);
    world.ecs().singleton<CopyRunState>().portalKeys = 1;
    tick(world);
    transfer(world, 2021402, 1);
    clear(world);
    transfer(world, 2021405);
    finish(world);
    REQUIRE(room::rules::isRoomVisited(world, 2021402));
    transfer(world, 2021402, 0);
    CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 0);
    CHECK(world.ecs().singleton<CopyRunState>().releasedPlacements == placement);
}
