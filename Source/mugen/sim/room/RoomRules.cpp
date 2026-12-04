#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/role/RoleSpawn.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/avatar/AvatarPaths.h"
#include <array>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>

namespace mugen::sim
{
namespace
{
// PVP 决斗的右侧队伍阵营位；其余阵营归入左侧队伍。
// PVP 决斗左右两队的出生横坐标；左队朝右，右队朝左。
constexpr int32_t kPvpLeftX  = 300;
constexpr int32_t kPvpRightX = 1900;
// PVP 同队成员按出生顺序占用的纵深坐标。
constexpr std::array<int32_t, 3> kPvpSpawnZ = {200, 150, 50};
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
// 由 resSpineId 解析动作文件。
std::string motionFile(int32_t resSpineId)
{
    const auto* spine = conf::Config::instance().find<conf::ResSpineConfig>(resSpineId);
    return spine ? AvatarPaths::motionFileFromSpine(spine->fileName) : std::string{};
}
// 读取传送门 Spine 动作名；支持字符串与整数（多数传送门骨架以数字命名动画）。
std::string spineAnimationName(const std::variant<int32_t, std::string>& value)
{
    if (const auto* name = std::get_if<std::string>(&value))
        return *name;
    if (const auto* id = std::get_if<int32_t>(&value))
        return std::to_string(*id);
    return {};
}
// 传送门阶段对应的配置数组下标（0=Transfer，1=Active，4=Close）。
size_t portalPhaseIndex(PortalPhase phase)
{
    if (phase == PortalPhase::Transfer)
        return 0;
    if (phase == PortalPhase::Active)
        return 1;
    return 4;
}
// 推进传送门动作入口，强制表现层重播。
void bumpPortalMotion(MotionStateComponent& motion, std::string name, bool loop)
{
    motion.motionName = std::move(name);
    motion.loop       = loop;
    motion.playing    = true;
    motion.timeMs     = {};
    int32_t id        = 0;
    for (const char c : motion.entryId)
        if (c >= '0' && c <= '9')
            id = id * 10 + (c - '0');
    motion.entryId = std::to_string(id + 1);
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
        motion.motionFile = motionFile(resSpineId);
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
// 进入战斗房间：定位玩家、生成怪物与房间实体并初始化房间状态机。
bool enter(World& world, const conf::RoomConfig& config, int32_t copyId)
{
    auto& room = world.ecs().singleton<RoomState>();
    if (room.enabled)
        return false;
    const conf::CopyConfig* copy = nullptr;
    const conf::StageConfig* stage = nullptr;
    if (copyId < 0)
    {
        MG_LOG_E("Invalid copy id: {}", copyId);
        return false;
    }
    if (copyId > 0)
    {
        copy = conf::Config::instance().find<conf::CopyConfig>(copyId);
        if (!copy)
        {
            MG_LOG_E("Copy config not found: {}", copyId);
            return false;
        }
        stage = conf::Config::instance().find<conf::StageConfig>(copy->stageId);
        if (!stage || stage->roomId <= 0 ||
            !conf::Config::instance().find<conf::RoomConfig>(stage->roomId) ||
            stage->roomId != world.setup().roomId)
        {
            MG_LOG_E("Copy {} has an invalid stage or starting room", copyId);
            return false;
        }
    }
    room.warning    = {};
    room.enabled    = true;
    room.roomId     = config.id;
    room.config     = config;
    room.stageId    = stage ? stage->id : 0;
    room.copyId     = copyId;
    room.levelBonus = 0;
    room.roomType       = config.roomType;
    room.battleRuleType = static_cast<EnumBattleRule>(config.battleRuleType);
    room.ko             = false;
    room.pendingKo      = false;
    room.haveBoss       = false;
    room.victory        = false;
    room.failure        = false;
    room.returnToTown   = false;
    room.reviving       = false;
    room.wave           = 0;
    room.waveReady      = false;
    room.waveTimerMs    = {};
    room.gameSeconds    = {};
    room.limitSeconds   = {};
    room.maxRevives     = 0;
    room.usedRevives    = 0;
    room.pvp            = world.setup().pvp;
    room.pvpTimeLimit   = world.setup().pvpTimeLimit;
    room.winnerCamp     = 0;
    room.transferRoom   = 0;
    room.transferToward = 1;
    if (copy)
    {
        room.maxRevives = copy->maxRevive;
        room.levelBonus = copy->addLevel;
    }
    if (room.pvp)
        room.maxRevives = 0;
    if (stage && static_cast<mugen::EnumBattleRule>(config.battleRuleType) == mugen::EnumBattleRule::Clear)
        room.limitSeconds = Fixed::fromInt(stage->openTime);
    if (static_cast<mugen::EnumBattleRule>(config.battleRuleType) == mugen::EnumBattleRule::Survive)
        room.limitSeconds = Fixed::fromInt(at(config.battleRuleParam, 0, 0));

    // 定位已出生的玩家（PVP 按阵营分左右两队，非 PVP 按 actorPosX/Z，朝向 actorVectorX），并应用出生 Buff。
    size_t index = 0;
    std::array<size_t, 2> teamCounts{};
    for (const auto& [slot, entity] : world.ecs().singleton<PlayerSlots>().entities)
    {
        auto& transform = world.ecs().get<TransformComponent>(entity);
        if (room.pvp)
        {
            const bool rightTeam = world.ecs().get<IdentityComponent>(entity).camp == EntityCamp::Our;
            const size_t team    = rightTeam ? 1 : 0;
            const size_t lane    = std::min(teamCounts[team]++, kPvpSpawnZ.size() - 1);
            transform.position   = {Fixed::fromInt(rightTeam ? kPvpRightX : kPvpLeftX), {},
                                    Fixed::fromInt(kPvpSpawnZ[lane])};
            transform.towardX    = rightTeam ? -1 : 1;
            transform.vectorX    = Fixed::fromInt(transform.towardX);
        }
        else
        {
            transform.position = {Fixed::fromInt(at(config.actorPosX, index, 0)), {},
                                  Fixed::fromInt(at(config.actorPosZ, index, 0))};
            transform.towardX  = at(config.actorVectorX, index, 1) < 0 ? -1 : 1;
            transform.vectorX  = Fixed::fromInt(transform.towardX);
        }
        for (const int32_t id : config.actorBuffIds)
            if (id != -1)
                buff::rules::admit(world, entity, id);
        ++index;
    }

    // 已清理房间不重复生成敌人（移植旧实现 enter 的清房判断）。
    const bool cleared =
        std::find(room.clearedRooms.begin(), room.clearedRooms.end(), config.id) != room.clearedRooms.end();
    if (!cleared)
    {
        for (size_t i = 0; i < config.monsterIds.size(); ++i)
        {
            const auto* row = conf::Config::instance().find<conf::battle::RoleDef>(config.monsterIds[i]);
            if (!row || config.monsterIds[i] <= 0)
                continue;
            RoleSpawnParams params;
            params.roleId       = row->id;
            params.isAi         = true;
            params.aiDifficulty = config.monsterAiDifficulty;
            const auto type = static_cast<EntityRoleType>(row->roleType);
            params.level        = monsterBaseLevel(config, type) + room.levelBonus;
            params.position     = {Fixed::fromInt(at(config.monsterPosX, i, 0)), {},
                                     Fixed::fromInt(at(config.monsterPosZ, i, 0))};
            params.toward       = at(config.monsterVectorX, i, 1);
            role::rules::spawnRole(world, params);
            room.haveBoss |= type == EntityRoleType::kBoss;
        }
    }

    load(world, config);
    // 立即实体化怪物，随后按角色类型挂上死亡掉落表。
    life::rules::spawnFlush(world, SpawnStage::Room);
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.kind != SpawnKind::Role || identity.playerSlot)
            return;
        const auto dropIndex = monsterDropRateIndex(identity.roleType);
        DropTableComponent drops;
        if (dropIndex)
        {
            // 掉率列表末尾缺省的档位表示该档不掉落。
            if (!config.monsterDropGoods.empty())
                drops.hpRate = Fixed::fromInt(at(config.monsterDropGoods[0], *dropIndex, 0));
            if (config.monsterDropGoods.size() > 1)
                drops.epRate = Fixed::fromInt(at(config.monsterDropGoods[1], *dropIndex, 0));
        }
        world.ecs().add(entity, drops);
    });
    // 初始化状态机：下一帧开始按 30ms 间隔依次推进 Init → Ready → Enter → ReadySpine → Tip → Process。
    room.state = mugen::RoomState::Check;
    room.pending.assign({mugen::RoomState::Init});
    room.recorded.assign({mugen::RoomState::Init});
    room.waitMs = Fixed::fromInt(30);
    return true;
}

