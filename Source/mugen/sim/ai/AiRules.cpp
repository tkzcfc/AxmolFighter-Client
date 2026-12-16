#include "mugen/sim/ai/AiRules.h"
#include "mugen/sim/ai/AiComponents.h"
#include "mugen/sim/ai/BehaviorTree.h"
#include "mugen/sim/World.h"
#include "mugen/sim/debug/AiTrace.h"
#include "mugen/sim/base/Rng.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/conf/battle/SkillDef.h"
#include "mugen/core/math/FixedMath.h"
#include "mugen/core/math/FixedVec2.h"
#include "mugen/core/MacroDefinition.h"
#include <algorithm>
#include <string>
#include <vector>

namespace mugen::sim::ai
{
// 一次决策只捕获帧号与实体句柄，动作可能使组件引用失效。
class DecisionTrace final : public BehaviorObserver
{
public:
    // 接收器由外部调试作用域持有。
    DecisionTrace(debug::AiTraceSink& sink, uint64_t frame, Entity self) : m_sink(sink), m_frame(frame), m_self(self) {}

    // 透传实际返回值，不再求值。
    void visit(int32_t treeId, int32_t nodeId, int branch, std::optional<BehaviorStatus> status) override
    {
        m_sink.record({m_frame, m_self, treeId, nodeId, branch, status});
    }

private:
    debug::AiTraceSink& m_sink; // 当前世界的接收器。
    uint64_t m_frame;           // 决策帧。
    Entity m_self;              // 决策者。
};

// 只有概率条件推进随机流，包括概率为零和百分之百的情况。
bool evaluateCondition(World& world, const AiFacts& facts, const conf::battle::AiNodeDef& node)
{
    using Kind = conf::battle::AiNodeKind;
    switch (node.kind)
    {
    case Kind::Always:
        return true;
    case Kind::Alerted:
        return facts.alerted;
    case Kind::Provoked:
        return facts.provoked;
    case Kind::HasTarget:
        return facts.hasTarget;
    case Kind::TargetInSight:
        return facts.targetInSight;
    case Kind::TargetOutsideChase:
        return facts.targetOutsideChase;
    case Kind::SkillReady:
        return facts.skillReady;
    case Kind::LastActionIs:
        return static_cast<int32_t>(facts.lastAction) == node.value;
    case Kind::HpBelowPercent:
        return facts.hpPercent < node.value;
    case Kind::ChancePercent:
        return rng::draw(world, rng::DrawKind::AiChance) <= Fixed::fromInt(node.value);
    case Kind::Selector:
    case Kind::Sequence:
    case Kind::EnterAlert:
    case Kind::Idle:
    case Kind::CastWakeSkill:
    case Kind::CastIdleSkill:
    case Kind::CastBestSkill:
    case Kind::Chase:
    case Kind::Patrol:
    case Kind::Wander:
        break;
    }
    MG_ASSERT(false && "Expected an AI condition node");
    return false;
}

namespace
{
// 定点绝对值不经过宿主浮点重载。
Fixed absValue(Fixed value)
{
    return value < Fixed{} ? -value : value;
}
// 阵营组而非攻击掩码决定 AI 的候选范围。
int campGroup(EntityCamp camp)
{
    switch (camp)
    {
    case EntityCamp::Neutral:
        return 1;
    case EntityCamp::Our:
    case EntityCamp::OurFriend:
        return 2;
    case EntityCamp::Enemy:
    case EntityCamp::EnemyFriend:
        return 3;
    default:
        return 0;
    }
}
// 未配置的区间端点按零取值。
Fixed bound(const std::vector<int32_t>& range, size_t index)
{
    return index < range.size() ? Fixed::fromInt(range[index]) : Fixed{};
}
// 判断有符号偏移是否位于闭区间。
bool contains(const std::vector<int32_t>& range, Fixed value)
{
    return range.size() >= 2 && bound(range, 0) <= value && value <= bound(range, 1);
}
// 二维配置的首项；缺失优先级或间隔按各自契约回退。
int32_t firstValue(const std::vector<std::vector<int32_t>>& values, size_t index, int32_t fallback)
{
    return index < values.size() && !values[index].empty() ? values[index][0] : fallback;
}
// 只读施法间隔：尚未写入时用配置里的初始冷却判断。
bool skillReady(const std::vector<Fixed>& intervals, const conf::battle::AiDef* row)
{
    if (!intervals.empty())
    {
        for (const Fixed value : intervals)
            if (value <= Fixed{})
                return true;
        return false;
    }
    if (!row)
        return false;
    for (const auto& values : row->skillPriorityLevelCd)
        if ((values.empty() ? row->skillInterval : values.front()) <= 0)
            return true;
    return false;
}
// 动作是否属于移动类（追击 / 巡逻 / 游走）。
bool isMoveAction(AiAction action)
{
    return action == AiAction::Chase || action == AiAction::Patrol || action == AiAction::Wander;
}
// 生命上限不为正时百分比为零。
int32_t hpPercent(const HealthComponent& health)
{
    if (health.maxHp <= Fixed{})
        return 0;
    return static_cast<int32_t>((health.hp * Fixed::fromInt(100) / health.maxHp).toInt());
}
// 角色状态与死亡标记共同决定存活，不按当前生命值推断。
bool alive(World& world, Entity entity)
{
    if (!world.ecs().has<RoleStateComponent>(entity))
        return false;
    if (world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Death)
        return false;
    return !(world.ecs().has<HealthComponent>(entity) && world.ecs().get<HealthComponent>(entity).dead);
}
// 不可命中状态不参与普通 AI 目标选择。
bool hittable(World& world, Entity entity)
{
    if (!alive(world, entity))
        return false;
    if (world.ecs().has<HealthComponent>(entity) && !world.ecs().get<HealthComponent>(entity).beHitEnabled)
        return false;
    return !(world.ecs().has<StatusFlagsComponent>(entity) &&
              world.ecs().get<StatusFlagsComponent>(entity).active(mugen::ExtraState::Stealth));
}
// 普通索敌、旧目标保留与仇恨切换共用候选资格，避免自身哨兵被当作仍可命中的敌人。
// 阵营组沿用原候选枚举的语义，不使用攻击掩码；嘲讽另有优先级与存活契约，不经过此入口。
bool ordinaryTarget(World& world, Entity self, Entity target)
{
    if (target == self)
        return false;
    const auto* identity = world.ecs().tryGet<IdentityComponent>(target);
    if (!identity || identity->kind != SpawnKind::Role || !world.ecs().has<HealthComponent>(target))
        return false;
    if (world.ecs().has<InactiveComponent>(target) || world.ecs().has<DespawningComponent>(target))
        return false;
    const EntityCamp camp = world.ecs().get<IdentityComponent>(self).camp;
    if (camp == identity->camp || campGroup(camp) == 0 || campGroup(camp) == campGroup(identity->camp))
        return false;
    return hittable(world, target);
}
// 取正权重最高的嘲讽来源，同权取首个，存活由调用方判断。
Entity sneerTarget(World& world, Entity self)
{
    if (!world.ecs().has<TauntTableComponent>(self))
        return {};
    Entity best;
    Fixed bestWeight;
    for (const auto& entry : world.ecs().get<TauntTableComponent>(self).entries)
        if (entry.weight > bestWeight)
        {
            bestWeight = entry.weight;
            best       = entry.applicator;
        }
    return best;
}
// 受击、仇恨记录或有效嘲讽都算激怒。
bool provoked(World& world, Entity self, const AiBrainComponent& brain)
{
    if (role::isTobeHit(world.ecs().get<RoleStateComponent>(self).state))
        return true;
    if (!brain.threat.empty())
        return true;
    return alive(world, sneerTarget(world, self));
}
// 死亡、受击和失控时不能执行主动决策动作。
bool canAct(World& world, Entity self)
{
    const auto& state = world.ecs().get<RoleStateComponent>(self);
    if (state.state == RoleStateId::Death || role::isTobeHit(state.state))
        return false;
    return !world.ecs().has<StatusFlagsComponent>(self) ||
           world.ecs().get<StatusFlagsComponent>(self).canControl();
}
// 以固定创建顺序收集存活、启用且可命中的敌对阵营组角色。
std::vector<Entity> candidates(World& world, Entity self)
{
    std::vector<Entity> result;
    world.ecs().each<IdentityComponent, HealthComponent>(
        [&](Entity other, const IdentityComponent&, const HealthComponent&) {
        if (ordinaryTarget(world, self, other))
            result.push_back(other);
    });
    return result;
}
// 先看已锁定目标再按创建顺序看候选者，用带符号的索敌区间；没有目标时返回自身哨兵。
Entity sightTarget(World& world, Entity self, const AiBrainComponent& brain, const conf::battle::AiDef& row)
{
    const FixedVec3 origin = world.ecs().get<TransformComponent>(self).position;
    const Entity locked    = brain.target;
    if (ordinaryTarget(world, self, locked))
        if (const auto* other = world.ecs().tryGet<TransformComponent>(locked))
            if (contains(row.targetScopeX, origin.x - other->position.x) &&
                contains(row.targetScopeZ, origin.z - other->position.z))
                return locked;
    for (const Entity other : candidates(world, self))
    {
        const auto pos = world.ecs().get<TransformComponent>(other).position;
        if (contains(row.targetScopeX, origin.x - pos.x) && contains(row.targetScopeZ, origin.z - pos.z))
            return other;
    }
    return self;
}
// 全零范围或两点重合不追击。其余情况需两轴差值都非零且落入闭区间才算范围内。
bool outsideChase(World& world, Entity self, Entity target, const conf::battle::AiDef& row)
{
    const auto* other = world.ecs().tryGet<TransformComponent>(target);
    if (!other)
        return false;
    if (bound(row.chaseScopeX, 0) == Fixed{} && bound(row.chaseScopeX, 1) == Fixed{} &&
        bound(row.chaseScopeZ, 0) == Fixed{} && bound(row.chaseScopeZ, 1) == Fixed{})
        return false;
    const auto selfPos = world.ecs().get<TransformComponent>(self).position;
    const Fixed x      = selfPos.x - other->position.x;
    const Fixed z      = selfPos.z - other->position.z;
    if (x == Fixed{} && z == Fixed{})
        return false;
    if (x != Fixed{} && z != Fixed{} && contains(row.chaseScopeX, absValue(x)) &&
        contains(row.chaseScopeZ, absValue(z)))
        return false;
    return true;
}
// 按地图四侧边界和角色半径修正目标点。
FixedVec3 calcPos(World& world, Entity self, FixedVec3 point)
{
    const auto& map    = world.ecs().singleton<MapRegion>();
    const Fixed radius = world.ecs().has<HitboxesComponent>(self) ? world.ecs().get<HitboxesComponent>(self).radius
                                                                  : Fixed{};
    auto edge = map.getLeftRegion({point.x - radius, point.z});
    if (point.x != edge)
        point.x = edge + radius;
    edge = map.getRightRegion({point.x + radius, point.z});
    if (point.x != edge)
        point.x = edge - radius;
    edge = map.getTopRegion({point.x, point.z + radius});
    if (point.z != edge)
        point.z = edge - radius;
    edge = map.getBottomRegion({point.x, point.z - radius});
    if (point.z != edge)
        point.z = edge + radius;
    point.y = {};
    return point;
}
// 从当前组件和 AI 配置生成决策快照；不改状态，也不消耗随机数。
AiFacts gather(World& world, Entity self, const AiBrainComponent& brain, const conf::battle::AiDef& row)
{
    AiFacts facts;
    const auto& state  = world.ecs().get<RoleStateComponent>(self);
    const auto& health = world.ecs().get<HealthComponent>(self);
    const int32_t current =
        world.ecs().has<SkillCastComponent>(self) ? world.ecs().get<SkillCastComponent>(self).skill : kNoSkill;
    facts.alerted            = brain.alerted;
    facts.provoked           = provoked(world, self, brain);
    facts.hasTarget          = brain.target != self && world.ecs().tryGet<TransformComponent>(brain.target) != nullptr;
    facts.targetInSight      = sightTarget(world, self, brain, row) != self;
    facts.targetOutsideChase = facts.hasTarget && outsideChase(world, self, brain.target, row);
    facts.skillReady         = current != kNoSkill || skillReady(brain.skillIntervalMs, &row);
    facts.movingRule         = canAct(world, self) ? brain.movingRule : static_cast<int8_t>(-1);
    facts.lastAction         = facts.movingRule >= 0 ? AiAction::Idle : brain.lastAction;
    facts.hpPercent          = hpPercent(health);
    facts.inAttack           = state.state == RoleStateId::Attack;
    return facts;
}
// 怪物沿玩家共用的行走路径靠近目标，水平与纵深都重合时停止。
void writeMoveIntent(World& world, Entity self, FixedVec3 to)
{
    auto& intent        = world.ecs().get<IntentComponent>(self);
    const FixedVec3 from = world.ecs().get<TransformComponent>(self).position;
    const Fixed dx = to.x - from.x, dz = to.z - from.z;
    if (dx == Fixed{} && dz == Fixed{})
    {
        intent.move.mode     = MoveMode::Stop;
        intent.move.quadrant = ControlQuadrant::None;
        intent.move.angle    = 0;
        intent.move.targetPos = to;
        return;
    }
    intent.move.mode = MoveMode::Walk;
    intent.move.targetPos = to;
    // 方向由象限承载，斜率角只给 0–90°（0 轴对齐、90000 纯垂直）。
    intent.move.quadrant = dx >= Fixed{} ? (dz >= Fixed{} ? ControlQuadrant::UpRight : ControlQuadrant::DownRight)
                                             : (dz >= Fixed{} ? ControlQuadrant::UpLeft : ControlQuadrant::DownLeft);
    const Fixed deg = FixedMath::atan2Deg(absValue(dz), absValue(dx));
    intent.move.angle = static_cast<int32_t>((deg * Fixed::fromInt(1000)).toInt());
}
// 普通技能以配置下标标识，与特殊技能的类别分开。
SkillEntryKey monsterSkillEntry(size_t index)
{
    return {SkillEntryKind::Monster, static_cast<int32_t>(index)};
}
// 面向目标：仅改水平朝向。
void faceTarget(World& world, Entity self, Entity target)
{
    if (target.value == 0 || target == self)
        return;
    const auto* other = world.ecs().tryGet<TransformComponent>(target);
    if (!other)
        return;
    auto& transform = world.ecs().get<TransformComponent>(self);
    const Fixed dx  = other->position.x - transform.position.x;
    if (dx != Fixed{})
    {
        transform.towardX = dx > Fixed{} ? 1 : -1;
        transform.vectorX = Fixed::fromInt(transform.towardX);
    }
}
// 统一一次候选尝试；纯查询失败时不触发准备副作用，成功仅写预约。
std::optional<int32_t> reserveCast(World& world, Entity self, SkillEntryKey entry)
{
    const int32_t next = skill::rules::resolveCastSkill(world, self, entry);
    if (skill::rules::queryCastAvailability(world, self, next, CastSource::AiDirect) != skill::rules::CastAvailability::Ok)
        return std::nullopt;
    const auto prepared = skill::rules::prepareCast(world, self, next, CastSource::AiDirect);
    if (!prepared)
        return std::nullopt;
    auto& intent = world.ecs().get<IntentComponent>(self);
    intent.aiCastCandidates[0] = prepared->skillIndex;
    intent.aiCastCandidateCount = 1;
    intent.castSource = CastSource::AiDirect;
    return prepared->skillIndex;
}
// 待机技能需要敌人，警觉技能可在尚未锁定目标时启动。
bool castSpecial(World& world, Entity self, EnumMonsterSpecialSkill skill, const conf::battle::AiDef& row)
{
    if (!canAct(world, self))
        return false;
    const bool wake = skill == EnumMonsterSpecialSkill::Wake;
    if (!wake && candidates(world, self).empty())
        return false;
    const size_t otherIndex = wake ? 0 : 2;
    if (firstValue(row.otherSkillIds, otherIndex, -1) == -1)
        return false;
    if (!reserveCast(world, self, monsterSpecialKey(skill)))
        return false;
    const auto& brain = world.ecs().get<AiBrainComponent>(self);
    if (wake && brain.target == self)
    {
        const Entity spotted = sightTarget(world, self, brain, row);
        if (spotted != self)
            faceTarget(world, self, spotted);
    }
    else if (wake || brain.target != self)
        faceTarget(world, self, brain.target);
    return true;
}
// 按优先级降序、原索引升序准备；全部失败时同帧继续移动规则，成功后只提交一次。
bool castBest(World& world, Entity self, AiBrainComponent& brain, const conf::battle::AiDef& row)
{
    if (candidates(world, self).empty() || !canAct(world, self))
        return false;
    auto& intervals = brain.skillIntervalMs;
    if (intervals.empty())
        for (const auto& values : row.skillPriorityLevelCd)
            intervals.push_back(Fixed::fromInt(values.empty() ? row.skillInterval : values[0]));
    std::vector<size_t> ready;
    for (size_t i = 0; i < intervals.size(); ++i)
        if (intervals[i] <= Fixed{})
            ready.push_back(i);
    std::sort(ready.begin(), ready.end(), [&](size_t a, size_t b) {
        const auto pa = firstValue(row.skillPriorityLevel, a, 1), pb = firstValue(row.skillPriorityLevel, b, 1);
        return pa == pb ? a < b : pa > pb;
    });
    for (const size_t index : ready)
    {
        if (index >= row.skillIds.size() || firstValue(row.skillIds, index, -1) == -1)
            continue;
        const auto prepared = reserveCast(world, self, monsterSkillEntry(index));
        if (!prepared)
            continue;
        rules::completeCastSelection(world, self, *prepared);
        return true;
    }
    return false;
}
// 当前条目只预约一次续段；连段不重新选择槽位或重置优先级间隔。
bool continueCast(World& world, Entity self, const AiBrainComponent& brain)
{
    const auto& cast = world.ecs().get<SkillCastComponent>(self);
    if (cast.skill == kNoSkill || cast.nextSkill != kNoSkill || cast.switched || brain.target == self ||
        !hittable(world, brain.target) || !world.ecs().has<TransformComponent>(brain.target))
        return false;
    const auto& book = world.ecs().get<SkillBookComponent>(self);
    const auto& current = book.skills[static_cast<size_t>(cast.skill)];
    const auto entry = book.entries[static_cast<size_t>(current.slot)];
    return reserveCast(world, self, entry).has_value();
}
// 使用已通过半径门槛的偏移计算目标点；追击传入确定性的范围端点。
FixedVec3 calcMoveGoal(World& world, Entity self, Entity targetEntity, AiAction action, Fixed x, Fixed z)
{
    const bool patrol = action == AiAction::Patrol;
    const FixedVec3 selfPos = world.ecs().get<TransformComponent>(self).position;
    FixedVec3 center        = selfPos;
    if (!patrol)
    {
        const auto* target = world.ecs().tryGet<TransformComponent>(targetEntity);
        if (!target)
            return selfPos;
        center = target->position;
    }
    center.x += !patrol && center.x > selfPos.x ? -x : x;
    center.z += !patrol && center.z > selfPos.z ? -z : z;
    return calcPos(world, self, center);
}
// 目标点是否落在地图可移动区域内。
bool inMapMoveRange(World& world, FixedVec3 pos)
{
    const auto& map = world.ecs().singleton<MapRegion>();
    if (map.moveRanges.empty())
        return true;
    for (const auto& range : map.moveRanges)
        if (pos.x >= range.x && pos.x <= range.x + range.width && pos.z >= range.y &&
            pos.z <= range.y + range.height)
            return true;
    return false;
}
// 抽取移动到达后的停留延迟。
Fixed drawMoveDelay(World& world, AiAction action, const conf::battle::AiDef& row)
{
    const auto& delays = action == AiAction::Patrol ? row.patrolDelayTime
                                                    : (action == AiAction::Chase ? row.chaseDelayTime : row.alertDelayTime);
    if (delays.empty())
        return {};
    if (delays.size() == 1)
        return Fixed::fromInt(delays[0]);
    return rng::drawF(world, rng::DrawKind::AiWander, Fixed::fromInt(delays[0]), Fixed::fromInt(delays[1]));
}
// 到达判定的单轴容差至少为 1，低速也能结束移动。
Fixed singleFrameWalkStep(World& world, Entity self)
{
    const Fixed dt       = world.ecs().singleton<WorldClock>().dtMs;
    const auto& identity = world.ecs().get<IdentityComponent>(self);
    const auto* role     = conf::Config::instance().find<conf::battle::RoleDef>(identity.configId);
    Fixed step           = "1"_fx;
    if (role)
        step = role->velocity * conf::kWalkRate * dt;
    if (step < "1"_fx)
        step = "1"_fx;
    return step;
}
// 只在本次移动尝试中借用大脑，目标和停留进度跨帧保存在组件中。
class AgentMovement
{
public:
    // 移动过程不触发施法回调。
    AgentMovement(World& world, Entity self, AiBrainComponent& brain, const conf::battle::AiDef& row)
        : m_world(world), m_self(self), m_brain(brain), m_row(row)
    {}

