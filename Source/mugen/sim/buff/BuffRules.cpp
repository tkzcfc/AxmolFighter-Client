#include "mugen/sim/buff/BuffInternal.h"
#include "mugen/sim/base/Rng.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/MacroDefinition.h"
#include <algorithm>
#include <utility>

namespace mugen::sim::buff::detail
{
namespace
{
using namespace conf::battle;

// 子效果的合法目标在运行边界校验，不将未支持的代码解释为自身。
bool validateChildTarget(int32_t selector)
{
    const bool valid = selector >= 1 && selector <= 9;
    if (!valid)
    {
        MG_LOG_E("Unsupported child buff target selector {}", selector);
        MG_ASSERT(valid && "Child buff target selector must be in the supported range 1..9");
    }
    return valid;
}

// 角色组按创建顺序选择；敌友列表才排除死亡，直接自身仍可用于死亡清理。
std::vector<Entity> childTargets(const World& world, Entity holder, Entity eventTarget, int32_t selector)
{
    std::vector<Entity> targets;
    if (selector == 1 || selector == 8)
    {
        if (world.ecs().alive(holder) && (selector == 1 || eventTarget == holder))
            targets.push_back(holder);
        return targets;
    }
    const auto* holderId = world.ecs().tryGet<IdentityComponent>(holder);
    if (!holderId)
        return targets;
    const IdentityComponent identity = *holderId;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& candidate) {
        if (candidate.kind != SpawnKind::Role || world.ecs().has<InactiveComponent>(entity) ||
            world.ecs().has<DespawningComponent>(entity))
            return;
        if (selector >= 2 && selector <= 5)
        {
            if (const auto* health = world.ecs().tryGet<HealthComponent>(entity); health && health->dead)
                return;
        }
        bool selected = false;
        switch (selector)
        {
        case 2:
            selected = entity == eventTarget && hasAny(identity.hostileMask, candidate.camp);
            break;
        case 3:
            selected = entity == eventTarget && identity.camp == candidate.camp;
            break;
        case 4:
            selected = identity.camp == candidate.camp;
            break;
        case 5:
            selected = hasAny(identity.hostileMask, candidate.camp);
            break;
        case 6:
            selected = candidate.roleType == EntityRoleType::kBoss;
            break;
        case 7:
            selected = candidate.roleType == EntityRoleType::kMonster || candidate.roleType == EntityRoleType::kElite;
            break;
        case 9:
            selected = true;
            break;
        default:
            break;
        }
        if (selected)
            targets.push_back(entity);
    });
    return targets;
}
}  // namespace

// 路由目标不构成孩子的事件历史；绑定与事件技能事实沿用调用方已有约定。
void admitChild(World& world, Entity holder, Entity eventTarget, int32_t id, BuffContext context)
{
    const auto* def = buffDef(id);
    if (!def)
        return;
    const int32_t selector = def->admission.target;
    if (!validateChildTarget(selector))
        return;
    context.applicator = holder;
    context.target = {};
    const auto targets = childTargets(world, holder, eventTarget, selector);
    for (const Entity target : targets)
        rules::admit(world, target, id, context);
}

// 实体反响只接受明确支持的角色组，每个接收者独立准入而不继承调用历史。
void admitEntityBuff(World& world, Entity holder, int32_t id)
{
    const auto* def = buffDef(id);
    if (!def)
        return;
    const int32_t selector = def->admission.target;
    const bool supported = selector == 1 || selector == 4 || selector == 5 ||
                           selector == 6 || selector == 7 || selector == 9;
    if (!supported)
    {
        MG_LOG_E("Unsupported entity buff target selector {}", selector);
        MG_ASSERT(supported && "Entity buff target selector must be one of 1, 4, 5, 6, 7, 9");
        return;
    }
    const auto targets = childTargets(world, holder, {}, selector);
    for (const Entity target : targets)
        rules::admit(world, target, id, BuffContext{});
}

// 每个真实层退出都保持重入保护；最后一层才交给实例终结入口。
int32_t removeLayers(World& world, Entity entity, uint32_t serial, int32_t count, bool force, RemovalPulse pulse)
{
    if (count <= 0)
        return 0;
    auto* inst = findInstance(world, entity, serial);
    const auto* def = inst ? buffDef(inst->id) : nullptr;
    if (!inst || inst->removing || !def)
        return 0;
    int32_t left = !force && def->admission.removeAllStacks ? inst->stacks : std::min(count, inst->stacks);
    int32_t removed = 0;
    const auto onExit = def->onExit;
    const auto persistent = def->persistent;
    inst->removing = true;
    Exec exec;
    exec.world  = &world;
    exec.self   = entity;
    exec.serial = serial;
    while (left > 0 && inst->stacks > 1)
    {
        --inst->stacks;
        --left;
        ++removed;
        // 每层都有独立的受保护 Exit；上一层退出中新装的回调仍受下一层退出影响。
        exitSummonCallbacks(world, entity, serial);
        inst = findInstance(world, entity, serial);
        if (!inst)
            return removed;
        exitChildren(world, entity, serial, true);
        runOps(exec, onExit);
        inst = findInstance(world, entity, serial);
        if (!inst)
            return removed;
    }
    inst->removing = false;
    if (left > 0)
    {
        // 最终删除同步接手保护，执行最后一层 Exit 并发出唯一删除事实。
        destroySerial(world, entity, serial, pulse);
        return removed + 1;
    }
    if (!inst->latched)
        return removed;
    if (world.ecs().has<StatsComponent>(entity))
    {
        auto& mods = world.ecs().get<StatsComponent>(entity).mods;
        std::erase_if(mods, [serial](const StatMod& mod) { return mod.source == serial; });
    }
    for (const auto& op : persistent)
        if (op.kind == BuffOpKind::Stat || op.kind == BuffOpKind::HpLock)
            execOp(exec, op);
    return removed;
}

