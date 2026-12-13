#include "BuffTestSupport.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/conf/tables/EntityTables.h"
#include "mugen/conf/tables/MapTables.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/role/RoleSpawn.h"
#include "mugen/sim/room/RoomSpawnRules.h"

#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 挂载真实配置与动作资源，不进入房间规则。
World makeWorld()
{
    buff_test::loadAssets();
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    World world;
    WorldSetup setup;
    setup.seed      = 31;
    setup.aiEnabled = false;
    REQUIRE(world.init(setup));
    return world;
}

// 取非职业怪物行，避免装配栏路径。
int32_t monsterRoleId()
{
    for (const auto& row : conf::Config::instance().table<conf::battle::RoleDef>())
    {
        if (character_class::fromRoleId(row.id))
            continue;
        if (row.roleType == static_cast<int32_t>(EntityRoleType::kMonster) ||
            row.roleType == static_cast<int32_t>(EntityRoleType::kElite) ||
            row.roleType == static_cast<int32_t>(EntityRoleType::kMachine))
            return row.id;
    }
    REQUIRE_MESSAGE(false, "A non-class monster role is required");
    return 0;
}

// 取召唤角色行，走正寿命工厂装配。
int32_t summonRoleId()
{
    for (const auto& row : conf::Config::instance().table<conf::battle::RoleDef>())
    {
        if (row.roleType == static_cast<int32_t>(EntityRoleType::kSummon))
            return row.id;
    }
    REQUIRE_MESSAGE(false, "A summon role is required");
    return 0;
}

// 取正标识障碍行。
int32_t obstacleId()
{
    for (const auto& row : conf::Config::instance().table<conf::ObstacleConfig>())
    {
        if (row.id > 0)
            return row.id;
    }
    REQUIRE_MESSAGE(false, "An obstacle config is required");
    return 0;
}

// 生命药是真实掉落物品，不是内容特例。
int32_t goodsId()
{
    const int32_t id = conf::Config::instance().goodsDropId(conf::GoodsDropRole::HpPotion);
    REQUIRE(id > 0);
    REQUIRE(conf::Config::instance().find<conf::GoodsConfig>(id) != nullptr);
    return id;
}

// 取真实房间标识作放置身份，不推断内容规则。
int32_t roomIdAt(size_t index)
{
    const auto& rows = conf::Config::instance().table<conf::RoomConfig>();
    REQUIRE(rows.size() > index);
    return rows[index].id;
}

const SpawnRequest& queuedSpawn(const World& world)
{
    const auto& items = world.ecs().singleton<EventQueue<SpawnRequest>>().items;
    REQUIRE(items.size() == 1);
    return items.front();
}

Entity flushLast(World& world, SpawnStage stage)
{
    life::rules::spawnFlush(world, stage);
    const auto& events = world.ecs().singleton<EventQueue<SpawnEvent>>().items;
    REQUIRE_FALSE(events.empty());
    return events.back().entity;
}

void checkNoPlacement(const World& world, Entity entity)
{
    CHECK_FALSE(world.ecs().has<RoomPlacementComponent>(entity));
}

void checkPlacement(const World& world, Entity entity, const RoomPlacement& placement)
{
    REQUIRE(world.ecs().has<RoomPlacementComponent>(entity));
    CHECK(world.ecs().get<RoomPlacementComponent>(entity).placement == placement);
}

void checkDropRates(const World& world, Entity entity, const RoomMonsterDropRates& rates,
                    const std::vector<int32_t>& goods)
{
    REQUIRE(world.ecs().has<DropTableComponent>(entity));
    const auto& table = world.ecs().get<DropTableComponent>(entity);
    CHECK(table.hpRate == rates.hpRate);
    CHECK(table.epRate == rates.epRate);
    CHECK(table.goods == goods);
}