    // 巡逻和游走按 X、Z 顺序各抽一次，偏移通过半径检查才抽延迟。追击直接取上界。
    bool start(AiAction action)
    {
        if (action == AiAction::Wander && m_brain.movingRule >= 0)
            return false;
        if (!canAct(m_world, m_self))
            return false;
        const bool patrol = action == AiAction::Patrol;
        const bool chase = action == AiAction::Chase;
        const auto& xs = patrol ? m_row.patrolScopeX : m_row.chaseScopeX;
        const auto& zs = patrol ? m_row.patrolScopeZ : m_row.chaseScopeZ;
        const Fixed x = chase ? bound(xs, 1) : rng::drawF(m_world, rng::DrawKind::AiWander, bound(xs, 0), bound(xs, 1));
        const Fixed z = chase ? bound(zs, 1) : rng::drawF(m_world, rng::DrawKind::AiWander, bound(zs, 0), bound(zs, 1));
        const auto* hitboxes = m_world.ecs().tryGet<HitboxesComponent>(m_self);
        const Fixed radius = hitboxes ? hitboxes->radius : Fixed{};
        if (!chase && absValue(x) < radius && absValue(z) < radius)
            return false;

        m_brain.moveDelayMs = drawMoveDelay(m_world, action, m_row);
        m_brain.moveWaitMs = {};
        m_brain.moveComplete = false;
        setGoal(action, x, z);
        return advance();
    }

