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
    return ecs.get<HealthComponent>(target).beHitEnabled &&
           hasAny(ecs.get<IdentityComponent>(player).hostileMask, ecs.get<IdentityComponent>(target).camp) &&
           !(flags && flags->active(ExtraState::Stealth));
}

// AI 索敌使用自身减目标的有符号闭区间，配置缺轴时不命中。
bool inTargetScope(const conf::battle::AiDef* ai, FixedVec3 delta)
{
    if (!ai)
        return true;
    const auto contains = [](const std::vector<int32_t>& scope, Fixed value) {
        return scope.size() >= 2 && Fixed::fromInt(scope[0]) <= value && value <= Fixed::fromInt(scope[1]);
    };
    return contains(ai->targetScopeX, -delta.x) && contains(ai->targetScopeZ, -delta.z);
}

const conf::battle::AiDef* roleAi(const World& world, const IdentityComponent& identity)
{
    if (world.setup().pvp)
        return nullptr;
    const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(identity.configId);
    if (!role || role->aiId.empty())
        return nullptr;
    return conf::Config::instance().find<conf::battle::AiDef>(ai::rules::resolveAiId(*role, identity.aiDifficulty));
}

// 起终点必须同处一个缩进半径的矩形，保证斜向和分轴移动都不会穿过空隙。
std::optional<FixedVec3> localGoal(const MapRegion& map, Fixed radius, FixedVec3 start, FixedVec3 goal, bool clamp)
{
    if (map.moveRanges.empty())
        return goal;
    std::optional<FixedVec3> best;
    for (const auto& range : map.moveRanges)
    {
        const Fixed left = range.x + radius, right = range.x + range.width - radius;
        const Fixed bottom = range.y + radius, top = range.y + range.height - radius;
        if (start.x < left || start.x > right || start.z < bottom || start.z > top)
            continue;
        const FixedVec3 point{std::clamp(goal.x, left, right), goal.y, std::clamp(goal.z, bottom, top)};
        if (point.x == goal.x && point.z == goal.z)
            return goal;
        if (clamp && (!best || (point - goal).lengthSq() < (*best - goal).lengthSq()))
            best = point;
    }
    return best;
}

