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
#include <algorithm>
#include <limits>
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
// 接纳 Collect 后重播收集动作，并清除上一轮动画尾段状态。
void resetCollectGoodsMotion(MotionStateComponent& motion)
{
    motion.motionName         = "death";
    motion.entryId.clear();
    motion.timeMs             = {};
    motion.rate               = Fixed::fromInt(1);
    motion.loop               = false;
    motion.playing            = true;
    motion.completedLoops     = 0;
    motion.completedThisFrame = false;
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

namespace
{
using room::rules::PlayerRoomSpawn;
// 单一矩形必须容纳整个脚印，避免跨越不连通区域或把墙外坐标夹回地图。
bool queryPlayerFormation(const World& world, const MapRegion& region, const std::vector<FixedVec3>& positions,
                          const std::vector<int32_t>& facings, std::vector<PlayerRoomSpawn>& spawns,
                          std::string& error)
{
    spawns.clear();
    error.clear();
    const auto& slots = world.ecs().singleton<PlayerSlots>().entities;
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
    Fixed spacingX, spacingZ;
    for (const auto& [slot, entity] : slots)
    {
        (void)slot;
        const auto& body = world.ecs().get<HitboxesComponent>(entity);
        if (body.radius <= Fixed{} || body.depth < Fixed{})
        {
            error = "PvE entry requires positive role radius and nonnegative depth";
            return false;
        }
        spacingX = std::max(spacingX, body.radius * Fixed::fromInt(2));
        spacingZ = std::max(spacingZ, std::max(body.radius * Fixed::fromInt(2), body.depth));
    }
    // 一单位间隙保证不同体型的脚印也不重叠；不消耗 RNG。
    spacingX += Fixed::fromInt(1);
    spacingZ += Fixed::fromInt(1);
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
        // 生成队形只使用包含原锚点的矩形，不能把队员放到隔墙另一侧。
        const auto fits = [&](const FixedVec3& position) {
            for (const auto& range : ranges)
                if (anchor.x >= range.x && anchor.x <= range.x + range.width &&
                    anchor.z >= range.y && anchor.z <= range.y + range.height &&
                    position.x - body.radius >= range.x && position.x + body.radius <= range.x + range.width &&
                    position.z - halfDepth >= range.y && position.z + halfDepth <= range.y + range.height)
                    return true;
            return false;
        };
        FixedVec3 position = anchor;
        bool placed = fits(position);
        if (anchors == 1 && index > 0)
        {
            placed = false;
            // 槽位升序占位；方环从朝向侧向内展开，再沿纵深升序扫描。
            const int32_t reach = static_cast<int32_t>(slots.size());
            for (int32_t ring = 1; ring <= reach && !placed; ++ring)
                for (int32_t x = ring; x >= -ring && !placed; --x)
                    for (int32_t z = -ring; z <= ring && !placed; ++z)
                    {
                        if (x != ring && x != -ring && z != ring && z != -ring)
                            continue;
                        const FixedVec3 candidate{anchor.x + spacingX * Fixed::fromInt(x * toward), anchor.y,
                                                 anchor.z + spacingZ * Fixed::fromInt(z)};
                        const bool occupied = std::any_of(result.begin(), result.end(), [&](const PlayerRoomSpawn& spawn) {
                            return spawn.position.x == candidate.x && spawn.position.z == candidate.z;
                        });
                        if (!occupied && fits(candidate))
                        {
                            position = candidate;
                            placed = true;
                        }
                    }
        }
        if (!placed)
        {
            error = "PvE entry cannot fit the role footprint around its authored anchor";
            return false;
        }
        if (anchors > 1 && std::any_of(result.begin(), result.end(), [&](const PlayerRoomSpawn& spawn) {
                return spawn.position.x == position.x && spawn.position.z == position.z;
            }))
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
// 传送目的地替代目标房间初始入口，保留高度和原朝向归一化语义。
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
// 收集锁、放置、钥匙和共同表现共用一次准入。
bool acceptGoodsCollect(World& world, Entity goods, Entity collector, const conf::GoodsConfig& config,
                        GoodsCollectMode mode)
{
    auto& state = world.ecs().get<GoodsStateComponent>(goods);
    if (state.phase != GoodsPhase::Idle && !(mode == GoodsCollectMode::Automatic && state.phase == GoodsPhase::Spurt))
        return false;
    auto& run = world.ecs().singleton<CopyRunState>();
    const int64_t balance = static_cast<int64_t>(run.portalKeys) + config.portalKey;
    if (config.portalKey < 0 || run.portalKeys < 0 || balance > std::numeric_limits<int32_t>::max())
    {
        MG_LOG_E("Cannot collect goods {}: portal key balance {} plus grant {} is not representable", config.id,
                 run.portalKeys, config.portalKey);
        return false;
    }
    state.phase = GoodsPhase::Collect;
    state.collector = collector;
    recordPlacementReleased(world, goods);
    run.portalKeys = static_cast<int32_t>(balance);
    resetCollectGoodsMotion(world.ecs().get<MotionStateComponent>(goods));
    if (config.soundPick > 0)
    {
        CueEvent event;
        event.entity = goods;
        event.kind   = CueKind::Sound;
        event.id     = config.soundPick;
        world.ecs().singleton<EventQueue<CueEvent>>().push(event);
    }
    return true;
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
// 只有带有副本选择的非 PvP 战斗使用 PlotScene 自动拾取期限。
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

    // PvE 使用预验证的共享队形或完整作者位置；PvP 保留原阵营出生规则。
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

    // 到达过 Process 的房间只重建尚未释放的配置机关。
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

    load(world, config);
    // 元数据随每个请求装配，保留的跨房间角色不参与重新装配。
    life::rules::spawnFlush(world, SpawnStage::Room);
    // 初始化状态机：下一帧开始按 30ms 间隔依次推进 Init → Ready → Enter → ReadySpine → Tip → Process。
    room.state = mugen::RoomState::Check;
    room.pending.assign({mugen::RoomState::Init});
    room.recorded.assign({mugen::RoomState::Init});
    room.waitMs = Fixed::fromInt(30);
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

// PvE 共用一次预算复活全部已死亡队员；PvP 保持原槽位规则。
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
