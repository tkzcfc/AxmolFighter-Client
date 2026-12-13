// [2.3] VitalsTickSystem
// 读：`WorldClock`、房间警告与剧情、身份与活动状态、角色配置、属性、资源、角色与施法状态、受击保护、召唤寿命、狂暴与连击计时
// 写：`HealthComponent`、`RoleStateComponent`（移动与站立时间）、`SkillCastComponent.crazy`、`HitStateComponent`、`DisplacementComponent`、`SummonComponent`、`TimeRageComponent`、`ComboMeterComponent`
// 消费：—
// 产生：召唤到期的 `DeathRequest`，同步触发 `AfterCrazy`、授予受击保护和狂暴 Buff
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/RoleDef.h"
#include <algorithm>

namespace mugen::sim
{
// 顿帧期间仍推进资源与计时。各轮遍历独立检查活动状态、房间警告和剧情阻塞。
void runVitalsTick(World& world)
{
    const Fixed dtMs = world.ecs().singleton<WorldClock>().dtMs;
    const Fixed dtSec = world.ecs().singleton<WorldClock>().dtSec;
    world.ecs().each<HealthComponent, RoleStateComponent>([&](Entity entity, HealthComponent& health, RoleStateComponent& state) {
        if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
            return;
        if (room::rules::roleUpdatesBlocked(world, entity))
            return;
        const Fixed scale = world.ecs().has<StatsComponent>(entity)
                                ? world.ecs().get<StatsComponent>(entity).finalStat(conf::battle::BuffStat::MpRecoveryScale)
                                : Fixed::fromInt(1);
        health.mp = std::min(health.maxMp, health.mp + dtMs * conf::kMpIncreaseBasicValue * scale);
        // 跑动同时带站立位，状态位不会恰好等于 Run，连续移动秒数保持为 0。
        state.movedSec =
            role::statusBits(state.state) == EntityRoleStatus::Run ? state.movedSec + dtSec : Fixed{};
        state.standingSec = state.state == RoleStateId::Idle ? state.standingSec + dtSec : Fixed{};
        // 暴气扣费及其结束回调都以此时的生命、能量为比较基线。
        health.prevHp = health.hp;
        health.prevEp = health.ep;
        if (world.ecs().has<SkillCastComponent>(entity) && world.ecs().get<SkillCastComponent>(entity).crazy)
        {
            // 衰减速率来自角色配置，暴气消耗倍率 Buff 按比例放大或缩小。
            const auto& identity = world.ecs().get<IdentityComponent>(entity);
            const auto& role     = conf::Config::instance().get<conf::battle::RoleDef>(identity.configId);
            const Fixed cpScale  = world.ecs().get<StatsComponent>(entity).finalStat(conf::battle::BuffStat::CpCostScale);
            health.ep = std::clamp(health.ep - dtMs * role.crazyEpDecayPerMs * cpScale, Fixed{}, health.maxEp);
            if (!(health.ep > Fixed{}))
            {
                // 能量耗尽时先退出暴气，结束回调可按普通状态回能。
                world.ecs().get<SkillCastComponent>(entity).crazy = false;
                BuffContext ctx;
                ctx.target = entity;
                buff::rules::fire(world, entity, conf::battle::TriggerPoint::AfterCrazy, ctx);
            }
        }
    });
    // 受击保护先判超时。未超时且生命等于或低于阈值时消耗保护机会，只有受击状态才处理下落。
    world.ecs().each<HitStateComponent, HealthComponent, RoleStateComponent, IdentityComponent>(
        [&](Entity entity, HitStateComponent& hit, HealthComponent& health, const RoleStateComponent& state,
            const IdentityComponent& identity) {
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            if (room::rules::roleUpdatesBlocked(world, entity))
                return;
            if (world.setup().mode == WorldMode::Town && !identity.playerSlot.has_value())
                return;
            if (!hit.hitProtectHp || hit.hitProtectExecuted)
                return;
            hit.hitProtectTime -= dtMs;
            if (hit.hitProtectTime <= Fixed{})
            {
                hit.hitProtectHp.reset();
                hit.hitProtectTime     = {};
                hit.hitProtectExecuted = false;
                return;
            }
            if (health.hp > *hit.hitProtectHp)
                return;
            if (role::isHitState(state.state))
            {
                const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(identity.configId);
                hit.rigidity     = {};
                if (!health.dead && role && role->rigidity > 0)
                {
                    world.ecs().get<DisplacementComponent>(entity).velocity.y -=
                        hit.weight * Fixed::fromInt(hit.hitCounts);
                    buff::rules::grantHitProtect(world, entity, conf::battle::HitProtectRole::PvpHit);
                }
            }
            hit.hitProtectExecuted = true;
        });
    // 寿命按毫秒递减，归零直接判死，负值表示已处理过到期。
    world.ecs().each<SummonComponent, HealthComponent>([&](Entity entity, SummonComponent& summon, HealthComponent&) {
        if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
            return;
        if (room::rules::roleUpdatesBlocked(world, entity))
            return;
        if (summon.remainingMs < Fixed{})
            return;
        summon.remainingMs = std::max(Fixed{}, summon.remainingMs - dtMs);
        if (summon.remainingMs == Fixed{})
            health::rules::expireSummon(world, entity);
    });
    // 狂暴按秒倒计时，到期先标记已触发，再按配置顺序施加 Buff。
    world.ecs().each<TimeRageComponent>([&](Entity entity, TimeRageComponent& rage) {
        if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity) || rage.triggered)
            return;
        if (room::rules::roleUpdatesBlocked(world, entity))
            return;
        rage.remainingSec -= dtSec;
        if (rage.remainingSec > Fixed{})
            return;
        rage.remainingSec = {};
        rage.triggered    = true;
        BuffContext context;
        context.applicator = entity;
        context.target     = entity;
        for (const int32_t buffId : rage.buffIds)
            if (buffId > 0)
                buff::rules::admit(world, entity, buffId, context);
    });
    // 连击达到时限即清空次数和击杀记录。评价经验独立按本帧衰减前的等级扣减。
    world.ecs().each<ComboMeterComponent>([&](Entity entity, ComboMeterComponent& meter) {
        if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
            return;
        if (room::rules::roleUpdatesBlocked(world, entity))
            return;
        if (meter.count > 0)
        {
            meter.timerMs += dtMs;
            if (meter.timerMs >= conf::kComboTimeMs)
            {
                meter.count = 0;
                meter.timerMs = {};
                meter.killedTargets.clear();
            }
        }
        if (meter.grade > 0)
        {
            meter.grade = static_cast<int32_t>(conf::kComboStageExp.size());
            for (size_t i = 0; i < conf::kComboStageExp.size(); ++i)
            {
                if (conf::kComboStageExp[i] > meter.exp)
                {
                    meter.grade = static_cast<int32_t>(i + 1);
                    break;
                }
            }
            if (meter.exp <= Fixed{} && meter.grade <= 1)
                meter.grade = 0;
            else
                meter.exp -= conf::kComboStageSpeed[static_cast<size_t>(meter.grade - 1)];
        }
    });
}
}  // namespace mugen::sim