// 用当前受击框和移动半径的包围区域检查整段路径，保守忽略高度及传送门开关变化。
bool avoidsPortals(const World& world, Entity player, FixedVec3 start, FixedVec3 goal, Fixed radius)
{
    Fixed x = radius, z = radius;
    const auto& ecs = world.ecs();
    if (const auto* boxes = ecs.tryGet<HitboxesComponent>(player))
        for (const auto& body : boxes->damage)
        {
            x = std::max({x, start.x - body.pos.x, body.pos.x + body.size.x - start.x});
            z = std::max({z, start.z - body.pos.y, body.pos.y + body.size.y - start.z});
        }
    bool safe = true;
    ecs.each<PortalStateComponent, TransformComponent, HitboxesComponent>(
        [&](Entity, const PortalStateComponent&, const TransformComponent& transform, const HitboxesComponent& boxes) {
            const auto& p = transform.position;
            if (p.x >= std::min(start.x, goal.x) - x - boxes.radius && p.x <= std::max(start.x, goal.x) + x + boxes.radius &&
                p.z >= std::min(start.z, goal.z) - z - boxes.radius && p.z <= std::max(start.z, goal.z) + z + boxes.radius)
                safe = false;
        });
    return safe;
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
    const auto& identity = ecs.get<IdentityComponent>(player);
    const auto* ai = roleAi(world, identity);
    Entity taunted;
    Fixed tauntWeight;
    if (const auto* table = ecs.tryGet<TauntTableComponent>(player))
        for (const auto& entry : table->entries)
            if (entry.weight > tauntWeight && visibleEnemy(world, player, entry.applicator))
            {
                taunted = entry.applicator;
                tauntWeight = entry.weight;
            }
    Entity target = preferred;
    if (taunted.value)
        target = taunted;
    else if (!visibleEnemy(world, player, target) ||
             !inTargetScope(ai, ecs.get<TransformComponent>(target).position - self.position))
    {
        target = {};
        Fixed closest;
        ecs.each<TransformComponent>([&](Entity entity, const TransformComponent& transform) {
            if (!visibleEnemy(world, player, entity) || !inTargetScope(ai, transform.position - self.position))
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
    const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(identity.configId);
    const Fixed step = runStep(role);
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
    AutoFightTarget result{target, delta, minGap, maxGap, zTolerance, step, self.towardX, attackAllowed(world, player),
                           bound == point.x, taunted.value != 0, {}, {}};
    if (ai && !ai->alertDelayTime.empty() && ai->chaseScopeX.size() >= 2 && ai->chaseScopeZ.size() >= 2)
    {
        result.alertMinMs = Fixed::fromInt(ai->alertDelayTime.front());
        result.alertMaxMs = Fixed::fromInt(ai->alertDelayTime.size() > 1 ? ai->alertDelayTime[1] : ai->alertDelayTime[0]);
    }
    return result;
}

bool autoFightMoveSafe(const World& world, Entity player, InputDirection direction)
{
    using D = InputDirection;
    if (direction == D::Neutral)
        return true;
    if (!livingRole(world, player))
        return false;
    const auto& ecs = world.ecs();
    const auto start = ecs.get<TransformComponent>(player).position;
    const auto id = ecs.get<IdentityComponent>(player).configId;
    const Fixed step = runStep(conf::Config::instance().get<conf::battle::RoleDef>(id));
    const Fixed radius = roleRadius(world, player);
    auto goal = start;
    if (direction == D::Right || direction == D::UpRight || direction == D::DownRight)
        goal.x += step;
    if (direction == D::Left || direction == D::UpLeft || direction == D::DownLeft)
        goal.x -= step;
    if (direction == D::Up || direction == D::UpRight || direction == D::UpLeft)
        goal.z += step * conf::kZRate;
    if (direction == D::Down || direction == D::DownRight || direction == D::DownLeft)
        goal.z -= step * conf::kZRate;
    return localGoal(ecs.singleton<MapRegion>(), radius, start, goal, false).has_value() &&
           avoidsPortals(world, player, start, goal, radius);
}

AutoFightIdleTarget readAutoFightIdleTarget(const World& world, Entity player, Fixed randomX, Fixed randomZ,
                                           std::optional<FixedVec3> retainedGoal, Entity alertTarget, bool reversePatrol)
{
    auto result = readAutoFightState(world, player);
    if (result.waiting)
        return result;
    result.waiting = true;
    const auto& ecs = world.ecs();
    const auto& room = ecs.singleton<RoomState>();
    const auto& identity = ecs.get<IdentityComponent>(player);
    const auto* ai = roleAi(world, identity);
    const auto& position = result.playerPosition;
    bool inScopeEnemy = false;
    bool hostilePresent = false;
    ecs.each<IdentityComponent, TransformComponent>([&](Entity entity, const IdentityComponent&, const TransformComponent& target) {
        if (entity == player || !livingRole(world, entity) ||
            !hasAny(identity.hostileMask, ecs.get<IdentityComponent>(entity).camp))
            return;
        hostilePresent = true;
        if (!visibleEnemy(world, player, entity))
            return;
        if (inTargetScope(ai, target.position - position))
            inScopeEnemy = true;
        else
            result.hasEnemy = true;
    });
    result.awaitingSpawn = room.waveReady || room.waveTimerMs > Fixed{} ||
        (!hostilePresent && room.battleRuleType == EnumBattleRule::Defense &&
         room.wave < static_cast<int32_t>(room.config.battleRuleParam.size()));
    result.cleared = room.victory || (!hostilePresent && !result.awaitingSpawn && !room.failure &&
                                      room.state == mugen::RoomState::Process);
    const bool alert = alertTarget.value != 0;
    if (result.awaitingSpawn || room.failure || room.victory || room.paused || room.reviving ||
        room.state != mugen::RoomState::Process || room::rules::roleUpdatesBlocked(world, player) || !ai)
        return result;
    if (alert ? (!visibleEnemy(world, player, alertTarget) || ai->alertDelayTime.empty())
              : (inScopeEnemy || !result.hasEnemy))
        return result;
    const auto& xs = alert ? ai->chaseScopeX : ai->patrolScopeX;
    const auto& zs = alert ? ai->chaseScopeZ : ai->patrolScopeZ;
    if (xs.size() < 2 || zs.size() < 2)
        return result;

    FixedVec3 candidate = position;
    if (retainedGoal)
        candidate = *retainedGoal;
    else
    {
        const auto offset = [](const std::vector<int32_t>& scope, Fixed fraction) {
            const Fixed low = Fixed::fromInt(scope[0]);
            return low + (Fixed::fromInt(scope[1]) - low) * fraction;
        };
        if (alert)
            candidate = ecs.get<TransformComponent>(alertTarget).position;
        const auto x = offset(xs, randomX);
        const auto z = offset(zs, randomZ);
        // 单侧巡逻区间给出每段步幅，折返只由本地路径决定。跨零区间保留原有符号。
        const bool mirror = alert ? candidate.x > position.x : reversePatrol && (xs[0] >= 0 || xs[1] <= 0);
        candidate.x += mirror ? -x : x;
        candidate.z += alert && candidate.z > position.z ? -z : z;
    }
    const Fixed radius = roleRadius(world, player);
    const auto goal = localGoal(ecs.singleton<MapRegion>(), radius, position, candidate, !retainedGoal);
    if (!goal)
        return result;
    result.step = runStep(conf::Config::instance().get<conf::battle::RoleDef>(identity.configId));
    // 只对新路段判定撞墙，避免把正常抵达保留点误判成折返。
    const bool atEdge = !retainedGoal && goal->x != candidate.x &&
                        goal->x >= position.x - result.step && goal->x <= position.x + result.step;
    if ((!alert && atEdge) || !avoidsPortals(world, player, position, *goal, radius))
    {
        result.patrolBlocked = !alert;
        return result;
    }
    result.delta = *goal - position;
    result.goal = *goal;
    result.waiting = result.step <= Fixed{};
    return result;
}

AutoFightIdleTarget readAutoFightState(const World& world, Entity player)
{
    AutoFightIdleTarget result;
    const auto& ecs = world.ecs();
    if (!livingRole(world, player))
    {
        result.waiting = true;
        return result;
    }
    result.playerPosition = ecs.get<TransformComponent>(player).position;
    result.hp = ecs.get<HealthComponent>(player).hp;
    result.roomId = ecs.singleton<RoomState>().roomId;
    result.frame = world.frame();
    return result;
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