// 按房间配置生成障碍、物品与传送门。
void load(World& world, const conf::RoomConfig& room)
{
    for (size_t i = 0; i < room.obstacleIds.size(); ++i)
    {
        const auto* row = conf::Config::instance().find<conf::ObstacleConfig>(room.obstacleIds[i]);
        if (!row || row->id <= 0)
            continue;
        TransformComponent transform;
        if (i < room.obstaclePos.size())
            transform.position = {Fixed::fromInt(at(room.obstaclePos[i], 0)), {},
                                    Fixed::fromInt(at(room.obstaclePos[i], 1))};
        transform.towardX = at(room.obstacleVectorX, i, 1);
        transform.vectorX = Fixed::fromInt(transform.towardX);
        spawnObstacle(world, row->id, transform, obstacleLevel(room, *row));
    }
    for (size_t i = 0; i < room.goodIds.size(); ++i)
    {
        if (room.goodIds[i] <= 0)
            continue;
        TransformComponent transform;
        if (i < room.goodPos.size())
            transform.position = {Fixed::fromInt(at(room.goodPos[i], 0)), {}, Fixed::fromInt(at(room.goodPos[i], 1))};
        transform.towardX = at(room.goodVectorX, i, 1);
        transform.vectorX = Fixed::fromInt(transform.towardX);
        spawnGoods(world, room.goodIds[i], transform, false);
    }
    for (size_t i = 0; i < room.portalIds.size(); ++i)
    {
        const auto* row = conf::Config::instance().find<conf::PortalConfig>(room.portalIds[i]);
        if (!row || row->id <= 0 || at(room.portalDestType, i, PortalTransferType::None) != PortalTransferType::Room)
            continue;
        TransformComponent transform;
        transform.position = {Fixed::fromInt(at(room.portalPosX, i)), {}, Fixed::fromInt(at(room.portalPosZ, i))};
        spawnPortal(world, row->id, transform, first(room.portalDestRoomIds, i), first(room.portalDestVectorX, i, 1),
                    at(room.portalLimitType, i),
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
                   int32_t limit, const FixedVec3& destination)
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
    state.destination = destination;
    world.ecs().add(entity, state);
    writeRadiusDamage(world, entity);
    return entity;
}

// 追加一条掉落物生成请求（由下一同步点实体化）。
void pushGoods(World& world, int32_t id, const TransformComponent& transform)
{
    SpawnRequest request;
    request.kind     = SpawnKind::Goods;
    request.configId = id;
    request.position = transform.position;
    request.towardX  = transform.towardX;
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(request);
}

// 结算实体的死亡掉落。
void drop(World& world, Entity entity)
{
    auto& ecs           = world.ecs();
    const auto& transform = ecs.get<TransformComponent>(entity);
    const auto* identity = ecs.tryGet<IdentityComponent>(entity);
    const EntityRoleType roleType = identity ? identity->roleType : EntityRoleType::kNone;
    if (roleType == EntityRoleType::kHero)
        return;
    const auto* table = ecs.tryGet<DropTableComponent>(entity);
    const DropTableComponent data = table ? *table : DropTableComponent{};
    for (const int32_t id : data.goods)
        pushGoods(world, id, transform);
    if (ecs.has<ObstacleStateComponent>(entity))
        return;
    // 掉落概率与抛射速度使用原始随机流（对齐旧实现 RoomDirector::drop，不参与 DrawPolicy）。
    auto& random = ecs.singleton<RngState>().random;
    const auto& config = conf::Config::instance();
    // 额外掉落率（DragonDrop）含 buff 修正，决定额外生命药掉落。
    if (const auto* stats = ecs.tryGet<StatsComponent>(entity))
    {
        const Fixed dropRate = stats->finalStat(conf::battle::BuffStat::DragonDrop);
        if (dropRate > Fixed{} && random.randomF(Fixed{}, Fixed::fromInt(100)) < dropRate)
            pushGoods(world, config.goodsDropId(conf::GoodsDropRole::HpPotion), transform);
    }
    if (roleType == EntityRoleType::kMonster || roleType == EntityRoleType::kElite || roleType == EntityRoleType::kBoss)
    {
        if (data.hpRate > Fixed{} && random.randomF(Fixed{}, Fixed::fromInt(100)) < data.hpRate)
            pushGoods(world, config.goodsDropId(conf::GoodsDropRole::HpPotion), transform);
        if (data.epRate > Fixed{} && random.randomF(Fixed{}, Fixed::fromInt(100)) < data.epRate)
            pushGoods(world, config.goodsDropId(conf::GoodsDropRole::EpPotion), transform);
    }
}

// 传送门阶段 → Spine 动作名。
std::string portalMotion(const conf::PortalConfig& row, PortalPhase phase)
{
    const size_t index   = portalPhaseIndex(phase);
    const char* fallback = phase == PortalPhase::Transfer ? "transfer"
                                                          : (phase == PortalPhase::Active ? "active" : "close");
    if (index < row.spineAnimations.size() && !row.spineAnimations[index].empty())
    {
        const std::string name = spineAnimationName(row.spineAnimations[index][0]);
        if (!name.empty())
            return name;
    }
    return fallback;
}

// 传送门阶段是否循环播放。
bool portalLoop(const conf::PortalConfig& row, PortalPhase phase, bool defaultLoop)
{
    const size_t index = portalPhaseIndex(phase);
    if (index < row.spineAnimations.size() && row.spineAnimations[index].size() >= 2)
    {
        if (const auto* flag = std::get_if<int32_t>(&row.spineAnimations[index][1]))
            return *flag != 0;
    }
    return defaultLoop;
}

// 胜利后开放全部关闭状态的传送门。
void openPortals(World& world)
{
    world.ecs().each<PortalStateComponent>([&](Entity entity, PortalStateComponent& state) {
        if (state.phase != PortalPhase::Close)
            return;
        state.phase     = PortalPhase::Active;
        const auto* row = conf::Config::instance().find<conf::PortalConfig>(state.configId);
        if (!row || !world.ecs().has<MotionStateComponent>(entity))
            return;
        bumpPortalMotion(world.ecs().get<MotionStateComponent>(entity), portalMotion(*row, PortalPhase::Active),
                         portalLoop(*row, PortalPhase::Active, true));
    });
}

// 复活全部已死亡玩家。
void revivePlayers(World& world)
{
    for (const auto& [slot, entity] : world.ecs().singleton<PlayerSlots>().entities)
    {
        if (!world.ecs().has<RoleStateComponent>(entity))
            continue;
        auto& state = world.ecs().get<RoleStateComponent>(entity);
        if (state.state != RoleStateId::Death)
            continue;
        auto& health = world.ecs().get<HealthComponent>(entity);
        health.mp    = health.maxMp;
        health.ep    = health.maxEp;
        state.reviveRequested = true;
        if (auto* book = world.ecs().tryGet<SkillBookComponent>(entity))
            for (auto& entry : book->skills)
            {
                entry.cd           = {};
                entry.timing       = false;
                entry.releaseCount = entry.releaseMax;
            }
        if (auto* cast = world.ecs().tryGet<SkillCastComponent>(entity))
        {
            cast->skill     = kNoSkill;
            cast->nextSkill = kNoSkill;
            cast->castKey = InputKey::None;
            cast->nextCastKey = InputKey::None;
            cast->nextKeyReleased = false;
            cast->switched  = false;
        }
        buff::rules::grantHitProtect(world, entity, conf::battle::HitProtectRole::Revive);
    }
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
        return spawnGoods(world, request.configId, transform, true);
    static_cast<void>(stage);
    return {};
}
}  // namespace room::rules
}  // namespace mugen::sim