    // 只有未到达的追击跟随目标重算落点，续行不重抽偏移和延迟。
    bool resume()
    {
        if (!canAct(m_world, m_self))
            return false;
        if (m_brain.lastAction == AiAction::Chase && !m_brain.moveComplete)
            setGoal(AiAction::Chase, bound(m_row.chaseScopeX, 1), bound(m_row.chaseScopeZ, 1));
        return advance();
    }

private:
    // 目标点不在可移动区域时原地等待，不能吸附到区域外。
    void setGoal(AiAction action, Fixed x, Fixed z)
    {
        m_brain.moveGoal = calcMoveGoal(m_world, m_self, m_brain.target, action, x, z);
        if (!inMapMoveRange(m_world, m_brain.moveGoal))
            m_brain.moveComplete = true;
    }

    // 撞墙或两轴均在一步以内时立即吸附，到达当帧即累计等待时间。
    bool advance()
    {
        const Fixed dt = m_world.ecs().singleton<WorldClock>().dtMs;
        auto& intent = m_world.ecs().get<IntentComponent>(m_self);
        if (!m_brain.moveComplete)
        {
            const auto* disp = m_world.ecs().tryGet<DisplacementComponent>(m_self);
            const bool hitWall = disp && disp->wall;
            auto& transform = m_world.ecs().get<TransformComponent>(m_self);
            const Fixed dx = m_brain.moveGoal.x - transform.position.x;
            const Fixed dz = m_brain.moveGoal.z - transform.position.z;
            const Fixed step = singleFrameWalkStep(m_world, m_self);
            if (!hitWall && (absValue(dx) > step || absValue(dz) > step))
            {
                writeMoveIntent(m_world, m_self, m_brain.moveGoal);
                return true;
            }
            transform.position.x = m_brain.moveGoal.x;
            transform.position.z = m_brain.moveGoal.z;
            m_brain.moveComplete = true;
            m_brain.moveWaitMs = {};
        }
        return waitAtGoal(intent.move, dt);
    }

