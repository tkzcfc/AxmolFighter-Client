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

// 事件目标只用于选择接收者。子效果以父实例的持有者为施加者，保留传入的技能信息。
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

// 默认掉层按配置去一层或全部层，非末层不额外触发移除事件。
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
using detail::buffDef;
using detail::destroySerial;
using detail::dropLayer;
using detail::evalPredicate;
using detail::findInstance;
using detail::onHook;
using detail::triggerAbility;

// 创建、重置和有限周期共用进入钩子。
int32_t constexpr kEnter = static_cast<int32_t>(BuffHook::Enter);
// 无限次周期通过内置冷却后使用更新钩子。
int32_t constexpr kTick   = static_cast<int32_t>(BuffHook::Tick);

// 首项 0 排除列出的战斗类型，1 只接收列出的类型。空表或首项 −1 不限制。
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

// 只检查激活条件。监视条件有独立的更新时间和撤销规则。
bool conditionsOk(const World& world, Entity entity, uint32_t serial, const BuffDef& def)
{
    for (const auto& pred : def.activation.conditions)
        if (!evalPredicate(detail::Query{world, entity, serial, {}, false}, pred))
            return false;
    return true;
}

// 准入按规则与子类型复用首个有效实例。未指定子类型时每次独立创建。
const BuffInstance* matchingInstance(const BuffListComponent& list, const BuffDef& def)
{
    if (def.admission.subType == -1)
        return nullptr;
    for (const auto& row : list.instances)
    {
        const auto* old = buffDef(row.id);
        if (!row.removing && old && old->admission.ruleId == def.admission.ruleId &&
            old->admission.subType == def.admission.subType)
            return &row;
    }
    return nullptr;
}

// 免疫和添加冷却都在抽样之前拦截，冷却恰好归零即放行。
bool blocksAdmission(const BuffListComponent& list, int32_t buffId, const BuffDef& def)
{
    for (const auto& immune : list.immunity)
    {
        if (immune.sel == static_cast<int32_t>(ImmuneSel::All))
            return true;
        if (immune.sel == static_cast<int32_t>(ImmuneSel::Rules) &&
            (immune.key == -1 || immune.key == def.admission.ruleId))
            return true;
        if (immune.sel == static_cast<int32_t>(ImmuneSel::BuffTypes) && immune.key == def.admission.buffType)
            return true;
    }
    for (const auto& cd : list.cooldowns)
        if (cd.id == buffId && cd.left > Fixed{})
            return true;
    return false;
}

// 一次准入只保留接收者和请求身份。嵌套钩子可以改变持有者的实例列表。
class BuffController
{
public:
    // 添加通知使用请求的配置标识，重置未生效时仍以本次请求为准。
    BuffController(World& world, Entity entity, int32_t buffId) : m_world(world), m_entity(entity), m_buffId(buffId) {}

    // 先筛选和抽样，再创建或重置。重置的早退只结束实例修改。
    void admit(const BuffContext& context)
    {
        if (!m_world.ecs().alive(m_entity) || m_world.ecs().has<InactiveComponent>(m_entity) ||
            m_world.ecs().has<DespawningComponent>(m_entity))
            return;
        if (!m_world.ecs().has<BuffListComponent>(m_entity))
            return;
        const auto* def = buffDef(m_buffId);
        if (!def || def->status == LowerStatus::Unsupported)
            return;
        auto& list = m_world.ecs().get<BuffListComponent>(m_entity);
        if (blocksAdmission(list, m_buffId, *def) || !areaOk(def->admission.areaMask, m_world.setup().fightType))
            return;
        if (!rollAdmission(list, *def))
            return;

        uint32_t serial;
        if (const auto* existing = matchingInstance(list, *def))
        {
            serial = existing->serial;
            resetInstance(serial, *def);
        }
        else
            serial = createInstance(list, *def, context);
        publishAdmission(serial, *def);
    }

private:
    // 重复概率取抽样前的层数。必中也消耗一次随机数，抽到 100 时仍通过。
    bool rollAdmission(const BuffListComponent& list, const BuffDef& def)
    {
        Fixed probability = def.admission.probability;
        if (def.admission.probabilityRepeat == 1 && def.admission.subType != -1)
            if (const auto* row = matchingInstance(list, def))
                probability *= Fixed::fromInt(row->stacks);
        const Fixed draw = rng::draw(m_world, rng::DrawKind::BuffProbability);
        if (probability < Fixed::fromInt(100) && !(draw < probability))
            return false;
        return true;
    }

