// [9.1] DeathSystem
// 读：角色身份、生命、状态、霸体、位置、召唤寿命、变身组、受击、动作、休眠与回收标记、掉落表
// 写：`HealthComponent`、`RoleStateComponent`、`DespawningComponent`、掉落随机状态
// 消费：`DeathRequest`
// 产生：`DeathEvent`、`DeathCompletedEvent`、`SpawnRequest`（KO、死亡特效与掉落）、`DespawnRequest`，同步通知召唤物死亡
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/ReflectedConfig.h"

namespace mugen::sim
{
namespace
{
// 空中霸体只推迟普通死亡。受击状态和寿命已到期的召唤物直接采纳请求。
bool shouldDelayDeath(const World& world, Entity entity, const RoleStateComponent& state)
{
    const auto& ecs = world.ecs();
    const bool superArmor = ecs.has<StatusFlagsComponent>(entity) &&
                            ecs.get<StatusFlagsComponent>(entity).active(mugen::ExtraState::SuperArmor);
    const bool grounded = ecs.get<TransformComponent>(entity).position.y == Fixed{};
    return superArmor && !grounded && !role::isHitState(state.state) &&
           !health::rules::isExpiredTimedSummon(world, entity);
}

// 同组形态共享死亡请求与击杀者，已采纳的成员保留原记录。
void acceptDeathRequest(World& world, Entity entity, Entity killer)
{
    auto& state          = world.ecs().get<RoleStateComponent>(entity);
    state.deathRequested = true;
    state.deathKiller    = killer;
    if (world.ecs().has<TransformLinkComponent>(entity))
    {
        const auto members = world.ecs().get<TransformLinkComponent>(entity).members;
        for (const Entity member : members)
        {
            if (member.value == entity.value || !world.ecs().alive(member) ||
                world.ecs().has<DespawningComponent>(member) || !world.ecs().has<RoleStateComponent>(member))
                continue;
            auto& other = world.ecs().get<RoleStateComponent>(member);
            if (other.deathRequested)
                continue;
            other.deathRequested = true;
            other.deathKiller    = killer;
            if (world.ecs().has<HealthComponent>(member))
                world.ecs().get<HealthComponent>(member).dead = true;
        }
    }
    // 采纳时只为当前形态请求 KO 特效，不等死亡动作开始。
    const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(
        world.ecs().get<IdentityComponent>(entity).configId);
    if (role && role->koEffectId > 0)
        effect::rules::spawnFromRole(world, entity, role->koEffectId, {});
}

// 暂缓期间请求仍会出队，保留击杀者供后续扫描使用。
void processDeathRequest(World& world, const DeathRequest& request)
{
    auto& ecs = world.ecs();
    const Entity entity = request.entity;
    if (!ecs.alive(entity) || !ecs.has<RoleStateComponent>(entity))
        return;
    auto& state = ecs.get<RoleStateComponent>(entity);
    if (state.deathRequested)
        return;
    if (shouldDelayDeath(world, entity, state))
    {
        state.deathKiller = request.killer;
        if (ecs.has<HealthComponent>(entity))
            ecs.get<HealthComponent>(entity).dead = true;
        return;
    }
    acceptDeathRequest(world, entity, request.killer);
}

// 受击期间暂不宣布。先记录死亡事实，再同步通知召唤物的死亡回调。
void announceDeath(World& world, Entity entity, RoleStateComponent& state)
{
    if (state.deathAnnounced)
        return;
    state.deathAnnounced = true;
    DeathEvent deathEvent;
    deathEvent.entity = entity;
    deathEvent.killer = state.deathKiller;
    world.ecs().singleton<EventQueue<DeathEvent>>().push(deathEvent);
    buff::rules::notifySummonDeath(world, entity);
}

// 位移编号 -1 和 0 均无需等待。死亡状态持续时间恰好达到毫秒阈值时仍未完成。
bool deathActionFinished(const RoleStateComponent& state, const HitStateComponent& hit, const MotionStateComponent& motion)
{
    const int32_t deathDisplacement = hit.displacementId;
    const bool noDisplacement = deathDisplacement == -1 || deathDisplacement == 0;
    const bool deathBody = motion.motionName == role::motionName(RoleStateId::Death);
    return deathBody && hit.animationEnd && (noDisplacement || hit.displacementEnd) &&
           state.stateMs > Fixed::fromInt(conf::kRoleDeathTime);
}

// 完成事实只发一次。按角色类型保留英雄，与是否占用玩家槽位无关。
void completeDeath(World& world, Entity entity, RoleStateComponent& state, const IdentityComponent& identity)
{
    state.deathCompleted = true;
    world.ecs().singleton<EventQueue<DeathCompletedEvent>>().push({entity, state.deathKiller});
    if (identity.roleType == EntityRoleType::kHero)
        return;
    const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(identity.configId);
    if (role && role->deathEffectId > 0)
        effect::rules::spawnFromRole(world, entity, role->deathEffectId, {});
    room::rules::drop(world, entity);
    world.ecs().add(entity, DespawningComponent{});
    world.ecs().singleton<EventQueue<DespawnRequest>>().push({entity, DespawnReason::DeathEnd});
}
}  // namespace

// 先处理显式请求，再补采纳已死亡的角色，最后按创建顺序分别判断宣布与完成。
void runDeath(World& world)
{
    auto& requests = world.ecs().singleton<EventQueue<DeathRequest>>().items;
    for (const DeathRequest& request : requests)
        processDeathRequest(world, request);
    requests.clear();

    world.ecs().each<HealthComponent, RoleStateComponent>(
        [&](Entity entity, const HealthComponent& health, RoleStateComponent& state) {
            if (!health.dead || state.deathRequested || world.ecs().has<DespawningComponent>(entity) ||
                world.ecs().has<InactiveComponent>(entity))
                return;
            if (shouldDelayDeath(world, entity, state))
                return;
            acceptDeathRequest(world, entity, state.deathKiller);
        });

    world.ecs().each<RoleStateComponent, HitStateComponent, IdentityComponent, MotionStateComponent>(
        [&](Entity entity, RoleStateComponent& state, const HitStateComponent& hit, const IdentityComponent& identity,
            const MotionStateComponent& motion) {
            if (world.ecs().has<DespawningComponent>(entity))
                return;
            // 非受击角色可以先宣布，再等待状态机切入死亡动作。
            if (state.deathRequested && !state.deathAnnounced &&
                (state.state == RoleStateId::Death || !role::isHitState(state.state)))
                announceDeath(world, entity, state);
            if (state.state != RoleStateId::Death || state.deathCompleted)
                return;
            if (deathActionFinished(state, hit, motion))
                completeDeath(world, entity, state, identity);
        });
}
}  // namespace mugen::sim