    // 恰好达到停留时限仍占用移动规则，严格超过才结束。
    bool waitAtGoal(MoveIntent& move, Fixed dtMs)
    {
        move.mode = MoveMode::Stop;
        move.quadrant = ControlQuadrant::None;
        move.angle = 0;
        if (m_brain.alerted && m_brain.target != m_self)
            faceTarget(m_world, m_self, m_brain.target);
        m_brain.moveWaitMs += dtMs;
        return m_brain.moveWaitMs <= m_brain.moveDelayMs;
    }

    World& m_world;                     // 地图、时钟与随机流。
    Entity m_self;                      // 本次移动的角色。
    AiBrainComponent& m_brain;          // 目标点与停留进度。
    const conf::battle::AiDef& m_row;   // 移动区间与停留时限。
};

// 按警戒、激怒和候选者选择索敌目标。
void selectTarget(World& world, Entity self, AiBrainComponent& brain, const conf::battle::AiDef& row)
{
    const Entity taunt = sneerTarget(world, self);
    if (alive(world, taunt))
    {
        brain.target = taunt;
        return;
    }
    if (!brain.alerted && !provoked(world, self, brain))
    {
        brain.target = sightTarget(world, self, brain, row);
        return;
    }
    if (ordinaryTarget(world, self, brain.target))
        return;
    const auto enemies = candidates(world, self);
    if (enemies.empty())
    {
        brain.target = self;
        return;
    }
    brain.target = enemies[static_cast<size_t>(rng::drawN(world, rng::DrawKind::AiTarget, 0,
                                                            static_cast<int32_t>(enemies.size() - 1)))];
}
// 选择严格高于当前目标权重的有效攻击者，然后清空本周期记录。
void changeTarget(World& world, Entity self, AiBrainComponent& brain)
{
    Fixed best;
    for (const auto& value : brain.threat)
        if (value.source == brain.target && ordinaryTarget(world, self, value.source))
            best = value.damage;
    for (const auto& value : brain.threat)
        if (value.damage > best && ordinaryTarget(world, self, value.source))
        {
            best            = value.damage;
            brain.target  = value.source;
        }
    brain.threat.clear();
}
// 单角色一次决策。施法准备会同步触发 Buff，后续步骤通过句柄重新取组件。
class AgentDecision final : public BehaviorContext
{
public:
    // 本次使用入口选定的配置和帧时长。
    AgentDecision(World& world, Entity self, const conf::battle::AiDef& row)
        : m_world(world), m_self(self), m_row(row),
          m_tree(conf::Config::instance().getById<conf::battle::AiTreeDef>(row.treeId)),
          m_dtMs(world.ecs().singleton<WorldClock>().dtMs)
    {}