    // 施加者、绑定技能和前置技能只在创建时捕获。内置冷却初始已满，首次周期可立即通过。
    uint32_t createInstance(BuffListComponent& list, const BuffDef& def, const BuffContext& context)
    {
        BuffInstance created;
        created.serial       = list.nextSerial++;
        created.id           = m_buffId;
        created.initialId    = m_buffId;
        created.applicator   = context.applicator.value != 0 ? context.applicator : m_entity;
        created.boundSkill   = def.admission.binding == 1 ? context.boundSkill : -1;
        created.frontSkillId = context.frontSkillId;
        created.maxTimes     = def.lifecycle.times;
        created.maxInterval  = def.lifecycle.intervalSec;
        created.innerCd      = def.lifecycle.innerCdSec;
        created.innerElapsed = def.lifecycle.innerCdSec;
        const uint32_t serial = created.serial;
        list.instances.push_back(created);
        auto* added = findInstance(m_world, m_entity, serial);
        if (def.lifecycle.executeType == 1)
        {
            added->active = true;
            if (added->maxTimes > 0)
                ++added->times;
            enterIfPermitted(serial, def);
        }
        else if (def.lifecycle.executeType == 2)
            added->active = true;
        return serial;
    }

    // 异配置先退出旧效果。即使禁止重置，也要等退出回调完成后按原序号确认实例。
    void resetInstance(uint32_t serial, const BuffDef& incoming)
    {
        auto* inst = findInstance(m_world, m_entity, serial);
        const auto* oldDef = inst ? buffDef(inst->id) : nullptr;
        if (!inst || !oldDef)
            return;
        if (oldDef->admission.priority > incoming.admission.priority)
            return;
        const int32_t oldId = inst->id;
        const auto* initial = buffDef(inst->initialId);
        const bool sustain  = oldDef->admission.ruleBuffType == 1;
        if (oldId != incoming.id)
            onHook(m_world, m_entity, serial, static_cast<int32_t>(BuffHook::Exit));
        inst = findInstance(m_world, m_entity, serial);
        if (!inst)
            return;
        if (incoming.admission.resetType == 0)
            return;
        // 初始定义决定层数上限。满层仍可刷新次数、间隔及进入效果。
        const int32_t reset = incoming.admission.resetType;
        const int32_t cap   = initial ? initial->admission.maxStacks : oldDef->admission.maxStacks;
        if (reset >= 4 && inst->stacks < cap)
            ++inst->stacks;
        if (reset == 1 || reset == 2 || reset == 6 || reset == 7)
            inst->times = 0;
        if (reset == 1 || reset == 3 || reset == 5 || reset == 7)
            inst->interval = {};
        // 持续型用重置后的剩余次数比较。无限次或延长次数时一起换用新间隔。
        if (!sustain || incoming.lifecycle.times == -1 ||
            (inst->maxTimes != -1 && inst->maxTimes - inst->times < incoming.lifecycle.times))
        {
            inst->maxTimes    = incoming.lifecycle.times;
            inst->maxInterval = incoming.lifecycle.intervalSec;
        }
        inst->id = incoming.id;
        if (oldId != incoming.id || reset >= 4)
            enterIfPermitted(serial, incoming);
    }

    // 允许死亡时施加的效果仍须满足激活条件。
    void enterIfPermitted(uint32_t serial, const BuffDef& def)
    {
        const bool dead = m_world.ecs().has<HealthComponent>(m_entity) && m_world.ecs().get<HealthComponent>(m_entity).dead;
        if ((def.admission.addType == 1 || !dead) && conditionsOk(m_world, m_entity, serial, def))
            onHook(m_world, m_entity, serial, kEnter);
    }

