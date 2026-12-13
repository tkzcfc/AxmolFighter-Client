#pragma once

#include "doctest.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/World.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomSpawnRules.h"

#include <algorithm>
#include <limits>

namespace mugen::test
{

inline int32_t firstPortalConfigId()
{
    const auto& portals = conf::Config::instance().table<conf::PortalConfig>();
    const auto found = std::find_if(portals.begin(), portals.end(), [](const auto& row) { return row.id > 0; });
    REQUIRE(found != portals.end());
    return found->id;
}

// 播种已准入的 Transfer 门和匹配请求。这是边界夹具，不是击杀清场后的自然接触证明。
inline void admitTransferRequest(sim::World& world, int32_t destRoom, const FixedVec3& destination = {},
                                 int32_t toward = 1)
{
    const int32_t target = destRoom;
    const int32_t facing = toward < 0 ? -1 : 1;
    const FixedVec3 arrival = destination;
    const int32_t portalId = firstPortalConfigId();
    sim::TransformComponent transform;
    const Entity portal = sim::room::rules::spawnPortal(world, portalId, transform, target, facing,
                                                        PortalLimitType::None, 0, arrival);
    REQUIRE(portal.value != 0);
    world.ecs().get<sim::PortalStateComponent>(portal).phase = sim::PortalPhase::Transfer;
    const sim::PortalStateComponent admitted = world.ecs().get<sim::PortalStateComponent>(portal);
    auto& room = world.ecs().singleton<sim::RoomState>();
    room.victory = true;
    REQUIRE(room.enabled);
    REQUIRE_FALSE(room.failure);
    REQUIRE_FALSE(room.returnToTown);
    REQUIRE(world.ecs().singleton<EventQueue<sim::SpawnRequest>>().items.empty());
    const auto admission = sim::room::rules::queryPortalAdmission(world, admitted, sim::PortalPhase::Transfer);
    REQUIRE(admission.keyCost);
    REQUIRE(*admission.keyCost == 0);
    REQUIRE_FALSE(admission.denial);
    room.transferRoom = target;
    room.transferPosition = arrival;
    room.transferToward = facing;
    room.transferKeyCost = *admission.keyCost;
}

// 缺失目标只落在门上；准入查询拒绝后完整帧不得写请求或拆房。
inline Entity seedRejectedMissingDestination(sim::World& world)
{
    const int32_t missing = std::numeric_limits<int32_t>::max();
    const int32_t portalId = firstPortalConfigId();
    sim::TransformComponent transform;
    const Entity portal = sim::room::rules::spawnPortal(world, portalId, transform, missing, 1,
                                                        PortalLimitType::None, 0, {});
    REQUIRE(portal.value != 0);
    world.ecs().get<sim::PortalStateComponent>(portal).phase = sim::PortalPhase::Transfer;
    const sim::PortalStateComponent rejected = world.ecs().get<sim::PortalStateComponent>(portal);
    auto& room = world.ecs().singleton<sim::RoomState>();
    room.victory = true;
    REQUIRE(room.enabled);
    REQUIRE_FALSE(room.failure);
    REQUIRE_FALSE(room.returnToTown);
    const auto admission = sim::room::rules::queryPortalAdmission(world, rejected, sim::PortalPhase::Transfer);
    REQUIRE_FALSE(admission.keyCost);
    REQUIRE_FALSE(admission.denial);
    REQUIRE(room.transferRoom == 0);
    REQUIRE(world.ecs().singleton<EventQueue<sim::SpawnRequest>>().items.empty());
    return portal;
}

}  // namespace mugen::test