void checkIdentityCopied(const World& left, Entity leftEntity, const World& right, Entity rightEntity)
{
    const auto& a = left.ecs().get<IdentityComponent>(leftEntity);
    const auto& b = right.ecs().get<IdentityComponent>(rightEntity);
    CHECK(a.kind == b.kind);
    CHECK(a.configId == b.configId);
    CHECK(a.camp == b.camp);
    CHECK(a.hostileMask == b.hostileMask);
    CHECK(a.roleType == b.roleType);
    CHECK(a.level == b.level);
    CHECK(a.aiDifficulty == b.aiDifficulty);
    CHECK(a.playerSlot == b.playerSlot);
    CHECK(a.owner == b.owner);
    CHECK(a.rootOwner == b.rootOwner);
    CHECK(a.born.stage == b.born.stage);
    CHECK(a.born.frame == b.born.frame);
    CHECK(a.ordinal == b.ordinal);
}
}  // namespace

TEST_CASE("room spawn metadata: spawnRole forwards optionals independently")
{
    World world = makeWorld();
    const int32_t roleId = monsterRoleId();
    const RoomMonsterDropRates rates{Fixed::fromInt(17), Fixed::fromInt(43)};
    const RoomPlacement placement{roomIdAt(0), RoomPlacementKind::Machine, 0};

    SUBCASE("absent optionals stay disengaged")
    {
        RoleSpawnParams params;
        params.roleId       = roleId;
        params.level        = 4;
        params.aiDifficulty = 3;
        params.isAi         = true;
        role::rules::spawnRole(world, params);
        const auto& request = queuedSpawn(world);
        CHECK_FALSE(request.dropRates.has_value());
        CHECK_FALSE(request.placement.has_value());
        CHECK(request.configId == roleId);
        CHECK(request.level == 4);
        CHECK(request.aiDifficulty == 3);
        CHECK(request.isAi);
        CHECK_FALSE(request.hasPlayerSlot);
    }

    SUBCASE("only dropRates including zero still forward")
    {
        RoleSpawnParams params;
        params.roleId    = roleId;
        params.dropRates = RoomMonsterDropRates{};
        role::rules::spawnRole(world, params);
        const auto& request = queuedSpawn(world);
        REQUIRE(request.dropRates.has_value());
        CHECK(request.dropRates->hpRate == Fixed{});
        CHECK(request.dropRates->epRate == Fixed{});
        CHECK_FALSE(request.placement.has_value());
    }

    SUBCASE("only placement forwards exact kind room and index")
    {
        RoleSpawnParams params;
        params.roleId    = roleId;
        params.placement = placement;
        role::rules::spawnRole(world, params);
        const auto& request = queuedSpawn(world);
        CHECK_FALSE(request.dropRates.has_value());
        REQUIRE(request.placement.has_value());
        CHECK(*request.placement == placement);
    }

    SUBCASE("both optionals forward verbatim nontrivial rates")
    {
        RoleSpawnParams params;
        params.roleId    = roleId;
        params.dropRates = rates;
        params.placement = placement;
        role::rules::spawnRole(world, params);
        const auto& request = queuedSpawn(world);
        REQUIRE(request.dropRates.has_value());
        CHECK(request.dropRates->hpRate == rates.hpRate);
        CHECK(request.dropRates->epRate == rates.epRate);
        REQUIRE(request.placement.has_value());
        CHECK(*request.placement == placement);
    }
}