// 默认掉层仍按配置去一层或全部层；非末层不额外发出行为脉冲。
void dropLayer(World& world, Entity entity, uint32_t serial)
{
    removeLayers(world, entity, serial, 1, false);
}

// 先收集当前标识的匹配，再逐个重查；移除不追踪旧目标或父级引用计数。
int32_t removeChild(World& world, Entity holder, Entity eventTarget, int32_t id, RemovalPulse pulse)
{
    const auto* requested = buffDef(id);
    if (!requested)
        return 0;
    const int32_t selector = requested->admission.target;
    const int32_t priority = requested->admission.priority;
    if (!validateChildTarget(selector))
        return 0;
    std::vector<std::pair<Entity, uint32_t>> matches;
    for (const Entity target : childTargets(world, holder, eventTarget, selector))
        if (const auto* list = world.ecs().tryGet<BuffListComponent>(target))
            for (const auto& inst : list->instances)
                if (inst.id == id && !inst.removing)
                    matches.emplace_back(target, inst.serial);
    int32_t removed = 0;
    for (const auto& [target, serial] : matches)
    {
        const auto* inst = findInstance(world, target, serial);
        const auto* current = inst ? buffDef(inst->id) : nullptr;
        if (!inst || inst->removing || inst->id != id || !current)
            continue;
        if (current->admission.priority <= priority)
        {
            const bool finalLayer = inst->stacks <= 1 || current->admission.removeAllStacks;
            if (removeLayers(world, target, serial, 1, false, pulse) == 0)
                continue;
            ++removed;
            // 普通子移除的末层脉冲由终结入口负责，非末层在此发出一次。
            if (!finalLayer && pulse == RemovalPulse::Emit)
            {
                BuffContext context;
                context.target = target;
                rules::fire(world, target, TriggerPoint::RemoveBuff, context);
            }
        }
    }
    return removed;
}
}  // namespace mugen::sim::buff::detail

