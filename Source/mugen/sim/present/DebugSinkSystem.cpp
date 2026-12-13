// [11.2] DebugSinkSystem
// 读：实体身份、变换、WorldClock 的帧时长
// 写：World 的本帧追踪行，进入本系统时清空
// 消费：只读施法、出生、命中、生命、顿帧、Buff、位移、死亡、死亡完成和房间事实
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"

namespace mugen::sim
{
namespace
{
// 实体语义键：role:<configId>#<ordinal> 或 fx:<configId>#<ordinal>。
std::string entityKey(World& world, Entity entity)
{
    if (entity.value == 0)
        return "-";
    const auto& identity = world.ecs().get<IdentityComponent>(entity);
    const char* stem     = identity.kind == SpawnKind::Effect ? "fx" : "role";
    return std::string(stem) + ':' + std::to_string(identity.configId) + '#' +
           std::to_string(identity.ordinal);
}
// 位置以千分之一为单位，负数也向下取整。
int64_t toMilli(Fixed value)
{
    const int64_t scaled = value.raw * 1000;
    int64_t result       = scaled / Fixed::kOne;
    if (scaled % Fixed::kOne != 0 && scaled < 0)
        --result;
    return result;
}
// 命中结果文本。
const char* hitResultName(HitResult result)
{
    switch (result)
    {
    case HitResult::Hit:
        return "hit";
    case HitResult::Evade:
        return "evade";
    case HitResult::Miss:
        return "miss";
    case HitResult::NoDamage:
        return "none";
    }
    return "hit";
}
// 顿帧帧数 = ceil(freezeMs / dtMs)。
int32_t stopFrames(Fixed freezeMs, Fixed dtMs)
{
    return static_cast<int32_t>((freezeMs.raw + dtMs.raw - 1) / dtMs.raw);
}
}  // namespace

// 按事实类别输出追踪，位移终点取此时位置，包含后续跟随造成的移动。
void runDebugSink(World& world)
{
    world.clearTraceLines();
    auto& ecs        = world.ecs();
    const Fixed dtMs = ecs.singleton<WorldClock>().dtMs;
    for (const CastEvent& event : ecs.singleton<EventQueue<CastEvent>>().items)
    {
        const std::string key = entityKey(world, event.entity);
        if (event.phase == CastPhase::Began)
            world.appendTrace("cast " + key + ' ' + std::to_string(event.skillId) + ' ' + skillEntryName(event.slot));
        else if (event.phase == CastPhase::Ended)
            world.appendTrace("castend " + key + ' ' + std::to_string(event.skillId));
        else if (event.phase == CastPhase::Cancelled)
            world.appendTrace("castend " + key + ' ' + std::to_string(event.skillId));
    }
    for (const SpawnEvent& event : ecs.singleton<EventQueue<SpawnEvent>>().items)
    {
        const std::string owner = entityKey(world, event.owner);
        const std::string key   = entityKey(world, event.entity);
        const auto& identity    = ecs.get<IdentityComponent>(event.entity);
        if (event.kind == SpawnKind::Effect || event.kind == SpawnKind::Role)
            if (identity.born.frame != 0)
                world.appendTrace("spawn " + owner + ' ' + key);
    }
    for (const HitEvent& event : ecs.singleton<EventQueue<HitEvent>>().items)
    {
        const std::string effect   = entityKey(world, event.effect);
        const std::string target   = entityKey(world, event.target);
        const std::string attacker = entityKey(world, event.attacker);
        world.appendTrace("hit " + effect + ' ' + target + ' ' + std::to_string(event.hitDefId) + ' ' +
                          hitResultName(event.result));
        if (event.result == HitResult::Hit)
            world.appendTrace("dmg " + attacker + ' ' + target + ' ' + std::to_string(event.effectId) + ' ' +
                              std::to_string(event.damage.toInt()) + ' ' + (event.critical ? '1' : '0'));
    }
    for (const HpEvent& event : ecs.singleton<EventQueue<HpEvent>>().items)
    {
        if (event.cause == HpCause::Hit)
            continue;
        const std::string key = entityKey(world, event.entity);
        const char* reason = "other";
        if (event.cause == HpCause::Dot)
            reason = "dot";
        else if (event.cause == HpCause::Heal)
            reason = "heal";
        else if (event.cause == HpCause::Shield)
            reason = "shield";
        world.appendTrace("hp " + key + ' ' + std::to_string(event.delta.toInt()) + ' ' + reason);
    }
    for (const HitStopEvent& event : ecs.singleton<EventQueue<HitStopEvent>>().items)
        world.appendTrace("stop " + entityKey(world, event.entity) + ' ' +
                          std::to_string(stopFrames(event.freezeMs, dtMs)));
    for (const BuffEvent& event : ecs.singleton<EventQueue<BuffEvent>>().items)
    {
        const std::string key = entityKey(world, event.entity);
        if (event.phase == BuffPhase::Added)
            world.appendTrace("buff + " + key + ' ' + std::to_string(event.buffId));
        else if (event.phase == BuffPhase::Removed)
            world.appendTrace("buff - " + key + ' ' + std::to_string(event.buffId));
    }
    for (const DisplacementEvent& event : ecs.singleton<EventQueue<DisplacementEvent>>().items)
    {
        if (!ecs.alive(event.entity))
            continue;
        const std::string key = entityKey(world, event.entity);
        if (event.phase == DispPhase::Began)
            world.appendTrace("disp+ " + key + ' ' + std::to_string(event.curveId));
        else
        {
            const auto& pos = ecs.get<TransformComponent>(event.entity).position;
            world.appendTrace("disp- " + key + ' ' + std::to_string(event.curveId) + ' ' +
                              std::to_string(toMilli(pos.x)) + ' ' + std::to_string(toMilli(pos.y)) + ' ' +
                              std::to_string(toMilli(pos.z)));
        }
    }
    for (const DeathEvent& event : ecs.singleton<EventQueue<DeathEvent>>().items)
        world.appendTrace("death " + entityKey(world, event.entity));
    for (const DeathCompletedEvent& event : ecs.singleton<EventQueue<DeathCompletedEvent>>().items)
        world.appendTrace("deathcompleted " + entityKey(world, event.entity));
    for (const RoomEvent& event : ecs.singleton<EventQueue<RoomEvent>>().items)
    {
        switch (event.kind)
        {
        case RoomEventKind::StateChanged:
            world.appendTrace("roomstate " + std::to_string(event.payload));
            break;
        case RoomEventKind::Victory:
            world.appendTrace("victory " + std::to_string(event.payload));
            break;
        case RoomEventKind::Failure:
            world.appendTrace("failure " + std::to_string(event.payload));
            break;
        case RoomEventKind::Warning:
            world.appendTrace("warning " + std::to_string(event.payload));
            break;
        case RoomEventKind::PvpEnded:
            break;
        case RoomEventKind::PortalDenied:
            world.appendTrace("portaldenied " + std::to_string(event.payload));
            break;
        case RoomEventKind::RoomEntered:
            world.appendTrace("roomentered " + std::to_string(event.payload));
            break;
        }
    }
}
}  // namespace mugen::sim