TEST_CASE("room spawn metadata: spawnFlush attaches role dropRates and placement")
{
    World world = makeWorld();
    const int32_t roleId = monsterRoleId();
    const RoomMonsterDropRates rates{Fixed::fromInt(17), Fixed::fromInt(43)};
    const RoomPlacement placement{roomIdAt(0), RoomPlacementKind::Machine, 3};

    SUBCASE("both optionals attach after production flush")
    {
        RoleSpawnParams params;
        params.roleId       = roleId;
        params.level        = 6;
        params.aiDifficulty = 2;
        params.isAi         = true;
        params.dropRates    = rates;
        params.placement    = placement;
        role::rules::spawnRole(world, params);
        const auto& request = queuedSpawn(world);
        REQUIRE(request.dropRates.has_value());
        REQUIRE(request.placement.has_value());
        const Entity entity = flushLast(world, SpawnStage::Room);
        REQUIRE(world.ecs().alive(entity));
        const auto& identity = world.ecs().get<IdentityComponent>(entity);
        CHECK(identity.configId == roleId);
        CHECK(identity.level == 6);
        CHECK(identity.aiDifficulty == 2);
        CHECK_FALSE(identity.playerSlot.has_value());
        CHECK(identity.born.stage == SpawnStage::Room);
        checkDropRates(world, entity, rates, {});
        checkPlacement(world, entity, placement);
    }

    SUBCASE("absent metadata keeps identity and adds neither component")
    {
        World control = world.clone();
        RoleSpawnParams params;
        params.roleId       = roleId;
        params.level        = 6;
        params.aiDifficulty = 2;
        params.isAi         = true;
        params.owner        = {};
        RoleSpawnParams withMeta = params;
        withMeta.dropRates       = rates;
        withMeta.placement       = placement;
        role::rules::spawnRole(world, withMeta);
        role::rules::spawnRole(control, params);
        const Entity withEntity     = flushLast(world, SpawnStage::Room);
        const Entity controlEntity  = flushLast(control, SpawnStage::Room);
        checkIdentityCopied(world, withEntity, control, controlEntity);
        CHECK_FALSE(control.ecs().has<DropTableComponent>(controlEntity));
        checkNoPlacement(control, controlEntity);
        checkDropRates(world, withEntity, rates, {});
        checkPlacement(world, withEntity, placement);
    }
}

TEST_CASE("room spawn metadata: materialize attaches goods and obstacle placement")
{
    World world = makeWorld();
    const int32_t goods     = goodsId();
    const int32_t obstacle  = obstacleId();
    const int32_t roomA     = roomIdAt(0);
    const int32_t roomB     = roomIdAt(1);
    const RoomPlacement goods0{roomA, RoomPlacementKind::Goods, 0};
    const RoomPlacement goodsGap{roomA, RoomPlacementKind::Goods, 3};
    const RoomPlacement obstaclePlace{roomB, RoomPlacementKind::Obstacle, 0};

    SUBCASE("index zero and gap stay distinct for the same goods config")
    {
        SpawnRequest first;
        first.kind      = SpawnKind::Goods;
        first.configId  = goods;
        first.placement = goods0;
        SpawnRequest second = first;
        second.placement    = goodsGap;
        const Entity a = life::rules::materialize(world, first, SpawnStage::Room);
        const Entity b = life::rules::materialize(world, second, SpawnStage::Room);
        REQUIRE(world.ecs().alive(a));
        REQUIRE(world.ecs().alive(b));
        REQUIRE(a != b);
        CHECK(world.ecs().get<IdentityComponent>(a).configId == goods);
        CHECK(world.ecs().get<IdentityComponent>(b).configId == goods);
        checkPlacement(world, a, goods0);
        checkPlacement(world, b, goodsGap);
        CHECK(world.ecs().get<RoomPlacementComponent>(a).placement !=
              world.ecs().get<RoomPlacementComponent>(b).placement);
        CHECK_FALSE(world.ecs().has<DropTableComponent>(a));
        CHECK_FALSE(world.ecs().has<DropTableComponent>(b));
        CHECK(world.ecs().get<GoodsStateComponent>(a).configId == goods);
        CHECK(world.ecs().get<GoodsStateComponent>(b).configId == goods);
    }

    SUBCASE("obstacle placement attaches without inventing dropRates")
    {
        SpawnRequest request;
        request.kind      = SpawnKind::Obstacle;
        request.configId  = obstacle;
        request.level     = 2;
        request.placement = obstaclePlace;
        const Entity entity = life::rules::materialize(world, request, SpawnStage::Room);
        REQUIRE(world.ecs().alive(entity));
        checkPlacement(world, entity, obstaclePlace);
        REQUIRE(world.ecs().has<DropTableComponent>(entity));
        const auto& table = world.ecs().get<DropTableComponent>(entity);
        CHECK(table.hpRate == Fixed{});
        CHECK(table.epRate == Fixed{});
        CHECK(table.goods.empty());
        CHECK(world.ecs().get<ObstacleStateComponent>(entity).configId == obstacle);
        CHECK(world.ecs().get<ObstacleStateComponent>(entity).level == 2);
    }
}

