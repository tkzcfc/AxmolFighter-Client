// [8.3] InteractSystem
// 读：`GoodsStateComponent`、`PortalStateComponent`、`HitboxesComponent`、`TransformComponent`、`HealthComponent`、`RoomState`
// 写：`GoodsStateComponent`、`MotionStateComponent`、`PortalStateComponent`、房间规则拥有的放置释放与钥匙事实、`BuffListComponent`、`AbilityListComponent`
// 消费：—
// 产生：`SpawnRequest`(召唤)、`DespawnRequest`(收集完成)、`CueEvent`
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/role/RoleSpawn.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/motion/DisplacementRules.h"
#include "mugen/sim/anim/HitboxRules.h"
#include "mugen/sim/room/RoomComponents.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/GoodsRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/BattleConst.h"
#include <algorithm>
#include <string>

namespace mugen::sim
{
namespace
{
// 阶段动作从头播放，不能继承上一轮循环动作的完成状态。
void playGoodsMotion(MotionStateComponent& motion, const char* name, bool loop)
{
    motion.motionName         = name;
    motion.entryId.clear();
    motion.timeMs             = {};
    motion.rate               = Fixed::fromInt(1);
    motion.loop               = loop;
    motion.playing            = true;
    motion.completedLoops     = 0;
    motion.completedThisFrame = false;
}

// 推进掉落物抛射：重力积分并在落地时转入待机。
void updateSpurt(World& world, Entity entity, GoodsStateComponent& state)
{
    auto& position          = world.ecs().get<TransformComponent>(entity).position;
    const Fixed dt          = world.ecs().singleton<WorldClock>().dtMs;
    const auto step         = displacement::integrate({}, state.velocity.y, {}, {}, {}, dt, conf::kGravity);
    position.x += state.velocity.x * dt;
    position.z += state.velocity.z * dt * conf::kZRate;
    position.y += step.offset;
    state.velocity.y = step.velocity;
    if (position.y <= Fixed{} && step.velocity < Fixed{})
    {
        position.y = {};
        if (step.velocity < -conf::kBounces)
            state.velocity.y = -step.velocity * "0.2"_fx;
        else
        {
            state.phase    = GoodsPhase::Idle;
            state.velocity = {};
            playGoodsMotion(world.ecs().get<MotionStateComponent>(entity), "stand", true);
        }
    }
}
// 横向、纵深、高度三轴都有正长度交集。
bool boxIntersects(const WorldBox& first, const WorldBox& second)
{
    return worldBoxesOverlap(first, second, nullptr);
}

// 先锁定收集阶段与拾取者，再执行一次性奖励及表现，避免重叠盒重复准入。
void collectGoods(World& world, Entity goods, GoodsStateComponent& state, Entity hero)
{
    const auto& row = conf::Config::instance().get<conf::GoodsConfig>(state.configId);
    if (!room::rules::acceptGoodsCollect(world, goods, hero, row, room::rules::GoodsCollectMode::Physical))
        return;
    if (row.buffId > 0)
        buff::rules::admit(world, hero, row.buffId);
    if (row.specialabilityId > 0)
        buff::rules::admitAbility(world, hero, row.specialabilityId);
    if (row.summonId > 0)
    {
        RoleSpawnParams params;
        params.roleId   = row.summonId;
        params.camp     = static_cast<int32_t>(world.ecs().get<IdentityComponent>(hero).camp);
        params.level    = world.ecs().get<IdentityComponent>(hero).level;
        params.owner    = hero;
        params.isAi     = true;
        params.position = world.ecs().get<TransformComponent>(goods).position;
        params.toward   = world.ecs().get<TransformComponent>(hero).towardX;
        role::rules::spawnRole(world, params);
    }
}
}  // namespace

// 系统 InteractSystem：8.3 行，见 DESIGN.md §3.2。
void runInteract(World& world)
{
    if (world.setup().mode == WorldMode::Town)
        return;
    // 普通行走没有攻击接触事件，拾取按半径体积与英雄当前受击盒求交。
    world.ecs().each<GoodsStateComponent, TransformComponent, HitboxesComponent, MotionStateComponent>(
        [&](Entity goods, GoodsStateComponent& state, const TransformComponent& transform,
            const HitboxesComponent& hitboxes, const MotionStateComponent& motion) {
            if (world.ecs().has<DespawningComponent>(goods) || world.ecs().has<InactiveComponent>(goods))
                return;
            if (state.phase == GoodsPhase::Spurt)
            {
                updateSpurt(world, goods, state);
                return;
            }
            if (state.phase == GoodsPhase::Collect)
            {
                if (motion.completedThisFrame || motion.completedLoops > 0)
                    life::rules::despawn(world, goods, DespawnReason::ClipEnd);
                return;
            }
            const Fixed radius = hitboxes.radius;
            const Fixed span   = radius * Fixed::fromInt(2);
            const WorldBox goodsBox{{transform.position.x - radius, transform.position.z - radius, transform.position.y},
                                    {span, span, span}};
            world.ecs().each<IdentityComponent, RoleStateComponent, HealthComponent, HitboxesComponent>(
                [&](Entity hero, const IdentityComponent& identity, const RoleStateComponent& roleState,
                    const HealthComponent& health, const HitboxesComponent& bodyBoxes) {
                    if (identity.kind != SpawnKind::Role || identity.roleType != EntityRoleType::kHero ||
                        roleState.state == RoleStateId::Death || roleState.deathRequested || health::rules::isDead(health) ||
                        world.ecs().has<DespawningComponent>(hero) ||
                        world.ecs().has<InactiveComponent>(hero))
                        return;
                    for (const WorldBox& body : bodyBoxes.damage)
                        if (boxIntersects(goodsBox, body))
                        {
                            collectGoods(world, goods, state, hero);
                            return;
                        }
                });
        });

    // 传送门触发：传送门与角色阵营掩码互不敌对，ContactEvent 不覆盖这一对，
    // 改由本系统按半径盒与玩家受击盒求交（对齐旧实现 CollisionSystem 的 interaction 分支）。
    world.ecs().each<PortalStateComponent, TransformComponent, HitboxesComponent>(
        [&](Entity portal, PortalStateComponent& state, const TransformComponent& portalTransform,
            const HitboxesComponent& portalHitboxes) {
            if (world.ecs().has<DespawningComponent>(portal) || world.ecs().has<InactiveComponent>(portal))
                return;
            auto& contacts = world.ecs().get<ContactMemoryComponent>(portal).contacts;
            std::vector<Entity> active;
            // 传送门体积：半径铺横向和纵深，高度取直径。不读命中深度字段。
            const Fixed radius = portalHitboxes.radius;
            const Fixed span   = radius * Fixed::fromInt(2);
            const WorldBox portalBox{{portalTransform.position.x - radius, portalTransform.position.z - radius,
                                      portalTransform.position.y},
                                     {span, span, span}};
            // 仅英雄或受控玩家接触传送门，且需存活。
            world.ecs().each<IdentityComponent, RoleStateComponent, HealthComponent, TransformComponent, HitboxesComponent>(
                [&](Entity role, const IdentityComponent& identity, const RoleStateComponent& roleState,
                    const HealthComponent& health, const TransformComponent&, const HitboxesComponent& roleHitboxes) {
                    if (world.ecs().has<DespawningComponent>(role) || world.ecs().has<InactiveComponent>(role))
                        return;
                    if (identity.roleType != EntityRoleType::kHero && !identity.playerSlot.has_value())
                        return;
                    if (roleState.state == RoleStateId::Death || roleState.deathRequested || health::rules::isDead(health))
                        return;
                    const bool overlaps = std::any_of(roleHitboxes.damage.begin(), roleHitboxes.damage.end(),
                                                      [&](const WorldBox& body) { return boxIntersects(portalBox, body); });
                    if (!overlaps || std::find(active.begin(), active.end(), role) != active.end())
                        return;
                    active.push_back(role);
                    if (std::find(contacts.begin(), contacts.end(), role) != contacts.end())
                        return;

                    const auto admission = room::rules::queryPortalAdmission(world, state, PortalPhase::Active);
                    if (admission.denial)
                    {
                        if (const auto* row = conf::Config::instance().find<conf::PortalConfig>(state.configId);
                            row && !row->closeSystemPx.empty())
                            world.ecs().get<RoleStateComponent>(role).jostleDisplacementId = row->closeSystemPx[0];
                        RoomEvent event;
                        event.kind = RoomEventKind::PortalDenied;
                        event.payload = state.configId;
                        event.entity = role;
                        event.reason = *admission.denial;
                        event.portalEntity = portal;
                        world.ecs().singleton<EventQueue<RoomEvent>>().push(event);
                        return;
                    }
                    if (!admission.keyCost)
                        return;

                    // 只切阶段，换房请求由 RoomTransferSystem 下一帧读取（对齐旧实现延迟一帧）。
                    state.phase = PortalPhase::Transfer;
                    const auto* row = conf::Config::instance().find<conf::PortalConfig>(state.configId);
                    if (row && world.ecs().has<MotionStateComponent>(portal))
                    {
                        auto& motion      = world.ecs().get<MotionStateComponent>(portal);
                        motion.motionName = room::rules::portalMotion(*row, PortalPhase::Transfer);
                        motion.loop       = room::rules::portalLoop(*row, PortalPhase::Transfer, false);
                        motion.playing    = true;
                        motion.timeMs     = {};
                        int32_t id        = 0;
                        for (const char c : motion.entryId)
                            if (c >= '0' && c <= '9')
                                id = id * 10 + (c - '0');
                        motion.entryId = std::to_string(id + 1);
                    }
                });
            contacts = std::move(active);
        });
}
}  // namespace mugen::sim