    // 先确定本帧意图目标，末尾的嘲讽和仇恨更新只影响后续决策。
    void update()
    {
        beginFrame();
        selectTarget(m_world, m_self, brain(), m_row);
        m_world.ecs().get<IntentComponent>(m_self).target = brain().target;
        if (canAct(m_world, m_self))
        {
            m_facts = gather(m_world, m_self, brain(), m_row);
            const bool handled = m_facts.inAttack ? continueCast(m_world, m_self, brain()) : tickTree();
            if (!handled)
                resumeMoveOrIdle();
        }
        else
            stopMove();
        updateTarget();
    }

private:
    AiBrainComponent& brain() { return m_world.ecs().get<AiBrainComponent>(m_self); }

    // 当帧先扣间隔和冷却。缺省意图为停止，保留上次的目标点。
    void beginFrame()
    {
        auto& agent = brain();
        for (Fixed& interval : agent.skillIntervalMs)
            interval = std::max(Fixed{}, interval - m_dtMs);
        rules::tickRuleCooldowns(std::span(agent.ruleCooldownMs).first(m_tree.nodes.front().children.size()), m_dtMs);
        auto& intent = m_world.ecs().get<IntentComponent>(m_self);
        intent.buttons.clear();
        intent.castSource = CastSource::PlayerKey;
        intent.presetSkillIndex = -1;
        intent.aiCastCandidates = {};
        intent.aiCastCandidateCount = 0;
        intent.move.mode = MoveMode::Stop;
        intent.move.quadrant = ControlQuadrant::None;
        intent.move.angle = 0;
    }

