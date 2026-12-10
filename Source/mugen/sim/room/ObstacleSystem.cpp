// [8.2] ObstacleSystem
// 读：`ContactEvent`(特效→障碍、角色↔障碍)、命中配置、动作与位移完成状态
// 写：`ObstacleStateComponent`、`HitTrackerComponent`、`MotionStateComponent`、`TransformComponent`(推回)、房间规则拥有的放置释放事实
// 消费：`ContactEvent`
// 产生：`DespawnRequest`、`SpawnRequest`(死亡特效、掉落)
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/anim/HitboxRules.h"
#include "mugen/sim/combat/CombatRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include <algorithm>
#include <vector>

namespace mugen::sim
{
namespace
{
// 障碍只允许我方特效命中；共用角色命中的次数与目标记录，但不进入角色生命门控。
bool obstacleHit(World& world, Entity obstacle, Entity effect, combat::rules::HitContext& ctx)
{
    auto& ecs = world.ecs();
    const auto& info = ecs.get<EffectInfoComponent>(effect);
    if (!ecs.alive(info.owner))
        return false;
    const auto* owner = ecs.tryGet<IdentityComponent>(info.owner);
    if (!owner || (owner->camp != EntityCamp::Our && owner->camp != EntityCamp::OurFriend))
        return false;
    const auto* effectRow = conf::Config::instance().find<conf::battle::EffectDef>(info.configId);
    if (!effectRow || effectRow->hitId <= 0)
        return false;
    const auto* hit = conf::Config::instance().find<conf::battle::HitDef>(effectRow->hitId);
    if (!hit)
        return false;
    const auto& tracker = ecs.get<HitTrackerComponent>(effect);
    // Combat 先提交的本帧间隔不能阻断同帧障碍命中；PauseTick 每帧先清零 hitCount。
    if ((tracker.hitInterval > Fixed{} && tracker.hitCount == 0) ||
        (hit->hitCounts != -1 && tracker.hitCount >= hit->hitCounts))
        return false;
    if (hit->hitInterval == -1)
    {
        if (std::find(tracker.hitTargets.begin(), tracker.hitTargets.end(), obstacle) != tracker.hitTargets.end())
            return false;
        if (hit->hitCounts != -1 && static_cast<int32_t>(tracker.hitTargets.size()) >= hit->hitCounts)
            return false;
    }
    ctx.effect = effect;
    ctx.target = obstacle;
    ctx.hit    = hit;
    return true;
}
// 中立特效与中立障碍不进入通用敌对掩码碰撞；在此补采样框重叠，仍由同一命中入口结算。
// 已有接触（包括 End）不补发，避免同帧重复扣减；出生帧规则与 CollisionSystem 一致。
void appendObstacleContacts(World& world, std::vector<ContactEvent>& contacts)
{
    auto& ecs = world.ecs();
    ecs.each<EffectInfoComponent, IdentityComponent, HitboxesComponent>(
        [&](Entity effect, const EffectInfoComponent&, const IdentityComponent& identity, const HitboxesComponent& boxes) {
            if (identity.born.frame == world.frame() || boxes.attack.empty() || ecs.has<DespawningComponent>(effect) ||
                ecs.has<InactiveComponent>(effect))
                return;
            ecs.each<ObstacleStateComponent, IdentityComponent, HitboxesComponent>(
                [&](Entity obstacle, const ObstacleStateComponent& state, const IdentityComponent& target,
                    const HitboxesComponent& wall) {
                    if (target.born.frame == world.frame() || state.hits == 0 || state.deathStarted ||
                        ecs.has<DespawningComponent>(obstacle) || ecs.has<InactiveComponent>(obstacle))
                        return;
                    const bool alreadyContacted = std::any_of(contacts.begin(), contacts.end(), [&](const ContactEvent& contact) {
                        return (contact.a == effect && contact.b == obstacle) ||
                               (contact.a == obstacle && contact.b == effect);
                    });
                    if (alreadyContacted)
                        return;
                    combat::rules::HitContext ctx;
                    if (!obstacleHit(world, obstacle, effect, ctx))
                        return;
                    for (const auto& attack : boxes.attack)
                        for (const auto& damage : wall.damage)
                        {
                            FixedVec3 point;
                            if (worldBoxesOverlap(attack, damage, &point))
                            {
                                contacts.push_back({effect, obstacle, ContactPhase::Continue, point});
                                return;
                            }
                        }
                });
        });
}
// 死亡动作从头播放；普通命中不创建额外死亡位移，只等待已有位移结束。
void beginDeath(World& world, Entity obstacle, ObstacleStateComponent& state, MotionStateComponent& motion)
{
    state.deathStarted = true;
    state.timeMs      = {};
    const auto* displacement = world.ecs().tryGet<DisplacementComponent>(obstacle);
    state.displacementEnd = !displacement || displacement->curveId == -1 || displacement->brake || displacement->lie;
    motion.motionName         = "death";
    motion.entryId.clear();
    motion.timeMs             = {};
    motion.rate               = Fixed::fromInt(1);
    motion.loop               = false;
    motion.playing            = true;
    motion.completedLoops     = 0;
    motion.completedThisFrame = false;
}
// 动作与已有位移结束后才结算死亡特效和掉落，回收标签保证只结算一次。
void finishDeath(World& world, Entity obstacle)
{
    room::rules::recordPlacementReleased(world, obstacle);
    auto& state     = world.ecs().get<ObstacleStateComponent>(obstacle);
    const auto* row = conf::Config::instance().find<conf::ObstacleConfig>(state.configId);
    if (row && row->deathEffectId != -1)
        effect::rules::spawnFromRole(world, obstacle, row->deathEffectId, {});
    room::rules::drop(world, obstacle);
    life::rules::despawn(world, obstacle, DespawnReason::DeathEnd);
}
// 角色撞上障碍物时按上一帧位置推开，避免穿越中心。
void pushBack(World& world, Entity obstacle, Entity character)
{
    const auto& wall  = world.ecs().get<HitboxesComponent>(obstacle);
    const auto& body  = world.ecs().get<HitboxesComponent>(character);
    if (wall.damage.empty() || body.damage.empty())
        return;
    const auto& a           = body.damage.front();
    const auto& b           = wall.damage.front();
    auto& position          = world.ecs().get<TransformComponent>(character).position;
    const auto* displacement = world.ecs().tryGet<DisplacementComponent>(character);
    const FixedVec3 offset  = displacement ? displacement->offset : FixedVec3{};
    if (position.x - offset.x <= b.pos.x)
        position.x += b.pos.x - a.pos.x - a.size.x;
    else if (position.x - offset.x >= b.pos.x + b.size.x)
        position.x += b.pos.x + b.size.x - a.pos.x;
    else
    {
        const Fixed z = world.ecs().get<TransformComponent>(obstacle).position.z;
        position.z    = z + (position.z - offset.z <= z ? -(wall.radius + body.radius)
                                                        : wall.radius + body.radius);
    }
}
}  // namespace

// 系统 ObstacleSystem：8.2 行，见 DESIGN.md §3.2。
void runObstacle(World& world)
{
    std::vector<Entity> hitEffects;
    auto contacts = world.ecs().singleton<EventQueue<ContactEvent>>().items;
    appendObstacleContacts(world, contacts);
    for (const ContactEvent& contact : contacts)
    {
        if (contact.phase == ContactPhase::End || !world.ecs().alive(contact.a) || !world.ecs().alive(contact.b))
            continue;
        const bool aObstacle = world.ecs().has<ObstacleStateComponent>(contact.a);
        const bool bObstacle = world.ecs().has<ObstacleStateComponent>(contact.b);
        if (aObstacle == bObstacle)
            continue;  // 双方都不是或都是障碍。
        const Entity obstacle  = aObstacle ? contact.a : contact.b;
        const Entity other     = aObstacle ? contact.b : contact.a;
        if (world.ecs().has<DespawningComponent>(obstacle) || world.ecs().has<InactiveComponent>(obstacle) ||
            world.ecs().has<DespawningComponent>(other) || world.ecs().has<InactiveComponent>(other))
            continue;
        if (world.ecs().has<EffectInfoComponent>(other))
        {
            auto& state = world.ecs().get<ObstacleStateComponent>(obstacle);
            if (state.hits == 0 || state.deathStarted)
                continue;
            const auto* health = world.ecs().tryGet<HealthComponent>(other);
            if (health && health::rules::isDead(*health))
                continue;
            combat::rules::HitContext ctx;
            if (!obstacleHit(world, obstacle, other, ctx))
                continue;
            combat::rules::recordHit(world, ctx);
            hitEffects.push_back(other);
            // 无受击类型和不可破坏障碍仍消耗特效命中额度。
            if (ctx.hit->hitType != -1 && state.hits > 0)
                --state.hits;
        }
        else if (world.ecs().has<RoleStateComponent>(other))
        {
            pushBack(world, obstacle, other);
        }
    }
    for (const Entity effect : hitEffects)
        combat::rules::commitHitInterval(world, effect);

    // 死亡推进独立于接触事件，离开碰撞范围后也能完成。
    world.ecs().each<ObstacleStateComponent, MotionStateComponent>(
        [&](Entity obstacle, ObstacleStateComponent& state, MotionStateComponent& motion) {
            if (state.hits != 0 || world.ecs().has<DespawningComponent>(obstacle) ||
                world.ecs().has<InactiveComponent>(obstacle))
                return;
            if (!state.deathStarted)
            {
                beginDeath(world, obstacle, state, motion);
                return;
            }
            const auto* pause = world.ecs().tryGet<PauseComponent>(obstacle);
            if (pause && pause->paused)
                return;
            state.timeMs += world.ecs().singleton<WorldClock>().dtMs;
            const auto* displacement = world.ecs().tryGet<DisplacementComponent>(obstacle);
            if (!displacement || displacement->curveId == -1 || displacement->brake || displacement->lie)
                state.displacementEnd = true;
            if (motion.motionName == "death" && (motion.completedThisFrame || motion.completedLoops > 0) &&
                state.displacementEnd && state.timeMs > Fixed{})
                finishDeath(world, obstacle);
        });
}
}  // namespace mugen::sim
