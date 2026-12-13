// [12.1] RoomTransferSystem
// 读：传送门阶段、副本进度、玩家槽位与脚印、目标地图、出生请求与出生事实
// 写：房间与地图入口帧、慢放、保留角色的状态与位置、钥匙余额、下帧换房请求和出生追踪
// 消费：上帧保存在 RoomState 的换房请求
// 产生：进入新房时同步装配实体并产生 SpawnEvent、CueEvent
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/motion/DisplacementRules.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/conf/ReflectedConfig.h"

namespace mugen::sim
{
namespace
{
// 上帧选中的传送目的地与费用，清除房间请求后仍需逐项复核。
struct TransferRequest
{
    int32_t target;      // 目标房间，零表示没有请求。
    FixedVec3 position;  // 门指定的实际落点。
    int32_t toward;      // 到达时的朝向。
    int32_t keyCost;     // 成功进房后应扣的钥匙数。
};

// 请求只用一次，即使没有目标也清空其余字段。
TransferRequest takeTransfer(RoomState& room)
{
    const TransferRequest request{room.transferRoom, room.transferPosition, room.transferToward, room.transferKeyCost};
    room.transferRoom     = 0;
    room.transferPosition = {};
    room.transferToward   = 1;
    room.transferKeyCost  = 0;
    return request;
}

// 同一目标可能有多扇门，落点、朝向和当前准入费用都要与请求一致。
bool matchesTransfer(World& world, const TransferRequest& request)
{
    bool admitted = false;
    world.ecs().each<PortalStateComponent>([&](Entity entity, const PortalStateComponent& state) {
        if (admitted || world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity) ||
            state.roomId != request.target || state.toward != request.toward ||
            state.destination.x != request.position.x || state.destination.y != request.position.y ||
            state.destination.z != request.position.z)
            return;
        const auto admission = room::rules::queryPortalAdmission(world, state, PortalPhase::Transfer);
        admitted = admission.keyCost && *admission.keyCost == request.keyCost;
    });
    return admitted;
}

// 先重置保留角色，再按创建顺序销毁其余实体。进房前必须完成回收。
void leaveRoom(World& world)
{
    std::vector<Entity> removed;
    std::vector<Entity> retained;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        bool keep = false;
        if (identity.kind == SpawnKind::Role)
        {
            const auto* row = conf::Config::instance().find<conf::battle::RoleDef>(identity.configId);
            keep            = identity.playerSlot.has_value() || (row && row->isPassRoom == 1);
        }
        for (const auto& [slot, player] : world.ecs().singleton<PlayerSlots>().entities)
            keep = keep || player == entity;
        (keep ? retained : removed).push_back(entity);
    });
    for (const Entity entity : retained)
    {
        if (auto* state = world.ecs().tryGet<RoleStateComponent>(entity))
        {
            state->state   = RoleStateId::Idle;
            state->prev    = RoleStateId::Idle;
            state->stateMs = {};
            state->jostleDisplacementId = -1;
        }
        if (auto* intent = world.ecs().tryGet<IntentComponent>(entity))
            intent->move = MoveIntent{};
        if (world.ecs().has<DisplacementComponent>(entity))
            displacement::rules::reset(world, entity);
    }
    for (const Entity entity : removed)
        world.ecs().destroy(entity);
    world.ecs().flushDestroyed();
}

// 本帧调试追踪已结束，只补记进房新增的角色和特效。
void traceEntrySpawns(World& world, const EventQueue<SpawnEvent>& spawnEvents, size_t beforeSpawn)
{
    for (size_t i = beforeSpawn; i < spawnEvents.items.size(); ++i)
    {
        const SpawnEvent& event = spawnEvents.items[i];
        if (event.kind != SpawnKind::Role && event.kind != SpawnKind::Effect)
            continue;
        const char* stem = event.kind == SpawnKind::Role ? "role" : "fx";
        world.appendTrace("spawn - " + std::string(stem) + ':' + std::to_string(event.configId) + '#' +
                          std::to_string(event.ordinal));
    }
}

