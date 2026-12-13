#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/room/GoodsRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include <array>
#include <algorithm>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>

namespace mugen::sim
{
namespace
{
// PvP 左队朝右，右队朝左。只有 Our 阵营从右侧出生。
constexpr int32_t kPvpLeftX  = 300;
constexpr int32_t kPvpRightX = 1900;
// PvP 队员按槽位升序占道，超出容量后共用最后一道。
constexpr std::array<int32_t, 3> kPvpSpawnZ = {200, 150, 50};
// 读取配置数组中可省略的尾项。
template <class T>
T at(const std::vector<T>& values, size_t index, std::type_identity_t<T> fallback = T{})
{
    return index < values.size() ? values[index] : fallback;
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

using room::rules::PlayerRoomSpawn;

// 多人共用单个锚点时，按全队最大脚印计算相邻站位的间距。
struct FormationSpacing
{
    Fixed x;  // 横向间距。
    Fixed z;  // 纵深间距。
};

// 多人入口先校验全部矩形和角色尺寸，多锚点也须满足这些条件。
bool queryFormationSpacing(const World& world, const PlayerSlots& players, const MapRegion& region,
                           FormationSpacing& spacing, std::string& error)
{
    const auto& ranges = region.moveRanges;
    if (ranges.empty())
    {
        error = "PvE entry requires authored walkable geometry";
        return false;
    }
    for (const auto& range : ranges)
        if (range.width <= Fixed{} || range.height <= Fixed{})
        {
            error = "PvE entry has a nonpositive walkable rectangle";
            return false;
        }
    for (const auto& [slot, entity] : players.entities)
    {
        (void)slot;
        const auto& body = world.ecs().get<HitboxesComponent>(entity);
        if (body.radius <= Fixed{} || body.depth < Fixed{})
        {
            error = "PvE entry requires positive role radius and nonnegative depth";
            return false;
        }
        spacing.x = std::max(spacing.x, body.radius * Fixed::fromInt(2));
        spacing.z = std::max(spacing.z, std::max(body.radius * Fixed::fromInt(2), body.depth));
    }
    // 一单位间隙保证不同体型的脚印也不重叠；不消耗 RNG。
    spacing.x += Fixed::fromInt(1);
    spacing.z += Fixed::fromInt(1);
    return true;
}

// 锚点和完整脚印必须同处一个可行走矩形，不能隔墙放置队员。
struct PlayerFootprint
{
    FixedVec3 anchor;  // 配置入口或传送目的地。
    Fixed radius;      // 横向半宽。
    Fixed halfDepth;   // 纵深至少覆盖半径。

    // 允许贴边，不将越界位置夹回地图。
    bool fits(const MapRegion& region, const FixedVec3& position) const
    {
        for (const auto& range : region.moveRanges)
            if (anchor.x >= range.x && anchor.x <= range.x + range.width &&
                anchor.z >= range.y && anchor.z <= range.y + range.height &&
                position.x - radius >= range.x && position.x + radius <= range.x + range.width &&
                position.z - halfDepth >= range.y && position.z + halfDepth <= range.y + range.height)
                return true;
        return false;
    }
};

// 占位只比较水平面坐标，高度不同也不能共用站位。
bool occupied(const std::vector<PlayerRoomSpawn>& result, const FixedVec3& position)
{
    return std::any_of(result.begin(), result.end(), [&](const PlayerRoomSpawn& spawn) {
        return spawn.position.x == position.x && spawn.position.z == position.z;
    });
}

// 从朝向侧逐圈扩大搜索范围，同一列按纵深升序取首个可用位置。
bool findSharedPosition(const MapRegion& region, const PlayerFootprint& footprint, const FormationSpacing& spacing,
                        int32_t toward, int32_t reach, const std::vector<PlayerRoomSpawn>& result, FixedVec3& position)
{
    const auto& anchor = footprint.anchor;
    for (int32_t ring = 1; ring <= reach; ++ring)
        for (int32_t x = ring; x >= -ring; --x)
            for (int32_t z = -ring; z <= ring; ++z)
            {
                if (x != ring && x != -ring && z != ring && z != -ring)
                    continue;
                const FixedVec3 candidate{anchor.x + spacing.x * Fixed::fromInt(x * toward), anchor.y,
                                          anchor.z + spacing.z * Fixed::fromInt(z)};
                if (!occupied(result, candidate) && footprint.fits(region, candidate))
                {
                    position = candidate;
                    return true;
                }
            }
    return false;
}

// 单人和 PvP 直接使用锚点。多人 PvE 按槽位升序占位，全部通过后才交付队形。
bool queryPlayerFormation(const World& world, const MapRegion& region, const std::vector<FixedVec3>& positions,
                          const std::vector<int32_t>& facings, std::vector<PlayerRoomSpawn>& spawns,
                          std::string& error)
{
    spawns.clear();
    error.clear();
    const auto& players = world.ecs().singleton<PlayerSlots>();
    const auto& slots = players.entities;
    if (slots.empty())
        return true;
    const size_t anchors = positions.size();
    if (anchors == 0 || (facings.size() != 1 && facings.size() != anchors) ||
        (anchors != 1 && anchors < slots.size()))
    {
        error = "PvE entry requires matching positions and shared or per-anchor facing, with one anchor or full slot coverage";
        return false;
    }
    for (const int32_t toward : facings)
        if (toward != -1 && toward != 1)
        {
            error = "PvE entry facing must be -1 or 1";
            return false;
        }
    if (slots.size() == 1 || world.setup().pvp)
    {
        size_t index = 0;
        for (const auto& [slot, entity] : slots)
        {
            (void)slot;
            spawns.push_back({entity, positions[anchors == 1 ? 0 : index], facings[facings.size() == 1 ? 0 : index]});
            ++index;
        }
        return true;
    }
    FormationSpacing spacing;
    if (!queryFormationSpacing(world, players, region, spacing, error))
        return false;
    std::vector<PlayerRoomSpawn> result;
    size_t index = 0;
    for (const auto& [slot, entity] : slots)
    {
        (void)slot;
        const auto& body = world.ecs().get<HitboxesComponent>(entity);
        const Fixed halfDepth = std::max(body.radius, body.depth / Fixed::fromInt(2));
        const size_t anchorIndex = anchors == 1 ? 0 : index;
        const FixedVec3 anchor = positions[anchorIndex];
        const int32_t toward = facings[facings.size() == 1 ? 0 : anchorIndex];
        const PlayerFootprint footprint{anchor, body.radius, halfDepth};
        FixedVec3 position = anchor;
        bool placed = footprint.fits(region, position);
        if (anchors == 1 && index > 0)
            placed = findSharedPosition(region, footprint, spacing, toward, static_cast<int32_t>(slots.size()),
                                        result, position);
        if (!placed)
        {
            error = "PvE entry cannot fit the role footprint around its authored anchor";
            return false;
        }
        if (anchors > 1 && occupied(result, position))
        {
            error = "PvE entry requires distinct authored player positions";
            return false;
        }
        result.push_back({entity, position, toward});
        ++index;
    }
    spawns = std::move(result);
    return true;
}
}  // namespace

namespace room::rules
{
// 作者坐标不填补缺项，单锚点或完整多锚点共享同一个确定性放置入口。
bool queryPvePlayerSpawns(const World& world, const conf::RoomConfig& config,
                         std::vector<PlayerRoomSpawn>& spawns, std::string& error)
{
    spawns.clear();
    error.clear();
    // 单人只读取实际使用的首项，不因未使用的尾项或地图边缘新增拒绝。
    if (world.ecs().singleton<PlayerSlots>().entities.size() == 1)
    {
        if (config.actorPosX.empty() || config.actorPosZ.empty())
        {
            error = "PvE entry requires an authored position";
            return false;
        }
        const int32_t toward = at(config.actorVectorX, 0, 1) < 0 ? -1 : 1;
        return queryPlayerFormation(world, world.ecs().singleton<MapRegion>(),
                                    {{Fixed::fromInt(config.actorPosX[0]), {}, Fixed::fromInt(config.actorPosZ[0])}},
                                    {toward}, spawns, error);
    }
    if (config.actorPosX.size() != config.actorPosZ.size())
    {
        error = "PvE entry requires matching position arrays";
        return false;
    }
    std::vector<FixedVec3> anchors;
    for (size_t index = 0; index < config.actorPosX.size(); ++index)
        anchors.push_back({Fixed::fromInt(config.actorPosX[index]), {}, Fixed::fromInt(config.actorPosZ[index])});
    return queryPlayerFormation(world, world.ecs().singleton<MapRegion>(), anchors, config.actorVectorX, spawns, error);
}
// 以门指定的三维落点为锚点，负数朝左，其余朝右。
bool queryTransferPlayerSpawns(const World& world, const MapRegion& region, const FixedVec3& destination,
                              int32_t toward, std::vector<PlayerRoomSpawn>& spawns, std::string& error)
{
    return queryPlayerFormation(world, region, {destination}, {toward < 0 ? -1 : 1}, spawns, error);
}
// 副本和关卡关系已由世界入口验证；运行时只沿该关系读取。
const conf::CopyConfig* selectedCopy(const World& world)
{
    return world.setup().copyId == 0 ? nullptr : &conf::Config::instance().get<conf::CopyConfig>(world.setup().copyId);
}
// 关卡仅由所选副本决定，换房不改变该关系。
const conf::StageConfig* selectedStage(const World& world)
{
    const auto* copy = selectedCopy(world);
    return copy ? &conf::Config::instance().get<conf::StageConfig>(copy->stageId) : nullptr;
}
// PvP 与直接入口没有副本复活预算。
int32_t maxRevives(const World& world)
{
    if (world.setup().pvp)
        return 0;
    const auto* copy = selectedCopy(world);
    return copy ? copy->maxRevive : 0;
}
// 查询预算不初始化或改写跨房间事实。
bool canRevive(const World& world)
{
    return world.ecs().singleton<CopyRunState>().usedRevives < maxRevives(world);
}
// 玩家身份随当前受控形态移动，AI 标识从已归档的出生配置读取。
bool isPartyMember(const World& world, Entity entity)
{
    const auto* identity = world.ecs().tryGet<IdentityComponent>(entity);
    if (!identity || identity->kind != SpawnKind::Role || identity->roleType != EntityRoleType::kHero ||
        !identity->playerSlot)
        return false;
    const auto* setup = findPlayerSetup(world.setup(), *identity->playerSlot);
    MG_ASSERT(setup && "Controlled hero requires a player setup");
    return !setup->isAi;
}
// 怪物等级加成始终读取入口所选副本。
int32_t monsterLevelBonus(const World& world)
{
    const auto* copy = selectedCopy(world);
    return copy ? copy->addLevel : 0;
}
// 已探索含义是到达过 Process，而非等待胜利动画结束。
bool isRoomVisited(const World& world, int32_t roomId)
{
    const auto& visited = world.ecs().singleton<CopyRunState>().visitedRooms;
    return std::find(visited.begin(), visited.end(), roomId) != visited.end();
}
// 放置身份使用原始配置数组位置，重复配置标识不会合并。
bool isPlacementReleased(const World& world, const RoomPlacement& placement)
{
    const auto& released = world.ecs().singleton<CopyRunState>().releasedPlacements;
    return std::find(released.begin(), released.end(), placement) != released.end();
}
// 只有配置放置实体参与跨房间释放记录，死亡清理与传送拆除不共享入口。
void recordPlacementReleased(World& world, Entity entity)
{
    const auto* component = world.ecs().tryGet<RoomPlacementComponent>(entity);
    if (component && !isPlacementReleased(world, component->placement))
        world.ecs().singleton<CopyRunState>().releasedPlacements.push_back(component->placement);
}
// 限制值只在 Key 分支产生成本；到达过 Process 的目标始终免费。
PortalAdmission queryPortalAdmission(const World& world, const PortalStateComponent& portal, PortalPhase requiredPhase)
{
    const auto& room = world.ecs().singleton<RoomState>();
    if (!room.enabled || !room.victory || room.failure || room.returnToTown ||
        (requiredPhase != PortalPhase::Active && requiredPhase != PortalPhase::Transfer) ||
        portal.phase != requiredPhase || portal.roomId <= 0 ||
        !conf::Config::instance().find<conf::RoomConfig>(portal.roomId))
        return {};
    std::optional<int32_t> cost;
    switch (portal.limit)
    {
    case PortalLimitType::None:
    case PortalLimitType::Idle:
    case PortalLimitType::Active:
    case PortalLimitType::Level:
    case PortalLimitType::Job:
    case PortalLimitType::Close:
    case PortalLimitType::Difficulty:
    case PortalLimitType::Task:
        cost = 0;
        break;
    case PortalLimitType::Key:
        if (portal.limitValue < 0 || world.ecs().singleton<CopyRunState>().portalKeys < 0)
            return {};
        cost = isRoomVisited(world, portal.roomId) ? 0 : portal.limitValue;
        break;
    }
    if (!cost)
        return {};
    if (world.ecs().singleton<CopyRunState>().portalKeys < *cost)
    {
        if (portal.limit == PortalLimitType::Key)
            return {std::nullopt, PortalDenialReason::KeyShortage};
        return {};
    }
    return {cost, std::nullopt};
}
// 直接进房或 PvP 不触发胜利自动拾取。
std::optional<Fixed> autoPickDelay(const WorldSetup& setup)
{
    if (setup.mode != WorldMode::Battle || setup.pvp || setup.copyId == 0)
        return std::nullopt;
    return kPlotSceneAutoPickMs;
}
// 同一次接触可能命中多扇门；失败请求不能留下可被再次捕获的传送阶段。
void cancelPortalTransfers(World& world)
{
    world.ecs().each<PortalStateComponent>([&](Entity entity, PortalStateComponent& state) {
        if (state.phase != PortalPhase::Transfer)
            return;
        state.phase = PortalPhase::Active;
        const auto* row = conf::Config::instance().find<conf::PortalConfig>(state.configId);
        if (!row)
            return;
        if (auto* motion = world.ecs().tryGet<MotionStateComponent>(entity))
            bumpPortalMotion(*motion, portalMotion(*row, PortalPhase::Active),
                             portalLoop(*row, PortalPhase::Active, true));
    });
}
// 换房已完成后才提交已捕获的成本，房间重置不会抹掉此局余额。
void spendTransferKeys(World& world, int32_t cost)
{
    auto& run = world.ecs().singleton<CopyRunState>();
    MG_ASSERT(cost >= 0 && run.portalKeys >= cost && "Transfer requires a validated key cost");
    run.portalKeys -= cost;
}
// 保留首次到达顺序，重访不追加重复记录。
void markRoomVisited(World& world, int32_t roomId)
{
    if (!isRoomVisited(world, roomId))
        world.ecs().singleton<CopyRunState>().visitedRooms.push_back(roomId);
}
// 导演完成请求门控后才能消耗预算。
void consumeRevive(World& world)
{
    MG_ASSERT(canRevive(world) && "Revive requires an available copy budget");
    ++world.ecs().singleton<CopyRunState>().usedRevives;
}
// 普通房间结算后仍计时；Check 过渡与复活等待均停表。
void advanceRunClock(World& world)
{
    const auto& room = world.ecs().singleton<RoomState>();
    const bool counting = room.roomType == mugen::EnumRoomType::Normal ? room.state >= mugen::RoomState::Process
                                                                     : room.state == mugen::RoomState::Process;
    if (!room.reviving && counting)
        world.ecs().singleton<CopyRunState>().elapsedSeconds += world.ecs().singleton<WorldClock>().dtSec;
}

namespace
{
// 初始化本房间的战斗和传送状态。清场限时取自关卡，生存时长取自房间。
void initializeRoom(World& world, RoomState& room, const conf::RoomConfig& config)
{
    const auto* stage = selectedStage(world);
    room.warning        = {};
    room.enabled        = true;
    room.roomId         = config.id;
    room.config         = config;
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
    room.limitSeconds   = {};
    room.pvp            = world.setup().pvp;
    if (room.pvp)
        room.gameSeconds = {};
    room.pvpTimeLimit   = world.setup().pvpTimeLimit;
    room.winnerCamp     = 0;
    room.transferRoom     = 0;
    room.transferToward   = 1;
    room.transferPosition = {};
    room.transferKeyCost  = 0;
    room.autoPickRemainingMs = Fixed::fromInt(-1);
    if (stage && static_cast<mugen::EnumBattleRule>(config.battleRuleType) == mugen::EnumBattleRule::Clear)
        room.limitSeconds = Fixed::fromInt(stage->openTime);
    if (static_cast<mugen::EnumBattleRule>(config.battleRuleType) == mugen::EnumBattleRule::Survive)
        room.limitSeconds = Fixed::fromInt(at(config.battleRuleParam, 0, 0));
}

// 按槽位逐人定位后立即施加入场 Buff，回调完成后再处理下一位。
void placePlayers(World& world, const RoomState& room, const conf::RoomConfig& config,
                  const std::vector<PlayerRoomSpawn>& playerSpawns)
{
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
            transform.position = playerSpawns[index].position;
            transform.towardX  = playerSpawns[index].toward;
            transform.vectorX  = Fixed::fromInt(transform.towardX);
        }
        for (const int32_t id : config.actorBuffIds)
            if (id != -1)
                buff::rules::admit(world, entity, id);
        ++index;
    }
}

// 首次进入按配置排队生成怪物，重访时只重建尚未释放的机械。
void queueInitialMonsters(World& world, const conf::RoomConfig& config)
{
    const bool visited = isRoomVisited(world, config.id);
    for (size_t i = 0; i < config.monsterIds.size(); ++i)
    {
        const auto* row = conf::Config::instance().find<conf::battle::RoleDef>(config.monsterIds[i]);
        if (!row || config.monsterIds[i] <= 0)
            continue;
        std::optional<RoomPlacement> placement;
        if (static_cast<EntityRoleType>(row->roleType) == EntityRoleType::kMachine)
        {
            placement = RoomPlacement{config.id, RoomPlacementKind::Machine, static_cast<uint32_t>(i)};
            if (isPlacementReleased(world, *placement))
                continue;
        }
        else if (visited)
            continue;
        spawnRoomMonster(world, config, config, i, placement);
    }
}
}  // namespace

// 进入战斗房间：定位玩家、生成怪物与房间实体并初始化房间状态机。
void enter(World& world, const conf::RoomConfig& config)
{
    std::vector<PlayerRoomSpawn> playerSpawns;
    std::string spawnError;
    if (!world.setup().pvp && !queryPvePlayerSpawns(world, config, playerSpawns, spawnError))
    {
        MG_LOG_E("Invalid player entry for room {}: {}", config.id, spawnError);
        return;
    }
    enter(world, config, playerSpawns);
}
// 房间提交只消费已准入结果，目标几何不能在拆房后再次失败。
void enter(World& world, const conf::RoomConfig& config, const std::vector<PlayerRoomSpawn>& playerSpawns)
{
    auto& room = world.ecs().singleton<RoomState>();
    MG_ASSERT(!room.enabled && "Room entry requires an inactive room");
    MG_ASSERT((world.setup().pvp || playerSpawns.size() == world.ecs().singleton<PlayerSlots>().entities.size()) &&
              "Room entry requires admitted player placements");
    initializeRoom(world, room, config);
    placePlayers(world, room, config, playerSpawns);
    queueInitialMonsters(world, config);
    // 房间物件先直接装配，之后才兑现入场 Buff 和怪物排入的出生请求。
    load(world, config);
    life::rules::spawnFlush(world, SpawnStage::Room);
    // 出生回调完成后才启动状态队列，首次切换也需等待 30 毫秒。
    room.state = mugen::RoomState::Check;
    room.pending.assign({mugen::RoomState::Init});
    room.recorded.assign({mugen::RoomState::Init});
    room.waitMs = Fixed::fromInt(30);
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
    // 按额外生命药、怪物生命药、能量药的顺序抽取，非正掉率不消耗随机数。
    auto& random = ecs.singleton<RngState>().random;
    const auto& config = conf::Config::instance();
    // 额外生命药使用 Buff 修正后的掉率，不限于怪物。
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

// 只处理死亡状态的角色。PvE 排除非队员，生命恢复留给后续角色状态切换。
void revivePlayers(World& world)
{
    for (const auto& [slot, entity] : world.ecs().singleton<PlayerSlots>().entities)
    {
        if (!world.setup().pvp && !isPartyMember(world, entity))
            continue;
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

}  // namespace room::rules
}  // namespace mugen::sim
