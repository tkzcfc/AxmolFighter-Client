// [12.1] RoomTransferSystem
// 读：`RoomState` 换房请求、`PortalStateComponent`(Transfer 阶段)、`CopyRunState`、目标地图与角色脚印
// 写：整个世界（保留玩家与跨房角色）、`RoomState`(换房请求)、房间规则拥有的钥匙余额
// 消费：—
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/motion/DisplacementRules.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/conf/ReflectedConfig.h"

namespace mugen::sim
{
// 系统 RoomTransferSystem：12.1 行，见 DESIGN.md §3.2。按传送门请求回收旧房间并进入新房间。
void runRoomTransfer(World& world)
{
    auto& room = world.ecs().singleton<RoomState>();
    // 消费上一帧写入的换房请求。传送门进入 Transfer 阶段由 InteractSystem 写入，本系统在下一帧读到，
    // 复刻旧实现「Portal 组更新先于碰撞」造成的一帧延迟。
    const int32_t target = room.transferRoom;
    const FixedVec3 position = room.transferPosition;
    const int32_t toward = room.transferToward;
    const int32_t keyCost = room.transferKeyCost;
    room.transferRoom = 0;
    room.transferPosition = {};
    room.transferToward = 1;
    room.transferKeyCost = 0;
    if (target != 0)
    {
        const auto* config = conf::Config::instance().find<conf::RoomConfig>(target);
        const bool valid = config && room.enabled && !world.ecs().singleton<PlayerSlots>().entities.empty() &&
                           world.ecs().singleton<EventQueue<SpawnRequest>>().items.empty();
        if (!valid)
        {
            MG_LOG_E("Invalid room transfer to {}: enabled={}, players={}, pending spawns={}", target, room.enabled,
                     world.ecs().singleton<PlayerSlots>().entities.size(),
                     world.ecs().singleton<EventQueue<SpawnRequest>>().size());
            MG_ASSERT(valid && "Room transfer requires validated admission and an empty spawn queue");
            return;
        }

        // 请求与仍在传送中的门相符，且当前房间、目标和余额仍准入，才能拆除旧房间。
        bool admitted = false;
        world.ecs().each<PortalStateComponent>([&](Entity entity, const PortalStateComponent& state) {
            if (admitted || world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity) ||
                state.roomId != target || state.toward != toward || state.destination.x != position.x ||
                state.destination.y != position.y || state.destination.z != position.z)
                return;
            const auto admission = room::rules::queryPortalAdmission(world, state, PortalPhase::Transfer);
            admitted = admission.keyCost && *admission.keyCost == keyCost;
        });
        if (!admitted)
        {
            room::rules::cancelPortalTransfers(world);
            return;
        }

        // 先在临时地图上准入实际传送目的地；失败只取消请求，不拆房或扣钥匙。
        MapRegion targetRegion;
        targetRegion.mapKey = config->mapKey;
        if (!config->mapKey.empty() &&
            !targetRegion.load(config->mapKey.ends_with(".layer") ? config->mapKey : "/mugen/map/" + config->mapKey + ".layer"))
        {
            MG_LOG_E("Failed to load target map for room {}", target);
            room::rules::cancelPortalTransfers(world);
            return;
        }
        std::vector<room::rules::PlayerRoomSpawn> playerSpawns;
        std::string spawnError;
        if (!room::rules::queryTransferPlayerSpawns(world, targetRegion, position, toward, playerSpawns, spawnError))
        {
            MG_LOG_E("Invalid portal arrival for room {}: {}", target, spawnError);
            room::rules::cancelPortalTransfers(world);
            return;
        }
        auto entrySpawns = playerSpawns;
        // 单人保留旧顺序：先在作者入口应用出生效果，再赋传送目的地。
        if (!world.setup().pvp && playerSpawns.size() == 1 &&
            !room::rules::queryPvePlayerSpawns(world, *config, entrySpawns, spawnError))
        {
            MG_LOG_E("Invalid player entry for room {}: {}", target, spawnError);
            room::rules::cancelPortalTransfers(world);
            return;
        }

        // 保留玩家与跨房角色，其余实体回收。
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

        // 跨房间事实由独立单例保存，房间重置无需搬运。
        room = RoomState{};
        world.ecs().singleton<SlowMotion>() = {};
        auto& region = world.ecs().singleton<MapRegion>();
        region = std::move(targetRegion);

        auto& spawnEvents = world.ecs().singleton<EventQueue<SpawnEvent>>();
        const size_t beforeSpawn = spawnEvents.items.size();
        room::rules::enter(world, *config, entrySpawns);
        room::rules::spendTransferKeys(world, keyCost);
        region.enteredFrame = world.frame();
        for (const auto& spawn : playerSpawns)
        {
            auto& transform    = world.ecs().get<TransformComponent>(spawn.entity);
            transform.position = spawn.position;
            transform.towardX  = spawn.toward;
            transform.vectorX  = Fixed::fromInt(transform.towardX);
        }
        // 本系统晚于 DebugSink（P11），换房新生成的角色补发 spawn 追踪行，供摘要导出。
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
    // 本帧进入 Transfer 阶段的传送门写入下一帧的换房请求（对齐旧实现一帧延迟）。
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
}  // namespace mugen::sim
