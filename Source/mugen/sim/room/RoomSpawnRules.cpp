#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/role/RoleSpawn.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/avatar/data/SpineAssetQuery.h"
#include <optional>
#include <string>
#include <type_traits>

namespace mugen::sim
{
namespace
{
// 读取配置数组中可省略的尾项。
template <class T>
T at(const std::vector<T>& values, size_t index, std::type_identity_t<T> fallback = T{})
{
    return index < values.size() ? values[index] : fallback;
}
// 怪物死亡药品掉率在 monsterDropGoods 子列表中的下标；只有普通怪、精英与首领按掉率掉药。
std::optional<size_t> monsterDropRateIndex(EntityRoleType type)
{
    switch (type)
    {
    case EntityRoleType::kMonster:
        return 0;
    case EntityRoleType::kElite:
        return 1;
    case EntityRoleType::kBoss:
        return 2;
    case EntityRoleType::kNone:
    case EntityRoleType::kHero:
    case EntityRoleType::kSummon:
    case EntityRoleType::kMachine:
    case EntityRoleType::kCopperOre:
    case EntityRoleType::kSilverOre:
    case EntityRoleType::kGoldOre:
    case EntityRoleType::kAthena:
    case EntityRoleType::kMonsterMachine:
    case EntityRoleType::kCrystal:
    case EntityRoleType::kMax:
        return std::nullopt;
    }
    return std::nullopt;
}
// 障碍物等级按障碍类型取自房间 obstacleLevel；转换器保证该类型有对应项。
int32_t obstacleLevel(const conf::RoomConfig& room, const conf::ObstacleConfig& row)
{
    const auto index = static_cast<size_t>(row.obstacleType - 1);
    MG_ASSERT(row.obstacleType >= 1 && index < room.obstacleLevel.size());
    return room.obstacleLevel[index];
}
// 目标列表按配置语义只读取首个目标。
int32_t first(const std::vector<std::vector<int32_t>>& list, size_t i, int32_t fallback = 0)
{
    return i < list.size() ? at(list[i], 0, fallback) : fallback;
}
// 骨骼缩放。
Fixed spineScale(int32_t resSpineId)
{
    const auto* spine = conf::Config::instance().find<conf::ResSpineConfig>(resSpineId);
    return spine ? spine->scale : Fixed::fromInt(1);
}
// 按当前位置与配置半径写受击盒（房间实体没有战斗动作时间轴）。
void writeRadiusDamage(World& world, Entity entity)
{
    auto& hitboxes        = world.ecs().get<HitboxesComponent>(entity);
    const auto& position  = world.ecs().get<TransformComponent>(entity).position;
    const Fixed radius = hitboxes.radius;
    const Fixed span   = radius * Fixed::fromInt(2);
    // 没有动作框时用半径铺横向和纵深，高度同样取直径，避免某一轴尺寸为 0。
    hitboxes.damage  = {WorldBox{{position.x - radius, position.z - radius, position.y}, {span, span, span}}};
}
// 房间实体的公共基础装配。
Entity base(World& world, SpawnKind kind, int32_t configId, const TransformComponent& transform, int32_t radius,
            int32_t resSpineId, bool withMotion)
{
    const Entity entity = world.ecs().create();
    auto& ecs           = world.ecs();
    IdentityComponent identity;
    identity.kind       = kind;
    identity.configId   = configId;
    identity.camp       = EntityCamp::Neutral;
    identity.hostileMask = kHostileToNeutral;
    identity.roleType   = EntityRoleType::kNone;
    identity.level      = 1;
    identity.born       = {world.frame(), SpawnStage::Room};
    ecs.add(entity, identity);

    TransformComponent t = transform;
    t.scale            = spineScale(resSpineId);
    ecs.add(entity, t);

    MotionStateComponent motion;
    if (withMotion)
    {
        motion.motionFile = avatar::motionFile(resSpineId);
        motion.motionName = "stand";
        motion.loop       = true;
        motion.playing    = true;
    }
    ecs.add(entity, motion);

    HitboxesComponent hitboxes;
    hitboxes.radius = Fixed::fromInt(radius);
    ecs.add(entity, hitboxes);
    ecs.add(entity, ContactMemoryComponent{});
    return entity;
}
}  // namespace

namespace room::rules
{
// 房间怪物的基础等级（未含 levelBonus）。
int32_t monsterBaseLevel(const conf::RoomConfig& config, EntityRoleType type)
{
    const auto slot = conf::roomMonsterLevelSlot(type);
    if (!slot)
    {
        MG_LOG_E("Room {} spawns role type {} that has no monster level slot", config.id, static_cast<int32_t>(type));
        MG_ASSERT(false);
        return 0;
    }
    switch (*slot)
    {
    case conf::RoomMonsterLevelSlot::Unleveled:
        return 0;
    case conf::RoomMonsterLevelSlot::Monster:
    case conf::RoomMonsterLevelSlot::Elite:
    case conf::RoomMonsterLevelSlot::Boss:
    {
        const auto index = static_cast<size_t>(*slot);
        MG_ASSERT(index < config.monsterLevels.size());
        return config.monsterLevels[index];
    }
    }
    return 0;
}
// 波次模板只提供放置事实，战斗规则始终属于当前房间。
void spawnRoomMonster(World& world, const conf::RoomConfig& ruleRoom, const conf::RoomConfig& placementRoom,
                      size_t configIndex, std::optional<RoomPlacement> placement)
{
    const int32_t id = placementRoom.monsterIds.at(configIndex);
    const auto* row = conf::Config::instance().find<conf::battle::RoleDef>(id);
    if (id <= 0 || !row)
        return;
    const auto type = static_cast<EntityRoleType>(row->roleType);
    RoomMonsterDropRates rates;
    if (const auto dropIndex = monsterDropRateIndex(type))
    {
        // 掉率列表末尾缺省的档位表示该档不掉落。
        if (!ruleRoom.monsterDropGoods.empty())
            rates.hpRate = Fixed::fromInt(at(ruleRoom.monsterDropGoods[0], *dropIndex, 0));
        if (ruleRoom.monsterDropGoods.size() > 1)
            rates.epRate = Fixed::fromInt(at(ruleRoom.monsterDropGoods[1], *dropIndex, 0));
    }
    RoleSpawnParams params;
    params.roleId       = row->id;
    params.isAi         = true;
    params.aiDifficulty = ruleRoom.monsterAiDifficulty;
    params.level        = monsterBaseLevel(ruleRoom, type) + monsterLevelBonus(world);
    params.position     = {Fixed::fromInt(at(placementRoom.monsterPosX, configIndex, 0)), {},
                           Fixed::fromInt(at(placementRoom.monsterPosZ, configIndex, 0))};
    params.toward       = at(placementRoom.monsterVectorX, configIndex, 1);
    params.dropRates    = rates;
    params.placement    = placement;
    role::rules::spawnRole(world, params);
    world.ecs().singleton<RoomState>().haveBoss |= type == EntityRoleType::kBoss;
}

// 按房间配置生成障碍、物品与传送门。
void load(World& world, const conf::RoomConfig& room)
{
    for (size_t i = 0; i < room.obstacleIds.size(); ++i)
    {
        const auto* row = conf::Config::instance().find<conf::ObstacleConfig>(room.obstacleIds[i]);
        if (!row || row->id <= 0)
            continue;
        const RoomPlacement placement{room.id, RoomPlacementKind::Obstacle, static_cast<uint32_t>(i)};
        if (isPlacementReleased(world, placement))
            continue;
        TransformComponent transform;
        if (i < room.obstaclePos.size())
            transform.position = {Fixed::fromInt(at(room.obstaclePos[i], 0)), {},
                                    Fixed::fromInt(at(room.obstaclePos[i], 1))};
        transform.towardX = at(room.obstacleVectorX, i, 1);
        transform.vectorX = Fixed::fromInt(transform.towardX);
        SpawnRequest request;
        request.kind      = SpawnKind::Obstacle;
        request.configId  = row->id;
        request.position  = transform.position;
        request.towardX   = transform.towardX;
        request.level     = obstacleLevel(room, *row);
        request.placement = placement;
        life::rules::materialize(world, request, SpawnStage::Room);
    }
    for (size_t i = 0; i < room.goodIds.size(); ++i)
    {
        if (room.goodIds[i] <= 0)
            continue;
        const RoomPlacement placement{room.id, RoomPlacementKind::Goods, static_cast<uint32_t>(i)};
        if (isPlacementReleased(world, placement))
            continue;
        TransformComponent transform;
        if (i < room.goodPos.size())
            transform.position = {Fixed::fromInt(at(room.goodPos[i], 0)), {}, Fixed::fromInt(at(room.goodPos[i], 1))};
        transform.towardX = at(room.goodVectorX, i, 1);
        transform.vectorX = Fixed::fromInt(transform.towardX);
        SpawnRequest request;
        request.kind      = SpawnKind::Goods;
        request.configId  = room.goodIds[i];
        request.position  = transform.position;
        request.towardX   = transform.towardX;
        request.placement = placement;
        life::rules::materialize(world, request, SpawnStage::Room);
    }
    for (size_t i = 0; i < room.portalIds.size(); ++i)
    {
        const auto* row = conf::Config::instance().find<conf::PortalConfig>(room.portalIds[i]);
        if (!row || row->id <= 0 || at(room.portalDestType, i, PortalTransferType::None) != PortalTransferType::Room)
            continue;
        const int32_t code = at(room.portalLimitType, i);
        const auto limit = portalLimitTypeFromCode(code);
        const bool valid = limit && (*limit != PortalLimitType::Key ||
                                    (i < room.portalLimitValue.size() && room.portalLimitValue[i] >= 0));
        if (!valid)
        {
            MG_LOG_E("Room {} portal index {} has invalid limit code {} or missing/negative Key value", room.id, i, code);
            MG_ASSERT(valid && "Portal limits must be validated before room entry");
            continue;
        }
        TransformComponent transform;
        transform.position = {Fixed::fromInt(at(room.portalPosX, i)), {}, Fixed::fromInt(at(room.portalPosZ, i))};
        spawnPortal(world, row->id, transform, first(room.portalDestRoomIds, i), first(room.portalDestVectorX, i, 1),
                    *limit, at(room.portalLimitValue, i),
                    {Fixed::fromInt(first(room.portalDestPosX, i)), {}, Fixed::fromInt(first(room.portalDestPosZ, i))});
    }
}

// 生成单个障碍物。
Entity spawnObstacle(World& world, int32_t id, const TransformComponent& transform, int32_t level)
{
    const auto* row = conf::Config::instance().find<conf::ObstacleConfig>(id);
    if (!row || id <= 0)
        return {};
    const Entity entity = base(world, SpawnKind::Obstacle, id, transform, row->radius, row->resSpineId, true);
    ObstacleStateComponent state;
    state.configId = id;
    state.hits     = row->hitCounts;
    state.level    = level;
    world.ecs().add(entity, state);
    world.ecs().add(entity, DropTableComponent{});
    writeRadiusDamage(world, entity);
    return entity;
}

// 生成单个物品。
Entity spawnGoods(World& world, int32_t id, const TransformComponent& transform, bool spurt)
{
    const auto* row = conf::Config::instance().find<conf::GoodsConfig>(id);
    if (!row || id <= 0)
        return {};
    TransformComponent placed = transform;
    placed.position.y       = {};
    placed.position.x += Fixed::fromInt(at(row->relativePosition, 0)) * Fixed::fromInt(transform.towardX);
    placed.position.z += Fixed::fromInt(at(row->relativePosition, 2));
    const Entity entity = base(world, SpawnKind::Goods, id, placed, row->radius, row->resSpineId, true);
    GoodsStateComponent state;
    state.configId = id;
    state.phase    = spurt ? GoodsPhase::Spurt : GoodsPhase::Idle;
    if (spurt)
    {
        auto& random     = world.ecs().singleton<RngState>().random;
        state.velocity = {random.randomF("-0.3"_fx, "0.3"_fx), "0.8"_fx, random.randomF("-0.16"_fx, "0.16"_fx)};
    }
    world.ecs().add(entity, state);
    world.ecs().get<MotionStateComponent>(entity).motionName = spurt ? "spurt" : "stand";
    if (row->soundDrop > 0)
    {
        CueEvent event;
        event.entity = entity;
        event.kind   = CueKind::Sound;
        event.id     = row->soundDrop;
        world.ecs().singleton<EventQueue<CueEvent>>().push(event);
    }
    writeRadiusDamage(world, entity);
    return entity;
}

// 生成单个传送门。
Entity spawnPortal(World& world, int32_t id, const TransformComponent& transform, int32_t destRoom, int32_t toward,
                   PortalLimitType limit, int32_t limitValue, const FixedVec3& destination)
{
    const auto* row = conf::Config::instance().find<conf::PortalConfig>(id);
    if (!row || id <= 0)
        return {};
    const Entity entity = base(world, SpawnKind::Portal, id, transform, row->radius, row->resSpineId, false);
    auto& motion      = world.ecs().get<MotionStateComponent>(entity);
    motion.motionFile = {};
    motion.motionName = portalMotion(*row, PortalPhase::Close);
    motion.loop       = portalLoop(*row, PortalPhase::Close, true);
    motion.playing    = true;
    motion.entryId    = "1";
    PortalStateComponent state;
    state.configId    = id;
    state.roomId      = destRoom;
    state.toward      = toward < 0 ? -1 : 1;
    state.limit       = limit;
    state.limitValue  = limitValue;
    state.destination = destination;
    world.ecs().add(entity, state);
    writeRadiusDamage(world, entity);
    return entity;
}

// 按生成请求装配房间实体（供 SpawnFlushSystem 在同步点调用）。
Entity materialize(World& world, const SpawnRequest& request, SpawnStage stage)
{
    TransformComponent transform;
    transform.position = request.position;
    transform.towardX  = request.towardX == -1 ? -1 : 1;
    transform.vectorX  = Fixed::fromInt(transform.towardX);
    if (request.kind == SpawnKind::Obstacle)
        return spawnObstacle(world, request.configId, transform, request.level);
    if (request.kind == SpawnKind::Goods)
        // 配置物品直接落地，只有运行时掉落才消耗抛射速度的随机流。
        return spawnGoods(world, request.configId, transform, !request.placement.has_value());
    static_cast<void>(stage);
    return {};
}
}  // namespace room::rules
}  // namespace mugen::sim