TEST_CASE("room spawn metadata: dropRates overlay obstacle DropTable goods")
{
    World world = makeWorld();
    const int32_t obstacle = obstacleId();
    const RoomMonsterDropRates rates{Fixed::fromInt(9), Fixed::fromInt(11)};
    const RoomMonsterDropRates zero{};

    SUBCASE("supplied rates overwrite only rates on the authored obstacle table")
    {
        SpawnRequest request;
        request.kind      = SpawnKind::Obstacle;
        request.configId  = obstacle;
        request.dropRates = rates;
        const Entity entity = life::rules::materialize(world, request, SpawnStage::Room);
        REQUIRE(world.ecs().alive(entity));
        checkDropRates(world, entity, rates, {});
        checkNoPlacement(world, entity);
    }

    SUBCASE("explicit zero rates still attach on roles and leave goods empty")
    {
        RoleSpawnParams params;
        params.roleId    = monsterRoleId();
        params.dropRates = zero;
        role::rules::spawnRole(world, params);
        const Entity role = flushLast(world, SpawnStage::Lifecycle);
        checkDropRates(world, role, zero, {});
        checkNoPlacement(world, role);
    }
}

TEST_CASE("room spawn metadata: no-metadata summon goods and direct room spawn")
{
    World world = makeWorld();
    const int32_t goods = goodsId();

    SUBCASE("summon without optionals keeps owner birth and adds neither component")
    {
        RoleSpawnParams ownerParams;
        ownerParams.roleId = monsterRoleId();
        ownerParams.level  = 5;
        role::rules::spawnRole(world, ownerParams);
        const Entity owner = flushLast(world, SpawnStage::Lifecycle);
        SpawnRequest request;
        request.kind       = SpawnKind::Role;
        request.configId   = summonRoleId();
        request.owner      = owner;
        request.lifetimeMs = 800;
        request.level      = 5;
        request.camp       = static_cast<int32_t>(world.ecs().get<IdentityComponent>(owner).camp);
        request.isAi       = true;
        const Entity summoned = life::rules::materialize(world, request, SpawnStage::Lifecycle);
        REQUIRE(world.ecs().alive(summoned));
        REQUIRE(world.ecs().has<SummonComponent>(summoned));
        const auto& summon = world.ecs().get<SummonComponent>(summoned);
        CHECK(summon.owner == owner);
        CHECK(summon.root == owner);
        CHECK(summon.remainingMs == Fixed::fromInt(800));
        const auto& identity = world.ecs().get<IdentityComponent>(summoned);
        CHECK(identity.owner == owner);
        CHECK(identity.rootOwner == owner);
        CHECK(identity.level == 5);
        CHECK_FALSE(world.ecs().has<DropTableComponent>(summoned));
        checkNoPlacement(world, summoned);
        CHECK_FALSE(world.ecs().has<DropTableComponent>(owner));
        checkNoPlacement(world, owner);
    }

    SUBCASE("runtime goods materialize without optionals has no new components")
    {
        SpawnRequest request;
        request.kind     = SpawnKind::Goods;
        request.configId = goods;
        const Entity entity = life::rules::materialize(world, request, SpawnStage::Lifecycle);
        REQUIRE(world.ecs().alive(entity));
        CHECK(world.ecs().get<GoodsStateComponent>(entity).phase == GoodsPhase::Spurt);
        CHECK_FALSE(world.ecs().has<DropTableComponent>(entity));
        checkNoPlacement(world, entity);
    }

    SUBCASE("direct RoomRules goods and obstacle creation stay metadata-free")
    {
        TransformComponent transform;
        transform.position = {Fixed::fromInt(100), {}, Fixed::fromInt(20)};
        const Entity obstacle = room::rules::spawnObstacle(world, obstacleId(), transform, 1);
        const Entity goodsEntity = room::rules::spawnGoods(world, goods, transform, false);
        REQUIRE(world.ecs().alive(obstacle));
        REQUIRE(world.ecs().alive(goodsEntity));
        REQUIRE(world.ecs().has<DropTableComponent>(obstacle));
        const auto& table = world.ecs().get<DropTableComponent>(obstacle);
        CHECK(table.hpRate == Fixed{});
        CHECK(table.epRate == Fixed{});
        CHECK(table.goods.empty());
        checkNoPlacement(world, obstacle);
        CHECK_FALSE(world.ecs().has<DropTableComponent>(goodsEntity));
        checkNoPlacement(world, goodsEntity);
        CHECK(world.ecs().get<GoodsStateComponent>(goodsEntity).phase == GoodsPhase::Idle);
    }
}