    // 每次决策借用当前配置，跨帧进度由大脑持有。
    bool tickTree()
    {
        if (auto* sink = m_world.aiTraceSink())
        {
            DecisionTrace trace(*sink, m_world.frame(), m_self);
            return BehaviorTree(m_tree).tick(*this, &trace) != BehaviorStatus::Failure;
        }
        return BehaviorTree(m_tree).tick(*this) != BehaviorStatus::Failure;
    }

    // 冷却和移动优先级都在条件采样前检查，跳过的分支不消耗随机数。
    bool canTry(uint8_t branch) const override
    {
        return (m_facts.movingRule < 0 || branch < m_facts.movingRule) &&
               m_world.ecs().get<AiBrainComponent>(m_self).ruleCooldownMs[branch] <= Fixed{};
    }

    // 同帧后续分支共享动作尝试前的采样。
    bool test(const conf::battle::AiNodeDef& node) override
    {
        return evaluateCondition(m_world, m_facts, node);
    }

    // 首次警戒只刷新目标相关判断，其余判断继续用尝试动作前的采样。
    void enterAlert() override
    {
        m_alertBranch = true;
        auto& agent = brain();
        if (agent.alerted)
            return;
        agent.alerted = true;
        m_facts.alerted = true;
        if (agent.target == m_self)
            selectTarget(m_world, m_self, agent, m_row);
        m_facts.hasTarget = agent.target != m_self && m_world.ecs().tryGet<TransformComponent>(agent.target) != nullptr;
        m_facts.targetOutsideChase = m_facts.hasTarget && outsideChase(m_world, m_self, agent.target, m_row);
        m_world.ecs().get<IntentComponent>(m_self).target = agent.target;
    }

    // 冷却从尝试开始计。警戒分支失败才解除移动限制，让后续分支当帧接管。
    BehaviorStatus act(const conf::battle::AiNodeDef& node, uint8_t branch) override
    {
        if (node.cooldownMs > 0)
            brain().ruleCooldownMs[branch] = Fixed::fromInt(node.cooldownMs);
        using Kind = conf::battle::AiNodeKind;
        switch (node.kind)
        {
        case Kind::Idle:
            return attempt(AiAction::Idle, branch);
        case Kind::CastWakeSkill:
            return attempt(AiAction::CastWakeSkill, branch);
        case Kind::CastIdleSkill:
            return attempt(AiAction::CastIdleSkill, branch);
        case Kind::CastBestSkill:
            return attempt(AiAction::CastBestSkill, branch);
        case Kind::Chase:
            return attempt(AiAction::Chase, branch);
        case Kind::Patrol:
            return attempt(AiAction::Patrol, branch);
        case Kind::Wander:
            return attempt(AiAction::Wander, branch);
        case Kind::Selector:
        case Kind::Sequence:
        case Kind::Always:
        case Kind::Alerted:
        case Kind::Provoked:
        case Kind::HasTarget:
        case Kind::TargetInSight:
        case Kind::TargetOutsideChase:
        case Kind::SkillReady:
        case Kind::LastActionIs:
        case Kind::HpBelowPercent:
        case Kind::ChancePercent:
        case Kind::EnterAlert:
            break;
        }
        MG_ASSERT(false && "Expected an AI action node");
        return BehaviorStatus::Failure;
    }