    // 先登记添加冷却和 Added 事实，嵌套 AddBuff 才能看到本次准入的结果。
    void publishAdmission(uint32_t serial, const BuffDef& def)
    {
        const Fixed cd = m_world.setup().pvp ? def.admission.cdPvp : def.admission.cd;
        if (cd > Fixed{})
            m_world.ecs().get<BuffListComponent>(m_entity).cooldowns.push_back({m_buffId, cd});
        BuffEvent event;
        event.entity = m_entity;
        event.buffId = m_buffId;
        event.serial = serial;
        event.phase  = BuffPhase::Added;
        m_world.ecs().singleton<EventQueue<BuffEvent>>().push(event);
        BuffContext added;
        added.target = m_entity;
        fire(m_world, m_entity, TriggerPoint::AddBuff, added);
    }

    World& m_world;    // 本次准入所属的战斗。
    Entity m_entity;   // 接收者，可能与施加者不同。
    int32_t m_buffId;  // 本次请求的配置标识。
};

// 初始定义决定监听的触发点，当前定义决定目标和绑定过滤。目标未变时跳过阵营判断。
bool accepts(const World& world, Entity entity, const BuffInstance& inst, const BuffDef& initial, const BuffDef& current,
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

// 只冻结这一轮的候选序号。回调新增的实例留给下次采样，删除的实例在执行前跳过。
std::vector<uint32_t> buffSerials(const BuffListComponent& list)
{
    std::vector<uint32_t> serials;
    for (const auto& inst : list.instances)
        if (!inst.removing)
            serials.push_back(inst.serial);
    return serials;
}

// 一次同步派发。各层共用世界中的去重记录，只有最外层返回时才清空。
class BuffDispatcher
{
public:
    // 嵌套派发可以切换持有者和触发点。
    BuffDispatcher(World& world, Entity entity, TriggerPoint point) : m_world(world), m_entity(entity), m_point(point) {}

    // 能力读取进入派发时的上下文，候选能力却要等普通 Buff 回调完成后才确定。
    void dispatchEvent(const BuffContext& context, bool includeAbilities)
    {
        const BuffContext abilityContext = context;
        auto& chain = m_world.buffChain();
        if (chain.depth >= 8)
        {
            MG_LOG_E("Buff trigger chain exceeded depth 8");
            return;
        }
        ++chain.depth;
        if (receivesBuffEvent() && m_world.ecs().has<BuffListComponent>(m_entity))
        {
            const auto serials = buffSerials(m_world.ecs().get<BuffListComponent>(m_entity));
            for (const uint32_t serial : serials)
                dispatchBuff(chain, serial, context);
        }
        if (includeAbilities && m_world.ecs().has<AbilityListComponent>(m_entity))
            dispatchAbilities(abilityContext);
        if (--chain.depth == 0)
            chain.seen.clear();
    }

private:
    // 状态起止和计时达标通知不进入普通 Buff 的 Begin/End 路径。
    bool receivesBuffEvent() const
    {
        return m_point != TriggerPoint::BehaviorStateStart && m_point != TriggerPoint::BehaviorStateEnd &&
               m_point != TriggerPoint::GetUp && m_point != TriggerPoint::HitRepel && m_point != TriggerPoint::HitFly;
    }

    // 去重只看序号和触发点。接受事件就记入同步链，即使随后激活条件失败。
    void dispatchBuff(BuffDispatch& chain, uint32_t serial, const BuffContext& context)
    {
        const uint64_t key = (static_cast<uint64_t>(serial) << 32) | static_cast<uint32_t>(m_point);
        if (std::find(chain.seen.begin(), chain.seen.end(), key) != chain.seen.end())
            return;
        auto* inst = findInstance(m_world, m_entity, serial);
        if (!inst)
            return;
        const auto* current = buffDef(inst->id);
        const auto* initial = buffDef(inst->initialId == 0 ? inst->id : inst->initialId);
        if (!current || !initial || !accepts(m_world, m_entity, *inst, *initial, *current, m_point, context))
            return;
        chain.seen.push_back(key);
        writeEvent(*inst, context);
        // End 仍求值，但条件和死亡只拦截 Begin。一次性效果的移除决定在回调前取值。
        const bool ended = initial->activation.endOn == m_point;
        const bool dead  = m_world.ecs().has<HealthComponent>(m_entity) && m_world.ecs().get<HealthComponent>(m_entity).dead;
        const bool permitted = conditionsOk(m_world, m_entity, serial, *current);
        if (!ended && (!permitted || (current->admission.addType != 1 && dead)))
            return;
        const bool retire = current->activation.oneShot && (ended || initial->activation.endOn == TriggerPoint::None);
        inst->active = true;
        onHook(m_world, m_entity, serial, ended ? static_cast<int32_t>(BuffHook::End)
                                               : static_cast<int32_t>(BuffHook::Begin));
        inst = findInstance(m_world, m_entity, serial);
        if (inst && retire)
            destroySerial(m_world, m_entity, serial);
    }

    // 能力回调可再授予能力，当前轮只遍历进入能力阶段时的列表。
    void dispatchAbilities(const BuffContext& abilityContext)
    {
        std::vector<uint32_t> serials;
        for (const auto& ability : m_world.ecs().get<AbilityListComponent>(m_entity).instances)
            serials.push_back(ability.serial);
        for (const uint32_t serial : serials)
            triggerAbility(m_world, m_entity, serial, m_point, abilityContext);
    }

    World& m_world;        // 同步链所属的战斗。
    Entity m_entity;       // 本层接收事件的持有者。
    TriggerPoint m_point;  // 本层事件类型。
};

// 击退和浮空各自共享计时，同类状态切换时保留未完成时间。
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

// Start 清零其他类别，End 只停同类表。状态切换本身不检查激活条件，也不派发钩子。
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

// 一次实例推进只保存身份与本帧秒数。周期回调和监视器可能删除或重置自身。
class BuffUpdate
{
public:
    // 同一帧的基础间隔、内置冷却和状态计时共用同一个秒数。
    BuffUpdate(World& world, Entity entity, uint32_t serial, Fixed seconds)
        : m_world(world), m_entity(entity), m_serial(serial), m_seconds(seconds)
    {}

    // 先处理死亡链接，再检查自主计时资格。召唤绑定重试由持有者在本次推进后独立执行。
    void advance()
    {
        auto* inst = findInstance(m_world, m_entity, m_serial);
        const auto* def = inst ? buffDef(inst->id) : nullptr;
        if (!inst || !def || inst->removing)
            return;
        const bool dead = m_world.ecs().has<HealthComponent>(m_entity) && m_world.ecs().get<HealthComponent>(m_entity).dead;
        const Entity applicator = inst->applicator;
        if (def->admission.addType == 2 &&
            (dead || (m_world.ecs().alive(applicator) && m_world.ecs().has<HealthComponent>(applicator) &&
                      m_world.ecs().get<HealthComponent>(applicator).dead)))
        {
            destroySerial(m_world, m_entity, m_serial);
            return;
        }
        if (dead && def->admission.addType != 1)
            return;
        if (!inst->active || inst->maxTimes < -1 || inst->maxInterval < Fixed{} ||
            (inst->maxTimes == 0 && inst->maxInterval == Fixed{}))
            return;
        if (inst->maxInterval > Fixed{})
        {
            // 先比较再累加。本帧刚达到间隔要等下次推进，首次 Enter 已计满则本帧就掉层。
            if (inst->interval < inst->maxInterval)
            {
                inst->interval += m_seconds;
                dropIfExhausted(*inst);
                return;
            }
            inst->interval -= inst->maxInterval;
        }
        if (inst->maxTimes == -1)
            advanceContinuous(*inst);
        else if (inst->maxTimes == 0)
            dropLayer(m_world, m_entity, m_serial);
        else
            advanceFinite(*def);
    }

private:
    // 掉层前清次数，退出回调可重新叠层或修改当前实例。
    void dropIfExhausted(BuffInstance& inst)
    {
        if (inst.maxTimes > 0 && inst.times >= inst.maxTimes)
        {
            inst.times = 0;
            dropLayer(m_world, m_entity, m_serial);
        }
    }

    // 有限周期先计次，条件未通过也消耗一次。回调后按当前次数上限判定掉层。
    void advanceFinite(const BuffDef& def)
    {
        auto* inst = findInstance(m_world, m_entity, m_serial);
        if (!inst)
            return;
        ++inst->times;
        if (conditionsOk(m_world, m_entity, m_serial, def))
            onHook(m_world, m_entity, m_serial, kEnter);
        inst = findInstance(m_world, m_entity, m_serial);
        if (!inst)
            return;
        dropIfExhausted(*inst);
    }

    // 内置冷却达到阈值即通过。首次已满时跳过累加，避免饱和值再加帧长溢出。
    void advanceContinuous(BuffInstance& current)
    {
        if (current.innerCd > Fixed{})
        {
            if (current.innerElapsed < current.innerCd)
            {
                current.innerElapsed += m_seconds;
                if (current.innerElapsed < current.innerCd)
                    return;
            }
            current.innerElapsed = {};
        }
        // 监视器不受通用激活条件限制。其子回调可能已经替换当前定义。
        runWatches();
        auto* inst = findInstance(m_world, m_entity, m_serial);
        const auto* def = inst ? buffDef(inst->id) : nullptr;
        if (!inst || inst->removing || !def)
            return;
        if (conditionsOk(m_world, m_entity, m_serial, *def))
            onHook(m_world, m_entity, m_serial, kTick);
    }

    // 固定操作顺序，每条操作前重新确认父实例仍在。
    void runWatches()
    {
        std::vector<BuffOp> watches;
        {
            const auto* inst = findInstance(m_world, m_entity, m_serial);
            const auto* def = inst ? buffDef(inst->id) : nullptr;
            if (!inst || inst->removing || !def)
                return;
            watches = def->watch;
        }
        for (size_t i = 0; i < watches.size(); ++i)
        {
            const auto* inst = findInstance(m_world, m_entity, m_serial);
            if (!inst || inst->removing)
                return;
            const auto& op = watches[i];
            if (op.kind == BuffOpKind::Watch)
            {
                if (!updateWatch(op, i))
                    return;
            }
            else if (op.kind == BuffOpKind::StateTimer && op.state != StateKind::None)
            {
                if (!advanceStateTimer(op, i))
                    return;
            }
        }
    }

    // Latched 仅在真假切换时增删，其他模式每次都执行。父实例失效时终止整组监视。
    bool updateWatch(const BuffOp& op, size_t i)
    {
        bool pass = true;
        for (const auto& pred : op.predicates)
            if (!evalPredicate(detail::Query{m_world, m_entity, m_serial, {}, false}, pred))
                pass = false;
        Entity target;
        BuffContext child;
        {
            auto* inst = findInstance(m_world, m_entity, m_serial);
            if (!inst || inst->removing)
                return false;
            const uint32_t mask = 1u << static_cast<uint32_t>(i);
            const bool prev = (inst->watchBits & mask) != 0;
            if (op.watch == WatchMode::Latched && pass == prev)
                return true;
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
                const auto* inst = findInstance(m_world, m_entity, m_serial);
                if (!inst || inst->removing)
                    return false;
            }
            if (pass)
                detail::admitChild(m_world, m_entity, target, id, child);
            else
                detail::removeChild(m_world, m_entity, target, id);
        }
        return true;
    }

    // 状态秒数先累加再比较，相等即触发。未达标时继续处理后面的监视项。
    bool advanceStateTimer(const BuffOp& op, size_t i)
    {
        const StateKind category = op.state;
        const auto ids = op.ids;
        const TriggerPoint point = stateTimerPoint(category);
        Entity target;
        BuffContext child;
        {
            auto* inst = findInstance(m_world, m_entity, m_serial);
            if (!inst || inst->removing)
                return false;
            bool& valid = category == StateKind::GetUp      ? inst->getUpValid
                          : category == StateKind::HitRepel ? inst->repelValid
                                                            : inst->flyValid;
            if (!valid)
                return true;
            Fixed& elapsed = category == StateKind::GetUp      ? inst->getUpSec
                             : category == StateKind::HitRepel ? inst->repelSec
                                                               : inst->flySec;
            elapsed += m_seconds;
            if (elapsed < detail::evalValue(detail::Query{m_world, m_entity, m_serial, {}, false}, op.value))
                return true;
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
                const auto* inst = findInstance(m_world, m_entity, m_serial);
                if (!inst || inst->removing)
                    break;
            }
            detail::admitChild(m_world, m_entity, target, id, child);
        }
        // 已提交的类别脉冲属于持有者，父效果在子回调中移除也不撤回它。
        if (m_world.ecs().alive(m_entity))
            fire(m_world, m_entity, point, BuffContext{});
        return true;
    }

    World& m_world;     // 回调与计时共用的战斗。
    Entity m_entity;    // 当前持有者。
    uint32_t m_serial;  // 捕获的实例身份。
    Fixed m_seconds;    // 本帧逻辑秒数。
};

