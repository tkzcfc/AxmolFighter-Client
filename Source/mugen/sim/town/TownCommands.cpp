#include "mugen/sim/World.h"
#include "mugen/sim/town/TownCommands.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/battle/RoleDef.h"

namespace mugen::sim::town
{
namespace
{
// 立即装配一个城镇角色。
Entity materializeTownRole(World& world, int32_t roleId, int32_t level, const FixedVec3& position, int32_t towardX,
                           std::optional<uint32_t> playerSlot)
{
    SpawnRequest request;
    request.kind          = SpawnKind::Role;
    request.configId      = roleId;
    request.level         = level;
    request.position      = position;
    request.towardX       = towardX == -1 ? -1 : 1;
    request.hasPlayerSlot = playerSlot.has_value();
    request.playerSlot    = playerSlot.value_or(0);
    if (const auto* row = conf::Config::instance().find<conf::battle::RoleDef>(roleId))
        request.camp = row->monsterCamps;
    return life::rules::materialize(world, request, SpawnStage::RoleTimeline);
}

}
// 立即生成城镇可控角色并返回实体。
Entity spawnTownRole(World& world, int32_t roleId, int32_t level, const FixedVec3& position, int32_t towardX,
                     std::optional<uint32_t> playerSlot)
{
    return materializeTownRole(world, roleId, level, position, towardX, playerSlot);
}

// 立即生成城镇远端木偶并返回实体。
Entity spawnTownPuppet(World& world, int32_t roleId, const FixedVec3& position, int32_t towardX)
{
    return materializeTownRole(world, roleId, 1, position, towardX, std::nullopt);
}

// 立即生成城镇常开传送门并返回实体。
Entity spawnTownPortal(World& world, int32_t portalId, const FixedVec3& position)
{
    const auto* row = conf::Config::instance().find<conf::PortalConfig>(portalId);
    if (!row || portalId <= 0)
        return {};
    TransformComponent transform;
    transform.position = position;
    const Entity entity = room::rules::spawnPortal(world, portalId, transform, 0, 1, PortalLimitType::None, 0, {});
    if (entity.value == 0)
        return {};
    world.ecs().get<PortalStateComponent>(entity).phase = PortalPhase::Active;
    auto& motion      = world.ecs().get<MotionStateComponent>(entity);
    motion.motionName = room::rules::portalMotion(*row, PortalPhase::Active);
    motion.loop       = room::rules::portalLoop(*row, PortalPhase::Active, true);
    motion.playing    = true;
    return entity;
}

// 从玩家槽位移除并销毁城镇实体。
void destroyTownEntity(World& world, Entity entity)
{
    auto& slots = world.ecs().singleton<PlayerSlots>().entities;
    for (auto it = slots.begin(); it != slots.end();)
    {
        if (it->second == entity)
            it = slots.erase(it);
        else
            ++it;
    }
    world.ecs().destroy(entity);
    world.ecs().flushDestroyed();
}

// 写入城镇实体世界坐标。
void setTownEntityPosition(World& world, Entity entity, const FixedVec3& position)
{
    if (!world.ecs().alive(entity))
        return;
    if (auto* transform = world.ecs().tryGet<TransformComponent>(entity))
        transform->position = position;
}
}