    // 施法准备可能使组件引用失效，动作返回后重新取得大脑。
    BehaviorStatus attempt(AiAction action, uint8_t branch)
    {
        if (!tryAction(action))
        {
            if (m_alertBranch)
            {
                stopMove();
                m_facts.movingRule = -1;
                m_alertBranch = false;
            }
            return BehaviorStatus::Failure;
        }
        auto& updated = brain();
        updated.lastAction = action;
        if (isMoveAction(action))
        {
            updated.movingRule = static_cast<int8_t>(branch);
            return BehaviorStatus::Running;
        }
        stopMove();
        return BehaviorStatus::Success;
    }

    // 命中规则仍可能启动失败，调用方据此继续尝试后续规则。
    bool tryAction(AiAction action)
    {
        switch (action)
        {
        case AiAction::Idle:
            return false;
        case AiAction::CastWakeSkill:
            return castSpecial(m_world, m_self, EnumMonsterSpecialSkill::Wake, m_row);
        case AiAction::CastIdleSkill:
            return castSpecial(m_world, m_self, EnumMonsterSpecialSkill::Idle, m_row);
        case AiAction::CastBestSkill:
            return castBest(m_world, m_self, brain(), m_row);
        case AiAction::Patrol:
        case AiAction::Chase:
        case AiAction::Wander:
            return AgentMovement(m_world, m_self, brain(), m_row).start(action);
        }
        MG_ASSERT(false && "Invalid AI action");
        return false;
    }

    // 中断移动本身不改变最后动作。
    void stopMove()
    {
        auto& agent = brain();
        agent.movingRule = -1;
        agent.moveComplete = false;
    }

    // 续招或规则尝试都未成功时，先让已有移动续行，等待结束不再额外转向。
    void resumeMoveOrIdle()
    {
        auto& agent = brain();
        if (agent.movingRule >= 0)
        {
            if (!AgentMovement(m_world, m_self, agent, m_row).resume())
            {
                stopMove();
                agent.lastAction = AiAction::Idle;
            }
            return;
        }
        agent.lastAction = AiAction::Idle;
        if (agent.alerted && agent.target != m_self)
            faceTarget(m_world, m_self, agent.target);
    }

    // 有效嘲讽冻结换目标计时。每帧最多结算一个十秒周期，超出部分留到下帧。
    void updateTarget()
    {
        const Entity taunt = sneerTarget(m_world, m_self);
        if (alive(m_world, taunt))
        {
            brain().target = taunt;
            return;
        }
        Fixed& elapsed = brain().changeTargetMs;
        elapsed += m_dtMs;
        if (elapsed >= Fixed::fromInt(10000))
        {
            elapsed -= Fixed::fromInt(10000);
            changeTarget(m_world, m_self, brain());
        }
    }