// Boss 警告或非 PvP 剧情阻塞角色自主计时，仍按清理开始时双方的生命状态批量撤销死亡链接。
void expireDeadLinks(World& world, Entity entity)
{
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
}

// 先逐个推进并重试绑定，最后扣除添加冷却。本轮回调新登记的冷却也参与扣减。
void advanceHolder(World& world, Entity entity, Fixed seconds)
{
    if (!world.ecs().has<BuffListComponent>(entity))
        return;
    if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
        return;
    if (room::rules::roleUpdatesBlocked(world, entity))
    {
        expireDeadLinks(world, entity);
        return;
    }
    const auto serials = buffSerials(world.ecs().get<BuffListComponent>(entity));
    for (const uint32_t serial : serials)
    {
        BuffUpdate(world, entity, serial, seconds).advance();
        detail::retrySummonBinding(world, entity, serial);
    }
    if (!world.ecs().has<BuffListComponent>(entity))
        return;
    auto& cds = world.ecs().get<BuffListComponent>(entity).cooldowns;
    for (auto& cd : cds)
        cd.left = std::max(Fixed{}, cd.left - seconds);
    std::erase_if(cds, [](const BuffCd& cd) { return cd.left <= Fixed{}; });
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

// 未激活的实例也算持有，正在退出的实例不参与判断。
bool hasBuff(const World& world, Entity entity, int32_t id, int32_t minStacks)
{
    if (!world.ecs().has<BuffListComponent>(entity))
        return false;
    for (const auto& inst : world.ecs().get<BuffListComponent>(entity).instances)
        if (!inst.removing && inst.id == id && (minStacks < 0 || inst.stacks >= minStacks))
            return true;
    return false;
}

// 绑定按配置标识判断，槽位按技能簿条目键匹配。神器槽不属于角色技能簿。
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

// 所有来源共用准入检查、实例修改和添加通知。
void admit(World& world, Entity entity, int32_t buffId, const BuffContext& context)
{
    BuffController(world, entity, buffId).admit(context);
}

// 只移除本次选中的同配置实例，退出回调新增的实例保留。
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

// 先选出规则匹配的序号，逐个销毁或按各自配置掉层。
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

// 普通事件仍分派全部消费者，不从事件载荷推断命中作用域。
void fire(World& world, Entity entity, TriggerPoint point, const BuffContext& context)
{
    BuffDispatcher(world, entity, point).dispatchEvent(context, true);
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

// 所有普通 Buff 推进完才收集能力持有者，本轮新授予的能力也能参与计时。
void tick(World& world)
{
    // 毫秒转秒与直接读取 dtSec 的定点舍入不同，会改变跨整秒的帧号。
    const Fixed seconds = world.ecs().singleton<WorldClock>().dtMs / "1000"_fx;
    std::vector<Entity> holders;
    world.ecs().each<BuffListComponent>([&](Entity entity, const BuffListComponent&) { holders.push_back(entity); });
    for (const Entity entity : holders)
        advanceHolder(world, entity, seconds);
    detail::tickAbilities(world, seconds);
}
}  // namespace mugen::sim::buff::rules

namespace mugen::sim::buff::detail
{
// 只改变攻击者 AfterHit 的能力选择；Buff 回调及其嵌套 INIT 沿用同一条同步链。
void fireHitEnded(World& world, Entity holder, const BuffContext& context, bool includeAbilities)
{
    rules::BuffDispatcher(world, holder, conf::battle::TriggerPoint::AfterHit).dispatchEvent(context, includeAbilities);
}
}  // namespace mugen::sim::buff::detail
