#include "mugen/sim/view/AutoFightView.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/sim/World.h"
#include "mugen/sim/ai/AiRules.h"
#include "mugen/sim/artifact/ArtifactRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/CastQuery.h"
#include <algorithm>
#include <utility>
#include <vector>

namespace mugen::sim::view
{
namespace
{
// 已请求死亡的角色可能尚未切换动作或被回收。
bool livingRole(const World& world, Entity entity)
{
    const auto& ecs = world.ecs();
    const auto* identity = ecs.tryGet<IdentityComponent>(entity);
    if (!identity || identity->kind != SpawnKind::Role || !ecs.has<TransformComponent>(entity) ||
        ecs.has<InactiveComponent>(entity) || ecs.has<DespawningComponent>(entity))
        return false;
    const auto* health = ecs.tryGet<HealthComponent>(entity);
    const auto* state = ecs.tryGet<RoleStateComponent>(entity);
    return health && !health::rules::isDead(*health) && health->hp > Fixed{} &&
           (!state || (!state->deathRequested && state->state != RoleStateId::Death));
}

// 敌对关系从玩家一侧判断，召唤角色和普通角色共用隐身规则。
bool visibleEnemy(const World& world, Entity player, Entity target)
{
    if (target == player || !livingRole(world, target))
        return false;
    const auto& ecs = world.ecs();
    const auto* flags = ecs.tryGet<StatusFlagsComponent>(target);
    return hasAny(ecs.get<IdentityComponent>(player).hostileMask, ecs.get<IdentityComponent>(target).camp) &&
           !(flags && flags->active(ExtraState::Stealth));
}

// 攻击中仍可预约下一招，待受击和顿帧期间不生成新按键。
bool attackAllowed(const World& world, Entity player)
{
    const auto& ecs = world.ecs();
    const auto* state = ecs.tryGet<RoleStateComponent>(player);
    const auto* flags = ecs.tryGet<StatusFlagsComponent>(player);
    const auto* hit = ecs.tryGet<HitStateComponent>(player);
    const auto* pause = ecs.tryGet<PauseComponent>(player);
    return state && (state->state == RoleStateId::Idle || role::isMoveState(state->state) ||
                     state->state == RoleStateId::Attack) &&
           flags && flags->canControl() && !flags->active(ExtraState::Silence) &&
           !(hit && hit->pendingHitDefId != 0) && !(pause && pause->paused) && !room::rules::roleUpdatesBlocked(world, player);
}

// 与玩家技能距离容差采用同一正常跑速，不受当前动作位移影响。
Fixed runStep(const conf::battle::RoleDef& role)
{
    const Fixed step = role.velocity * conf::kRunRate * kLogicDtMs;
    return step < Fixed{} ? -step : step;
}

// 将有符号区间投影到绝对距离，跨零区间允许重合，全负区间需交换远近端。
std::pair<Fixed, Fixed> distanceBand(const std::vector<int32_t>& scope)
{
    const Fixed a = Fixed::fromInt(scope[0]);
    const Fixed b = Fixed::fromInt(scope[1]);
    const Fixed low = std::min(a, b);
    const Fixed high = std::max(a, b);
    return {std::max({Fixed{}, low, -high}), std::max(-low, high)};
}

// 墙边探测使用实际移动半径。
Fixed roleRadius(const World& world, Entity entity)
{
    if (const auto* boxes = world.ecs().tryGet<HitboxesComponent>(entity))
        return boxes->radius;
    const auto id = world.ecs().get<IdentityComponent>(entity).configId;
    return Fixed::fromInt(conf::Config::instance().get<conf::battle::RoleDef>(id).radius);
}
}  // namespace

std::optional<AutoFightTarget> readAutoFightTarget(const World& world, Entity player, Entity preferred)
{
    if (!livingRole(world, player))
        return std::nullopt;
    const auto& ecs = world.ecs();
    const auto& self = ecs.get<TransformComponent>(player);
    Entity target = preferred;
    if (!visibleEnemy(world, player, target))
    {
        target = {};
        Fixed closest;
        ecs.each<TransformComponent>([&](Entity entity, const TransformComponent& transform) {
            if (!visibleEnemy(world, player, entity))
                return;
            const Fixed distance = (transform.position - self.position).lengthSq();
            if (!target.value || distance < closest)
            {
                target = entity;
                closest = distance;
            }
        });
    }
    if (!target.value)
        return std::nullopt;

    const auto delta = ecs.get<TransformComponent>(target).position - self.position;
    const Fixed radius = roleRadius(world, player);
    const auto& identity = ecs.get<IdentityComponent>(player);
    const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(identity.configId);
    const Fixed step = runStep(role);
    const int32_t aiId = ai::rules::resolveAiId(role, identity.aiDifficulty);
    const auto* ai = world.setup().pvp || role.aiId.empty() ? nullptr : conf::Config::instance().find<conf::battle::AiDef>(aiId);
    Fixed minGap, maxGap, zTolerance;
    if (ai && ai->chaseScopeX.size() >= 2 && ai->chaseScopeZ.size() >= 2 &&
        (ai->chaseScopeX[0] != 0 || ai->chaseScopeX[1] != 0))
    {
        const auto [nearGap, farGap] = distanceBand(ai->chaseScopeX);
        minGap = nearGap;
        maxGap = farGap;
        zTolerance = std::max(distanceBand(ai->chaseScopeZ).second, step * conf::kZRate);
    }
    else
    {
        // 本地练习和无横向追击配置的角色保留原有接触外站位。
        const Fixed margin = std::max(step, Fixed::fromInt(1));
        minGap = radius + roleRadius(world, target) + margin;
        maxGap = minGap + margin + margin;
        zTolerance = margin;
    }
    const bool retreatLeft = delta.x == Fixed{} ? self.towardX > 0 : delta.x > Fixed{};
    const Fixed probe = radius + step;
    const FixedVec2 point{self.position.x + (retreatLeft ? -probe : probe), self.position.z};
    const auto& map = ecs.singleton<MapRegion>();
    const Fixed bound = retreatLeft ? map.getLeftRegion(point) : map.getRightRegion(point);
    return AutoFightTarget{target, delta, minGap, maxGap, zTolerance, step, self.towardX, attackAllowed(world, player),
                           bound == point.x};
}

bool autoFightArtifactInRange(const World& world, Entity player, Entity target, InputKey key)
{
    if (key != InputKey::Artifact1 && key != InputKey::Artifact2)
        return false;
    if (!livingRole(world, player) || !attackAllowed(world, player) || !visibleEnemy(world, player, target))
        return false;
    const auto& ecs = world.ecs();
    const auto* slots = ecs.tryGet<ArtifactSlotsComponent>(player);
    if (!slots)
        return false;
    const auto& slot = slots->slots[key == InputKey::Artifact1 ? 0 : 1];
    if (!artifact::rules::canCast(world, player, slot))
        return false;
    const auto* star = artifact::rules::findStarRow(slot.armamentId, slot.occupation, slot.star);
    if (!star || star->skill.skillAiAuto.empty())
        return false;
    const int64_t id = star->skill.skillAiAuto.front();
    if (id <= 0 || id > INT32_MAX)
        return false;
    const auto& config = conf::Config::instance();
    const auto* row = config.find<conf::battle::SkillAiDef>(static_cast<int32_t>(id));
    const auto delta = ecs.get<TransformComponent>(target).position - ecs.get<TransformComponent>(player).position;
    const auto roleId = ecs.get<IdentityComponent>(player).configId;
    return row && skill::rules::skillAiInRange(*row, delta, runStep(config.get<conf::battle::RoleDef>(roleId)));
}
}  // namespace mugen::sim::view