    World& m_world;                    // 本次决策所属的战斗。
    Entity m_self;                     // 当前角色句柄。
    const conf::battle::AiDef& m_row;  // 按角色难度选定的配置。
    const conf::battle::AiTreeDef& m_tree; // 冷却和决策使用同一份分支顺序。
    Fixed m_dtMs;                      // 冷却和换目标共用的帧时长。
    AiFacts m_facts;                   // 同次决策共享的条件快照。
    bool m_alertBranch = false;        // 当前分支是否执行过警戒节点。
};

// 按配置展开怪物技能簿：普通技能按配置下标标识，特殊技能按警觉/备用/待机标识。
void buildMonsterSkillBook(World& world, Entity entity, const conf::battle::AiDef& ai)
{
    SkillBookComponent book;

    const auto addSlot = [&](int32_t firstId, SkillEntryKey key, const std::vector<int32_t>* aiIds) {
        if (firstId == -1)
            return;
        const int32_t slotIndex = static_cast<int32_t>(book.entries.size());
        book.entries.push_back(key);
        std::vector<int32_t> visited;
        int32_t id   = firstId;
        int32_t step = 1;
        const size_t start = book.skills.size();
        while (id != -1)
        {
            const auto* def = conf::Config::instance().find<conf::battle::SkillDef>(id);
            if (!def)
                break;
            if (std::find(visited.begin(), visited.end(), id) != visited.end())
            {
                MG_LOG_E("Cyclic next_skill configuration for skill {}", id);
                break;
            }
            visited.push_back(id);
            SkillRuntime rt;
            rt.slot         = slotIndex;
            rt.configId     = id;
            rt.step         = step;
            rt.stepCount    = 1;
            rt.link         = 1;
            rt.mode         = 1;
            rt.releaseMax   = def->charges == -1 ? 1 : std::max(1, def->charges);
            rt.releaseCount = rt.releaseMax;
            rt.coldMaxTime  = Fixed::fromInt(def->cdMs);
            rt.cd           = {};
            const int32_t aiId =
                aiIds && static_cast<size_t>(step - 1) < aiIds->size() ? (*aiIds)[static_cast<size_t>(step - 1)] : -1;
            skill::rules::initSkillAiRuntime(world, entity, rt, aiId, false);
            book.skills.push_back(std::move(rt));
            ++step;
            id = def->next;
        }
        for (size_t i = start; i < book.skills.size(); ++i)
            book.skills[i].stepCount = step - 1;
        if (start < book.skills.size())
        {
            for (size_t i = start; i < book.skills.size(); ++i)
                book.skills[i].finally = false;
            book.skills.back().finally = true;
        }
    };

    for (size_t i = 0; i < ai.skillIds.size(); ++i)
        addSlot(firstValue(ai.skillIds, i, -1), monsterSkillEntry(i),
                i < ai.skillAiIds.size() ? &ai.skillAiIds[i] : nullptr);
    static constexpr EnumMonsterSpecialSkill kOtherSkills[] = {EnumMonsterSpecialSkill::Wake, EnumMonsterSpecialSkill::Backup, EnumMonsterSpecialSkill::Idle};
    for (size_t j = 0; j < ai.otherSkillIds.size() && j < 3; ++j)
        addSlot(firstValue(ai.otherSkillIds, j, -1), monsterSpecialKey(kOtherSkills[j]), nullptr);

    world.ecs().add(entity, std::move(book));
}
}  // namespace

namespace rules
{
// 难度从 1 起算，零或越界时使用最后一项。
int32_t resolveAiId(const conf::battle::RoleDef& role, int32_t aiDifficulty)
{
    if (role.aiId.empty())
        return 0;
    const size_t difficulty = aiDifficulty > 0 && static_cast<size_t>(aiDifficulty) <= role.aiId.size()
                                  ? static_cast<size_t>(aiDifficulty - 1)
                                  : role.aiId.size() - 1;
    return role.aiId[difficulty];
}

// 冷却恰好归零的规则本帧即可尝试。
void tickRuleCooldowns(std::span<Fixed> ruleCooldownMs, Fixed dtMs)
{
    for (Fixed& remaining : ruleCooldownMs)
        if (remaining > Fixed{})
            remaining = remaining > dtMs ? remaining - dtMs : Fixed{};
}

// 未启用、配置缺失或失控时，保留原意图与计时。
void updateAgent(World& world, Entity entity)
{
    auto& ecs      = world.ecs();
    auto* brain    = ecs.tryGet<AiBrainComponent>(entity);
    if (!brain || !brain->enabled)
        return;
    const auto* row = conf::Config::instance().find<conf::battle::AiDef>(brain->aiId);
    if (!row)
        return;
    if (ecs.has<StatusFlagsComponent>(entity) && !ecs.get<StatusFlagsComponent>(entity).canControl())
        return;

    AgentDecision(world, entity, *row).update();
}

// 普通技能准备成功后，同优先级的技能一起进入各自的间隔。
void completeCastSelection(World& world, Entity entity, int32_t skillIndex)
{
    auto* brain = world.ecs().tryGet<AiBrainComponent>(entity);
    if (!brain)
        return;
    const auto& row = conf::Config::instance().getById<conf::battle::AiDef>(brain->aiId);
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto& skill = book.skills[static_cast<size_t>(skillIndex)];
    for (size_t index = 0; index < row.skillIds.size(); ++index)
    {
        if (book.entries[static_cast<size_t>(skill.slot)] != monsterSkillEntry(index))
            continue;
        faceTarget(world, entity, brain->target);
        const auto priority = firstValue(row.skillPriorityLevel, index, 1);
        for (size_t i = 0; i < row.skillPriorityLevel.size(); ++i)
            if (firstValue(row.skillPriorityLevel, i, 1) == priority)
            {
                if (brain->skillIntervalMs.size() <= i)
                    brain->skillIntervalMs.resize(i + 1);
                brain->skillIntervalMs[i] = Fixed::fromInt(firstValue(row.skillPriorityLevelCd, i, row.skillInterval));
            }
        return;
    }
}

// 按首次出现顺序累计仇恨，允许减少但不低于零。
void addThreat(World& world, Entity entity, Entity source, Fixed damage)
{
    auto* brain = world.ecs().tryGet<AiBrainComponent>(entity);
    if (!brain)
        return;
    for (auto& record : brain->threat)
        if (record.source == source)
        {
            record.damage = std::max(Fixed{}, record.damage + damage);
            return;
        }
    brain->threat.push_back({source, std::max(Fixed{}, damage)});
}

// 只为已配置 AI 的角色补齐决策与施法组件，已有技能簿不重建。
void ensureBrain(World& world, Entity entity, int32_t aiDifficulty)
{
    if (world.ecs().has<AiBrainComponent>(entity))
        return;
    const auto& identity = world.ecs().get<IdentityComponent>(entity);
    const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(identity.configId);
    if (!role || role->aiId.empty())
        return;
    const int32_t aiId = resolveAiId(*role, aiDifficulty);
    const auto* ai     = conf::Config::instance().find<conf::battle::AiDef>(aiId);
    if (!ai)
        return;
    if (ai->skillIds.size() > kAiCastCandidateCapacity)
    {
        MG_LOG_E("AI {} has {} skill slots, exceeding candidate capacity {}", aiId, ai->skillIds.size(),
                 kAiCastCandidateCapacity);
        MG_ASSERT(false && "AI skill slots exceed candidate capacity");
        return;
    }
    if (!world.ecs().has<SkillBookComponent>(entity))
        buildMonsterSkillBook(world, entity, *ai);
    if (!world.ecs().has<SkillCastComponent>(entity))
        world.ecs().add(entity, SkillCastComponent{});
    if (!world.ecs().has<ActionTimelineComponent>(entity))
        world.ecs().add(entity, ActionTimelineComponent{});

    AiBrainComponent brain;
    brain.aiId   = aiId;
    brain.target = entity;
    // 首次决策开始时就要扣减各槽的初始间隔。
    for (const auto& values : ai->skillPriorityLevelCd)
        brain.skillIntervalMs.push_back(Fixed::fromInt(values.empty() ? ai->skillInterval : values.front()));
    world.ecs().add(entity, std::move(brain));
}
}  // namespace rules
}  // namespace mugen::sim::ai