TEST_CASE("room spawn metadata: clone snapshot hash include placement and drops")
{
    World world = makeWorld();
    const int32_t roleId = monsterRoleId();
    const RoomMonsterDropRates rates{Fixed::fromInt(17), Fixed::fromInt(43)};
    const RoomPlacement firstPlace{roomIdAt(0), RoomPlacementKind::Goods, 0};
    const RoomPlacement gapPlace{roomIdAt(0), RoomPlacementKind::Goods, 3};

    RoleSpawnParams base;
    base.roleId       = roleId;
    base.level        = 7;
    base.aiDifficulty = 2;
    base.isAi         = true;

    World withMeta = world.clone();
    World without  = world.clone();
    World otherIndex = world.clone();
    RoleSpawnParams meta = base;
    meta.dropRates       = rates;
    meta.placement       = firstPlace;
    RoleSpawnParams other = base;
    other.dropRates       = rates;
    other.placement       = gapPlace;
    role::rules::spawnRole(withMeta, meta);
    role::rules::spawnRole(without, base);
    role::rules::spawnRole(otherIndex, other);
    const Entity withEntity  = flushLast(withMeta, SpawnStage::Room);
    const Entity plainEntity = flushLast(without, SpawnStage::Room);
    flushLast(otherIndex, SpawnStage::Room);
    checkDropRates(withMeta, withEntity, rates, {});
    checkPlacement(withMeta, withEntity, firstPlace);
    CHECK_FALSE(without.ecs().has<DropTableComponent>(plainEntity));
    checkNoPlacement(without, plainEntity);
    CHECK(withMeta.hash() != without.hash());
    CHECK(withMeta.hash() != otherIndex.hash());

    World cloned = withMeta.clone();
    CHECK(cloned.hash() == withMeta.hash());
    ByteBuffer buffer;
    withMeta.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    CHECK(restored.hash() == withMeta.hash());
    int restoredCount = 0;
    restored.ecs().each<IdentityComponent, RoomPlacementComponent, DropTableComponent>(
        [&](Entity, const IdentityComponent& identity, const RoomPlacementComponent& placement,
            const DropTableComponent& table) {
            ++restoredCount;
            CHECK(identity.configId == roleId);
            CHECK(placement.placement == firstPlace);
            CHECK(table.hpRate == rates.hpRate);
            CHECK(table.epRate == rates.epRate);
            CHECK(table.goods.empty());
        });
    CHECK(restoredCount == 1);
}