namespace mugen::sim::buff::rules
{
namespace
{
using namespace conf::battle;
using detail::Exec;
using detail::buffDef;
using detail::destroySerial;
using detail::dropLayer;
using detail::evalPredicate;
using detail::execOp;
using detail::findAbility;
using detail::findInstance;
using detail::onHook;
using detail::runOps;
using detail::triggerAbility;

int32_t constexpr kEnter = static_cast<int32_t>(BuffHook::Enter);
int32_t constexpr kTick   = static_cast<int32_t>(BuffHook::Tick);

// 区域过滤。空或首项 −1 表示全部通过。
bool areaOk(const std::vector<int32_t>& mask, int32_t fightType)
{
    if (mask.empty() || mask.front() == -1)
        return true;
    bool listed = false;
    for (size_t i = 1; i < mask.size(); ++i)
        if (mask[i] == fightType)
            listed = true;
    if (mask.front() == 0)
        return !listed;
    if (mask.front() == 1)
        return listed;
    return true;
}

// 准入条件。监视类条件在 Watch 上，这里只看激活条件。
bool conditionsOk(World& world, Entity entity, uint32_t serial, const BuffDef& def)
{
    Exec exec;
    exec.world  = &world;
    exec.self   = entity;
    exec.serial = serial;
    for (const auto& pred : def.activation.conditions)
        if (!evalPredicate(detail::Query{*exec.world, exec.self, exec.serial, exec.reg, exec.fromAbility}, pred))
            return false;
    return true;
}

// 重复添加。优先级不够则保持旧实例。
void resetInstance(World& world, Entity entity, uint32_t serial, const BuffDef& incoming)
{
    auto* inst = findInstance(world, entity, serial);
    const auto* oldDef = inst ? buffDef(inst->id) : nullptr;
    if (!inst || !oldDef)
        return;
    if (oldDef->admission.priority > incoming.admission.priority)
        return;
    const int32_t oldId = inst->id;
    const auto* initial = buffDef(inst->initialId);
    const bool sustain  = oldDef->admission.ruleBuffType == 1;
    if (oldId != incoming.id)
        onHook(world, entity, serial, static_cast<int32_t>(BuffHook::Exit));
    inst = findInstance(world, entity, serial);
    if (!inst)
        return;
    if (incoming.admission.resetType == 0)
        return;
    const int32_t reset = incoming.admission.resetType;
    const int32_t cap   = initial ? initial->admission.maxStacks : oldDef->admission.maxStacks;
    if (reset >= 4 && inst->stacks < cap)
        ++inst->stacks;
    if (reset == 1 || reset == 2 || reset == 6 || reset == 7)
        inst->times = 0;
    if (reset == 1 || reset == 3 || reset == 5 || reset == 7)
        inst->interval = {};
    if (!sustain || incoming.lifecycle.times == -1 ||
        (inst->maxTimes != -1 && inst->maxTimes - inst->times < incoming.lifecycle.times))
    {
        inst->maxTimes    = incoming.lifecycle.times;
        inst->maxInterval = incoming.lifecycle.intervalSec;
    }
    inst->id = incoming.id;
    if (oldId != incoming.id || reset >= 4)
    {
        const bool dead = world.ecs().has<HealthComponent>(entity) && world.ecs().get<HealthComponent>(entity).dead;
        if ((incoming.admission.addType == 1 || !dead) && conditionsOk(world, entity, serial, incoming))
            onHook(world, entity, serial, kEnter);
    }
}

// 与本次事件匹配的实例。
bool accepts(World& world, Entity entity, BuffInstance& inst, const BuffDef& initial, const BuffDef& current,
             TriggerPoint point, const BuffContext& context)
{
    const bool begin = initial.activation.beginOn == point;
    const bool end   = initial.activation.endOn == point;
    if (!begin && !end)
        return false;
    const int32_t filter = current.activation.eventFilter;
    if (filter != 0 && inst.eventTarget != context.target)
    {
        if (filter == 8)
        {
            if (entity != context.target)
                return false;
        }
        else
        {
            int32_t campClass = 8;
            if (context.target.value != 0 && context.target != entity && world.ecs().has<IdentityComponent>(entity) &&
                world.ecs().has<IdentityComponent>(context.target))
            {
                campClass = world.ecs().get<IdentityComponent>(entity).camp ==
                                    world.ecs().get<IdentityComponent>(context.target).camp
                                ? 3
                                : 2;
            }
            if (campClass != filter)
                return false;
        }
    }
    if (current.admission.binding == 1 && inst.boundSkill != context.skillId)
        return false;
    return true;
}

// 事件目标仅在非空时替换，施加者与绑定技能保持准入时的归属。
void writeEvent(BuffInstance& inst, const BuffContext& context)
{
    if (context.target.value != 0)
        inst.eventTarget = context.target;
    inst.skillId          = context.skillId;
    inst.effectId         = context.effectId;
    inst.damage           = context.damage;
    inst.tpSpent          = context.tpSpent;
    inst.critical         = context.critical;
    inst.targetDead       = context.targetDead;
    inst.artifactId       = context.artifactId;
    inst.artifactIndex    = context.artifactIndex;
}

// 同类状态的 End/Start 保留未完成时间，其他状态的 Start 重置各类别。
StateKind stateTimerCategory(RoleStateId state)
{
    if (state == RoleStateId::GetUp)
        return StateKind::GetUp;
    if (state == RoleStateId::Hit || state == RoleStateId::HitSwitch)
        return StateKind::HitRepel;
    if (state == RoleStateId::HitUp || state == RoleStateId::HitDown)
        return StateKind::HitFly;
    return StateKind::None;
}

// 状态通知不运行回调，也不借用激活条件或写入事件上下文。
void updateStateTimers(World& world, Entity entity, RoleStateId state, bool started)
{
    auto* list = world.ecs().tryGet<BuffListComponent>(entity);
    if (!list)
        return;
    const StateKind category = stateTimerCategory(state);
    for (auto& inst : list->instances)
    {
        if (inst.removing)
            continue;
        const auto* def = buffDef(inst.id);
        if (!def)
            continue;
        for (const auto& op : def->watch)
        {
            if (op.kind != BuffOpKind::StateTimer || op.state == StateKind::None)
                continue;
            bool& valid = op.state == StateKind::GetUp      ? inst.getUpValid
                          : op.state == StateKind::HitRepel ? inst.repelValid
                                                            : inst.flyValid;
            if (started)
            {
                valid = op.state == category;
                if (!valid)
                {
                    Fixed& elapsed = op.state == StateKind::GetUp      ? inst.getUpSec
                                     : op.state == StateKind::HitRepel ? inst.repelSec
                                                                       : inst.flySec;
                    elapsed = {};
                }
            }
            else if (op.state == category)
                valid = false;
        }
    }
}

// 阈值完成后广播类别，不使用绑定能力键。
TriggerPoint stateTimerPoint(StateKind category)
{
    switch (category)
    {
    case StateKind::None:
        return TriggerPoint::None;
    case StateKind::GetUp:
        return TriggerPoint::GetUp;
    case StateKind::HitRepel:
        return TriggerPoint::HitRepel;
    case StateKind::HitFly:
        return TriggerPoint::HitFly;
    }
    MG_ASSERT(false && "Unknown state timer category");
    return TriggerPoint::None;
}

// 只接收基础推进已通过门控的更新；每个监视条件在本次子回调前求值一次。
void runWatches(World& world, Entity entity, uint32_t serial, Fixed seconds)
{
    std::vector<BuffOp> watches;
    {
        const auto* inst = findInstance(world, entity, serial);
        const auto* def = inst ? buffDef(inst->id) : nullptr;
        if (!inst || inst->removing || !def)
            return;
        watches = def->watch;
    }
    Exec exec;
    exec.world  = &world;
    exec.self   = entity;
    exec.serial = serial;
    for (size_t i = 0; i < watches.size(); ++i)
    {
        {
            const auto* inst = findInstance(world, entity, serial);
            if (!inst || inst->removing)
                return;
        }
        const auto& op = watches[i];
        if (op.kind == BuffOpKind::Watch)
        {
            bool pass = true;
            for (const auto& pred : op.predicates)
                if (!evalPredicate(detail::Query{*exec.world, exec.self, exec.serial, exec.reg, exec.fromAbility}, pred))
                    pass = false;
            Entity target;
            BuffContext child;
            {
                auto* inst = findInstance(world, entity, serial);
                if (!inst || inst->removing)
                    return;
                const uint32_t mask = 1u << static_cast<uint32_t>(i);
                const bool prev = (inst->watchBits & mask) != 0;
                if (op.watch == WatchMode::Latched && pass == prev)
                    continue;
                if (pass)
                    inst->watchBits |= mask;
                else
                    inst->watchBits &= ~mask;
                target = inst->eventTarget;
                child.boundSkill = inst->boundSkill;
                child.frontSkillId = inst->skillId > 0 ? inst->skillId : 0;
            }
            for (const int32_t id : op.ids)
            {
                {
                    const auto* inst = findInstance(world, entity, serial);
                    if (!inst || inst->removing)
                        return;
                }
                if (pass)
                    detail::admitChild(world, entity, target, id, child);
                else
                    detail::removeChild(world, entity, target, id);
            }
        }
        else if (op.kind == BuffOpKind::StateTimer && op.state != StateKind::None)
        {
            const StateKind category = op.state;
            const auto ids = op.ids;
            const TriggerPoint point = stateTimerPoint(category);
            Entity target;
            BuffContext child;
            {
                auto* inst = findInstance(world, entity, serial);
                if (!inst || inst->removing)
                    return;
                bool& valid = category == StateKind::GetUp      ? inst->getUpValid
                              : category == StateKind::HitRepel ? inst->repelValid
                                                                : inst->flyValid;
                if (!valid)
                    continue;
                Fixed& elapsed = category == StateKind::GetUp      ? inst->getUpSec
                                 : category == StateKind::HitRepel ? inst->repelSec
                                                                   : inst->flySec;
                elapsed += seconds;
                if (elapsed < detail::evalValue(
                                  detail::Query{*exec.world, exec.self, exec.serial, exec.reg, exec.fromAbility}, op.value))
                    continue;
                target = inst->eventTarget;
                child.boundSkill = inst->boundSkill;
                child.frontSkillId = inst->skillId > 0 ? inst->skillId : 0;
                // 先提交停表与清理所有权；子回调中的新 Start 不可被事后重置。
                valid = false;
                elapsed = {};
                inst->watchBits |= 1u << static_cast<uint32_t>(i);
            }
            for (const int32_t id : ids)
            {
                {
                    const auto* inst = findInstance(world, entity, serial);
                    if (!inst || inst->removing)
                        break;
                }
                detail::admitChild(world, entity, target, id, child);
            }
            // 已提交的类别脉冲属于持有者，父效果在子回调中移除也不撤回它。
            if (world.ecs().alive(entity))
                fire(world, entity, point, BuffContext{});
        }
    }
}

// 周期推进。语义与旧的秒制生命周期一致。
void advanceOne(World& world, Entity entity, uint32_t serial, Fixed seconds)
{
    auto* inst = findInstance(world, entity, serial);
    const auto* def = inst ? buffDef(inst->id) : nullptr;
    if (!inst || !def || inst->removing)
        return;
    const bool dead = world.ecs().has<HealthComponent>(entity) && world.ecs().get<HealthComponent>(entity).dead;
    const Entity applicator = inst->applicator;
    if (def->admission.addType == 2 &&
        (dead || (world.ecs().alive(applicator) && world.ecs().has<HealthComponent>(applicator) &&
                  world.ecs().get<HealthComponent>(applicator).dead)))
    {
        destroySerial(world, entity, serial);
        return;
    }
    if (dead && def->admission.addType != 1)
        return;
    if (!inst->active || inst->maxTimes < -1 || inst->maxInterval < Fixed{} ||
        (inst->maxTimes == 0 && inst->maxInterval == Fixed{}))
        return;
    if (inst->maxInterval > Fixed{})
    {
        if (inst->interval < inst->maxInterval)
        {
            inst->interval += seconds;
            // 初次 Enter 已把次数计满，本帧就掉一层（旧实现 finishEnter 在每次推进后都查）。
            if (inst->maxTimes > 0 && inst->times >= inst->maxTimes)
            {
                inst->times = 0;
                dropLayer(world, entity, serial);
            }
            return;
        }
        inst->interval -= inst->maxInterval;
    }
    if (inst->maxTimes == -1)
    {
        if (inst->innerCd > Fixed{})
        {
            // 超大内置冷却在定点里饱和到最大值。累加器已等于上限时再加 dt 会溢出；
            // 已达上限即视为本次到期，与先加后比且加法不溢出时的结果相同。
            if (inst->innerElapsed < inst->innerCd)
            {
                inst->innerElapsed += seconds;
                if (inst->innerElapsed < inst->innerCd)
                    return;
            }
            inst->innerElapsed = {};
        }
        runWatches(world, entity, serial, seconds);
        inst = findInstance(world, entity, serial);
        def = inst ? buffDef(inst->id) : nullptr;
        if (!inst || inst->removing || !def)
            return;
        if (conditionsOk(world, entity, serial, *def))
            onHook(world, entity, serial, kTick);
        return;
    }
    if (inst->maxTimes == 0)
    {
        dropLayer(world, entity, serial);
        return;
    }
    inst = findInstance(world, entity, serial);
    if (!inst)
        return;
    ++inst->times;
    if (conditionsOk(world, entity, serial, *def))
        onHook(world, entity, serial, kEnter);
    inst = findInstance(world, entity, serial);
    if (!inst)
        return;
    if (inst->maxTimes > 0 && inst->times >= inst->maxTimes)
    {
        inst->times = 0;
        dropLayer(world, entity, serial);
    }
}

// 能力按实例推进；同步触发前后只保留值和序号，不借用列表存储。
void advanceAbility(World& world, Entity holder, uint32_t serial, Fixed seconds)
{
    if (world.ecs().has<DespawningComponent>(holder) || world.ecs().has<InactiveComponent>(holder) ||
        room::rules::roleUpdatesBlocked(world, holder))
        return;
    // 死亡门控只依赖当前规范事实，不依赖表现层是否采样过死亡变化。
    if (const auto* health = world.ecs().tryGet<HealthComponent>(holder); health && health->dead)
        return;
    Fixed interval;
    int32_t spineInterval = 0;
    bool ready = false;
    {
        auto* ability = findAbility(world, holder, serial);
        if (!ability)
            return;
        if (ability->cdLeft > Fixed{})
            ability->cdLeft = std::max(Fixed{}, ability->cdLeft - seconds);
        if (const auto* def = conf::Config::instance().find<AbilityDef>(ability->id))
        {
            interval = def->intervalSec;
            spineInterval = def->presentation.spineInterval;
        }
        if (interval > Fixed{})
        {
            ability->elapsed += seconds;
            ready = ability->elapsed >= interval;
        }
    }
    if (ready)
    {
        triggerAbility(world, holder, serial, TriggerPoint::AbilityTime);
        auto* ability = findAbility(world, holder, serial);
        if (!ability)
            return;
        // 无 TIME 成员也消耗一次间隔，超额保留到后续更新，不循环补发。
        ability->elapsed -= interval;
    }
    detail::recoverAbilityRoots(world, holder, serial);
    auto* ability = findAbility(world, holder, serial);
    if (!ability)
        return;
    if (ability->active && spineInterval > 0)
    {
        ability->spineElapsed += seconds;
        if (ability->spineElapsed >= Fixed::fromInt(spineInterval))
        {
            // 自然播放结束只退出活动状态，不执行显式停止的 Buff 清理。
            ability->active = false;
            ability->spineElapsed = {};
        }
    }
    if (ability->endLeft >= Fixed{})
        ability->endLeft -= seconds;
}

// 英雄挂受击保护标记，随后挂白框。
void grantMarkerWithFrame(World& world, Entity entity, int32_t markerId)
{
    if (world.ecs().get<IdentityComponent>(entity).roleType != EntityRoleType::kHero)
        return;
    admit(world, entity, markerId);
    admit(world, entity, conf::Config::instance().hitProtectBuffId(HitProtectRole::Frame));
}
}  // namespace

// 只通知此刻已准入的实例，不给迟到的计时器补发 Start。
void stateStarted(World& world, Entity entity, RoleStateId state)
{
    updateStateTimers(world, entity, state, true);
}

// End 保留未完成时间；下一次 Start 决定继续还是重置。
void stateEnded(World& world, Entity entity, RoleStateId state)
{
    updateStateTimers(world, entity, state, false);
}

bool hasBuff(const World& world, Entity entity, int32_t id, int32_t minStacks)
{
    if (!world.ecs().has<BuffListComponent>(entity))
        return false;
    for (const auto& inst : world.ecs().get<BuffListComponent>(entity).instances)
        if (!inst.removing && inst.id == id && (minStacks < 0 || inst.stacks >= minStacks))
            return true;
    return false;
}

bool skillInScope(const SkillBookComponent& book, const SkillRuntime& skill, const SkillMod& mod, int32_t bound)
{
    switch (mod.scope)
    {
    case SkillScope::Bound:
        return bound > 0 && skill.configId == bound;
    case SkillScope::Slots:
        MG_ASSERT(skill.slot >= 0 && static_cast<size_t>(skill.slot) < book.entries.size());
        return matchesSkillEntry(mod.target, book.entries[static_cast<size_t>(skill.slot)]);
    case SkillScope::ArtifactSlots:
        return false;
    case SkillScope::None:
    case SkillScope::All:
    case SkillScope::Demand:
    case SkillScope::Global:
        return true;
    }
    MG_ASSERT(false && "Unknown skill scope");
    return false;
}

// 准入一个 Buff。
void admit(World& world, Entity entity, int32_t buffId, const BuffContext& context)
{
    if (!world.ecs().alive(entity) || world.ecs().has<InactiveComponent>(entity) || world.ecs().has<DespawningComponent>(entity))
        return;
    if (!world.ecs().has<BuffListComponent>(entity))
        return;
    const auto* def = buffDef(buffId);
    if (!def || def->status == LowerStatus::Unsupported)
        return;
    auto& list = world.ecs().get<BuffListComponent>(entity);
    for (const auto& immune : list.immunity)
    {
        if (immune.sel == static_cast<int32_t>(ImmuneSel::All))
            return;
        if (immune.sel == static_cast<int32_t>(ImmuneSel::Rules) &&
            (immune.key == -1 || immune.key == def->admission.ruleId))
            return;
        if (immune.sel == static_cast<int32_t>(ImmuneSel::BuffTypes) && immune.key == def->admission.buffType)
            return;
    }
    for (const auto& cd : list.cooldowns)
        if (cd.id == buffId && cd.left > Fixed{})
            return;
    if (!areaOk(def->admission.areaMask, world.setup().fightType))
        return;

    Fixed probability = def->admission.probability;
    if (def->admission.probabilityRepeat == 1 && def->admission.subType != -1)
        for (const auto& row : list.instances)
        {
            const auto* old = buffDef(row.id);
            if (!row.removing && old && old->admission.ruleId == def->admission.ruleId &&
                old->admission.subType == def->admission.subType)
            {
                probability *= Fixed::fromInt(row.stacks);
                break;
            }
        }
    const Fixed draw = rng::draw(world, rng::DrawKind::BuffProbability);
    // 概率到 100 一定通过。抽样闭区间含 100，严格小于会让必中行偶尔失败。
    if (probability < Fixed::fromInt(100) && !(draw < probability))
        return;

    uint32_t serial = 0;
    BuffInstance* existing = nullptr;
    if (def->admission.subType != -1)
        for (auto& row : list.instances)
        {
            const auto* old = buffDef(row.id);
            if (!row.removing && old && old->admission.ruleId == def->admission.ruleId &&
                old->admission.subType == def->admission.subType)
            {
                existing = &row;
                break;
            }
        }
    if (!existing)
    {
        BuffInstance created;
        created.serial       = list.nextSerial++;
        created.id           = buffId;
        created.initialId    = buffId;
        created.applicator   = context.applicator.value != 0 ? context.applicator : entity;
        // 准入身份只捕获一次，事件技能保持未触发的默认值。
        created.boundSkill   = def->admission.binding == 1 ? context.boundSkill : -1;
        created.frontSkillId = context.frontSkillId;
        created.maxTimes     = def->lifecycle.times;
        created.maxInterval  = def->lifecycle.intervalSec;
        created.innerCd      = def->lifecycle.innerCdSec;
        created.innerElapsed = def->lifecycle.innerCdSec;
        serial                 = created.serial;
        list.instances.push_back(created);
        auto* added = findInstance(world, entity, serial);
        if (def->lifecycle.executeType == 1)
        {
            added->active = true;
            if (added->maxTimes > 0)
                ++added->times;
            const bool dead = world.ecs().has<HealthComponent>(entity) && world.ecs().get<HealthComponent>(entity).dead;
            if ((def->admission.addType == 1 || !dead) && conditionsOk(world, entity, serial, *def))
                onHook(world, entity, serial, kEnter);
        }
        else if (def->lifecycle.executeType == 2)
            added->active = true;
    }
    else
    {
        serial = existing->serial;
        resetInstance(world, entity, serial, *def);
    }

    const Fixed cd = world.setup().pvp ? def->admission.cdPvp : def->admission.cd;
    if (cd > Fixed{})
        world.ecs().get<BuffListComponent>(entity).cooldowns.push_back({buffId, cd});
    BuffEvent event;
    event.entity = entity;
    event.buffId = buffId;
    event.serial = serial;
    event.phase  = BuffPhase::Added;
    world.ecs().singleton<EventQueue<BuffEvent>>().push(event);
    BuffContext added;
    added.target = entity;
    fire(world, entity, TriggerPoint::AddBuff, added);
}

// 准入一条特殊能力。Buff op 与特效实体共用此入口，保证去重、PVP 替换和 InitAbility 语义一致。
void admitAbility(World& world, Entity entity, int32_t abilityId, Entity applicator, std::optional<int32_t> boundSkill)
{
    if (!world.ecs().alive(entity) || world.ecs().has<InactiveComponent>(entity) ||
        world.ecs().has<DespawningComponent>(entity) || !world.ecs().has<AbilityListComponent>(entity))
        return;
    const auto* ability = conf::Config::instance().find<AbilityDef>(abilityId);
    if (!ability)
        return;
    if (world.setup().pvp)
    {
        if (ability->pvpSetting == 0)
            return;
        if (ability->pvpSetting > 1)
            ability = conf::Config::instance().find<AbilityDef>(ability->pvpSetting);
    }
    if (!ability || ability->status == LowerStatus::Unsupported)
        return;

    const AbilityDef def = *ability;
    uint32_t serial = 0;
    bool created = false;
    {
        auto& list = world.ecs().get<AbilityListComponent>(entity);
        if (def.subType != -1)
            for (const auto& row : list.instances)
                if (row.id == def.id)
                {
                    serial = row.serial;
                    break;
                }
        if (serial == 0)
        {
            AbilityInstance added;
            added.serial     = list.nextSerial++;
            added.id         = def.id;
            added.endLeft    = def.endedType == 1 ? def.endedValue : Fixed::fromInt(-1);
            added.applicator = applicator.value != 0 ? applicator : entity;
            serial = added.serial;
            list.instances.push_back(added);
            created = true;
        }
    }
    if (created)
        triggerAbility(world, entity, serial, TriggerPoint::InitAbility);
    // INIT 中的同步回调可以扩容或移除列表；显式绑定只写回原来的序号。
    if (boundSkill && def.bindSkillType == 1)
        if (auto* admitted = findAbility(world, entity, serial))
            admitted->boundSkill = *boundSkill;
}

// 只触发指定能力，供特效的正面命中配置选择对应能力事件。
void fireAbility(World& world, Entity entity, int32_t abilityId, TriggerPoint point)
{
    if (!world.ecs().alive(entity) || world.ecs().has<InactiveComponent>(entity) ||
        world.ecs().has<DespawningComponent>(entity) || !world.ecs().has<AbilityListComponent>(entity))
        return;
    uint32_t serial = 0;
    {
        const auto& list = world.ecs().get<AbilityListComponent>(entity);
        for (const auto& instance : list.instances)
            if (instance.id == abilityId)
            {
                serial = instance.serial;
                break;
            }
    }
    if (serial != 0)
        triggerAbility(world, entity, serial, point);
}

// 移除指定 id 的全部实例。
void remove(World& world, Entity entity, int32_t buffId)
{
    if (!world.ecs().has<BuffListComponent>(entity))
        return;
    std::vector<uint32_t> serials;
    for (const auto& inst : world.ecs().get<BuffListComponent>(entity).instances)
        if (inst.id == buffId && !inst.removing)
            serials.push_back(inst.serial);
    for (const uint32_t serial : serials)
        destroySerial(world, entity, serial);
}

// 浮空与 PVP 保护标记互斥：任一在身时两种都不再挂；起身保护不看标记。
void grantHitProtect(World& world, Entity entity, HitProtectRole role)
{
    const auto& config = conf::Config::instance();
    switch (role)
    {
    case HitProtectRole::AirJuggle:
    case HitProtectRole::PvpHit:
        if (hasBuff(world, entity, config.hitProtectBuffId(HitProtectRole::AirJuggle)) ||
            hasBuff(world, entity, config.hitProtectBuffId(HitProtectRole::PvpHit)))
            return;
        grantMarkerWithFrame(world, entity, config.hitProtectBuffId(role));
        return;
    case HitProtectRole::GetUp:
        grantMarkerWithFrame(world, entity, config.hitProtectBuffId(role));
        return;
    case HitProtectRole::Revive:
    case HitProtectRole::Wake:
        admit(world, entity, config.hitProtectBuffId(role));
        return;
    case HitProtectRole::None:
    case HitProtectRole::Frame:
        MG_LOG_E("grantHitProtect called with non-grantable role {}", static_cast<int32_t>(role));
        MG_ASSERT(false);
        return;
    }
}

// 按规则移除。
void removeRule(World& world, Entity entity, int32_t ruleId, bool all)
{
    if (!world.ecs().has<BuffListComponent>(entity))
        return;
    std::vector<uint32_t> serials;
    for (const auto& inst : world.ecs().get<BuffListComponent>(entity).instances)
    {
        const auto* def = buffDef(inst.id);
        if (!inst.removing && def && def->admission.ruleId == ruleId)
            serials.push_back(inst.serial);
    }
    for (const uint32_t serial : serials)
    {
        if (all)
            destroySerial(world, entity, serial);
        else
            dropLayer(world, entity, serial);
    }
}

namespace
{
// Buff 与能力共用原有同步链；创建类别只选择是否分派本次能力事件。
void dispatchEvent(World& world, Entity entity, TriggerPoint point, const BuffContext& context, bool includeAbilities)
{
    const BuffContext abilityContext = context;
    auto& chain = world.buffChain();
    if (chain.depth >= 8)
    {
        MG_LOG_E("Buff trigger chain exceeded depth 8");
        return;
    }
    ++chain.depth;
    if (point != TriggerPoint::BehaviorStateStart && point != TriggerPoint::BehaviorStateEnd &&
        point != TriggerPoint::GetUp && point != TriggerPoint::HitRepel && point != TriggerPoint::HitFly &&
        world.ecs().has<BuffListComponent>(entity))
    {
        std::vector<uint32_t> serials;
        for (const auto& inst : world.ecs().get<BuffListComponent>(entity).instances)
            if (!inst.removing)
                serials.push_back(inst.serial);
        for (const uint32_t serial : serials)
        {
            const uint64_t key = (static_cast<uint64_t>(serial) << 32) | static_cast<uint32_t>(point);
            if (std::find(chain.seen.begin(), chain.seen.end(), key) != chain.seen.end())
                continue;
            auto* inst = findInstance(world, entity, serial);
            if (!inst)
                continue;
            const auto* current = buffDef(inst->id);
            const auto* initial = buffDef(inst->initialId == 0 ? inst->id : inst->initialId);
            if (!current || !initial || !accepts(world, entity, *inst, *initial, *current, point, context))
                continue;
            chain.seen.push_back(key);
            writeEvent(*inst, context);
            const bool ended = initial->activation.endOn == point;
            const bool dead  = world.ecs().has<HealthComponent>(entity) && world.ecs().get<HealthComponent>(entity).dead;
            const bool permitted = conditionsOk(world, entity, serial, *current);
            if (!ended && (!permitted || (current->admission.addType != 1 && dead)))
                continue;
            const bool retire = current->activation.oneShot && (ended || initial->activation.endOn == TriggerPoint::None);
            inst->active = true;
            onHook(world, entity, serial, ended ? static_cast<int32_t>(BuffHook::End) : static_cast<int32_t>(BuffHook::Begin));
            inst = findInstance(world, entity, serial);
            if (inst && retire)
                destroySerial(world, entity, serial);
        }
    }
    if (includeAbilities && world.ecs().has<AbilityListComponent>(entity))
    {
        std::vector<uint32_t> serials;
        for (const auto& ability : world.ecs().get<AbilityListComponent>(entity).instances)
            serials.push_back(ability.serial);
        for (const uint32_t serial : serials)
            triggerAbility(world, entity, serial, point, abilityContext);
    }
    if (--chain.depth == 0)
        chain.seen.clear();
}
}  // namespace

// 普通事件仍分派全部消费者，不从事件载荷推断命中作用域。
void fire(World& world, Entity entity, TriggerPoint point, const BuffContext& context)
{
    dispatchEvent(world, entity, point, context, true);
}

// 安装槽是唯一分派依据；死亡者的当前主人或配置不能替代保留的实例身份。
void notifySummonDeath(World& world, Entity dying)
{
    const auto* list = world.ecs().tryGet<BuffListComponent>(dying);
    if (!list)
        return;
    const BuffCallbackRef installed = list->summonDeathHook;
    if (installed.serial == 0 || !world.ecs().alive(installed.holder))
        return;
    const auto* inst = findInstance(world, installed.holder, installed.serial);
    if (!inst || inst->removing || inst->boundSummon != dying)
        return;
    detail::summonBye(world, installed.holder, installed.serial);
}

// 每帧推进 Buff 与特殊能力。
void tick(World& world)
{
    // 与旧实现一致：dtMs/1000。dtSec 是另一个字面量，120 帧会提前跨过整秒门槛。
    const Fixed seconds = world.ecs().singleton<WorldClock>().dtMs / "1000"_fx;
    std::vector<Entity> holders;
    world.ecs().each<BuffListComponent>([&](Entity entity, const BuffListComponent&) { holders.push_back(entity); });
    for (const Entity entity : holders)
    {
        if (!world.ecs().has<BuffListComponent>(entity))
            continue;
        if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
            continue;
        if (room::rules::roleUpdatesBlocked(world, entity))
        {
            // 死亡链接仍需撤销；警告只阻塞持有者的自主计时。
            const bool dead = world.ecs().has<HealthComponent>(entity) && world.ecs().get<HealthComponent>(entity).dead;
            std::vector<uint32_t> expiredLinks;
            for (const auto& inst : world.ecs().get<BuffListComponent>(entity).instances)
            {
                const auto* def = buffDef(inst.id);
                if (!inst.removing && def && def->admission.addType == 2 &&
                    (dead || (world.ecs().alive(inst.applicator) && world.ecs().has<HealthComponent>(inst.applicator) &&
                              world.ecs().get<HealthComponent>(inst.applicator).dead)))
                    expiredLinks.push_back(inst.serial);
            }
            for (const uint32_t serial : expiredLinks)
                destroySerial(world, entity, serial);
            continue;
        }
        std::vector<uint32_t> serials;
        for (const auto& inst : world.ecs().get<BuffListComponent>(entity).instances)
            if (!inst.removing)
                serials.push_back(inst.serial);
        for (const uint32_t serial : serials)
        {
            advanceOne(world, entity, serial, seconds);
            detail::retrySummonBinding(world, entity, serial);
        }
        if (!world.ecs().has<BuffListComponent>(entity))
            continue;
        auto& cds = world.ecs().get<BuffListComponent>(entity).cooldowns;
        for (auto& cd : cds)
            cd.left = std::max(Fixed{}, cd.left - seconds);
        std::erase_if(cds, [](const BuffCd& cd) { return cd.left <= Fixed{}; });
    }
    std::vector<Entity> abilityHolders;
    world.ecs().each<AbilityListComponent>([&](Entity entity, const AbilityListComponent&) {
        abilityHolders.push_back(entity);
    });
    for (const Entity entity : abilityHolders)
    {
        if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
            continue;
        if (room::rules::roleUpdatesBlocked(world, entity))
            continue;
        std::vector<uint32_t> serials;
        {
            const auto* list = world.ecs().tryGet<AbilityListComponent>(entity);
            if (!list)
                continue;
            for (const auto& ability : list->instances)
                serials.push_back(ability.serial);
        }
        for (const uint32_t serial : serials)
        {
            advanceAbility(world, entity, serial, seconds);
            bool expired = false;
            {
                const auto* ability = findAbility(world, entity, serial);
                expired = ability && ability->endLeft <= Fixed{} && ability->endLeft != Fixed::fromInt(-1);
            }
            if (expired)
                detail::finishAbility(world, entity, serial, detail::AbilityEnd::Dispose);
        }
    }
}
}  // namespace mugen::sim::buff::rules

namespace mugen::sim::buff::detail
{
// 只改变攻击者 AfterHit 的能力选择；Buff 回调及其嵌套 INIT 沿用同一条同步链。
void fireHitEnded(World& world, Entity holder, const BuffContext& context, bool includeAbilities)
{
    rules::dispatchEvent(world, holder, conf::battle::TriggerPoint::AfterHit, context, includeAbilities);
}
}  // namespace mugen::sim::buff::detail