// 只有进房完成后才扣费。入场 Buff 使用入口位置，随后玩家才到达传送落点。
void commitTransfer(World& world, RoomState& room, const conf::RoomConfig& config, int32_t keyCost,
                    MapRegion&& targetRegion, const std::vector<room::rules::PlayerRoomSpawn>& entrySpawns,
                    const std::vector<room::rules::PlayerRoomSpawn>& playerSpawns)
{
    leaveRoom(world);
    // 副本进度和钥匙余额跨房保留。
    room = RoomState{};
    world.ecs().singleton<SlowMotion>() = {};
    auto& region = world.ecs().singleton<MapRegion>();
    region = std::move(targetRegion);

    auto& spawnEvents = world.ecs().singleton<EventQueue<SpawnEvent>>();
    const size_t beforeSpawn = spawnEvents.items.size();
    room::rules::enter(world, config, entrySpawns);
    room::rules::spendTransferKeys(world, keyCost);
    // 同图重入也要更新入口帧，表现层据此区分两次进房。
    region.enteredFrame = world.frame();
    for (const auto& spawn : playerSpawns)
    {
        auto& transform    = world.ecs().get<TransformComponent>(spawn.entity);
        transform.position = spawn.position;
        transform.towardX  = spawn.toward;
        transform.vectorX  = Fixed::fromInt(transform.towardX);
    }
    traceEntrySpawns(world, spawnEvents, beforeSpawn);
}

// 先在临时地图验证全队落点。入口前提错误只报告，门或落点失效则同时取消所有传送。
bool applyTransfer(World& world, RoomState& room, const TransferRequest& request)
{
    const int32_t target = request.target;
    const auto* config = conf::Config::instance().find<conf::RoomConfig>(target);
    const bool valid = config && room.enabled && !world.ecs().singleton<PlayerSlots>().entities.empty() &&
                       world.ecs().singleton<EventQueue<SpawnRequest>>().items.empty();
    if (!valid)
    {
        MG_LOG_E("Invalid room transfer to {}: enabled={}, players={}, pending spawns={}", target, room.enabled,
                 world.ecs().singleton<PlayerSlots>().entities.size(),
                 world.ecs().singleton<EventQueue<SpawnRequest>>().size());
        MG_ASSERT(valid && "Room transfer requires validated admission and an empty spawn queue");
        return false;
    }
    if (!matchesTransfer(world, request))
    {
        room::rules::cancelPortalTransfers(world);
        return false;
    }

    MapRegion targetRegion;
    targetRegion.mapKey = config->mapKey;
    if (!config->mapKey.empty() &&
        !targetRegion.load(config->mapKey.ends_with(".layer") ? config->mapKey
                                                             : "/mugen/map/" + config->mapKey + ".layer"))
    {
        MG_LOG_E("Failed to load target map for room {}", target);
        room::rules::cancelPortalTransfers(world);
        return false;
    }
    std::vector<room::rules::PlayerRoomSpawn> playerSpawns;
    std::string spawnError;
    if (!room::rules::queryTransferPlayerSpawns(world, targetRegion, request.position, request.toward,
                                                 playerSpawns, spawnError))
    {
        MG_LOG_E("Invalid portal arrival for room {}: {}", target, spawnError);
        room::rules::cancelPortalTransfers(world);
        return false;
    }
    auto entrySpawns = playerSpawns;
    // 仅单人 PvE 需要另查房间配置的入口。
    if (!world.setup().pvp && playerSpawns.size() == 1 &&
        !room::rules::queryPvePlayerSpawns(world, *config, entrySpawns, spawnError))
    {
        MG_LOG_E("Invalid player entry for room {}: {}", target, spawnError);
        room::rules::cancelPortalTransfers(world);
        return false;
    }

    commitTransfer(world, room, *config, request.keyCost, std::move(targetRegion), entrySpawns, playerSpawns);
    return true;
}

// 只记下按创建顺序遇到的第一扇获准传送的门，下一帧才执行。
void captureNextTransfer(World& world, RoomState& room)
{
    world.ecs().each<PortalStateComponent>([&](Entity entity, const PortalStateComponent& state) {
        if (room.transferRoom != 0 || world.ecs().has<DespawningComponent>(entity) ||
            world.ecs().has<InactiveComponent>(entity))
            return;
        const auto admission = room::rules::queryPortalAdmission(world, state, PortalPhase::Transfer);
        if (!admission.keyCost)
            return;
        room.transferRoom     = state.roomId;
        room.transferPosition = state.destination;
        room.transferToward   = state.toward;
        room.transferKeyCost  = *admission.keyCost;
    });
}
}  // namespace

// 失败时结束本帧换房处理，不能立即重新采集同一批门。
void runRoomTransfer(World& world)
{
    auto& room = world.ecs().singleton<RoomState>();
    const auto request = takeTransfer(room);
    if (request.target != 0 && !applyTransfer(world, room, request))
        return;
    captureNextTransfer(world, room);
}
}  // namespace mugen::sim
