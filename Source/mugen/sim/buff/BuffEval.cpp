#include "mugen/sim/buff/BuffInternal.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/skill/SkillRules.h"
#include <algorithm>

namespace mugen::sim::buff::detail
{
namespace
{
using namespace conf::battle;

// 事件目标或施加者须仍存活且有身份组件，否则以持有者为求值主体。
Entity subjectOf(const Query& query, Subject subject)
{
    const auto* inst = findInstance(query.world, query.self, query.serial);
    if (!inst)
        return query.self;
    if (subject == Subject::EventTarget && query.world.ecs().alive(inst->eventTarget) &&
        query.world.ecs().has<IdentityComponent>(inst->eventTarget))
        return inst->eventTarget;
    if (subject == Subject::Applicator && query.world.ecs().alive(inst->applicator) &&
        query.world.ecs().has<IdentityComponent>(inst->applicator))
        return inst->applicator;
    return query.self;
}

// MP 和 EP 的上限取自生命组件，生命上限优先采用属性修正后的值。
Fixed resourceMax(const World& world, Entity entity, ResourceId res)
{
    if (!world.ecs().has<HealthComponent>(entity))
        return {};
    const auto& health = world.ecs().get<HealthComponent>(entity);
    if (res == ResourceId::Mp)
        return health.maxMp;
    if (res == ResourceId::Ep)
        return health.maxEp;
    if (!world.ecs().has<StatsComponent>(entity))
        return health.maxHp;
    return world.ecs().get<StatsComponent>(entity).maxHp();
}

// 资源求值要求主体有生命组件，怒气另从怒气组件读取。
Fixed resourceCur(const World& world, Entity entity, ResourceId res)
{
    if (!world.ecs().has<HealthComponent>(entity))
        return {};
    const auto& health = world.ecs().get<HealthComponent>(entity);
    if (res == ResourceId::Mp)
        return health.mp;
    if (res == ResourceId::Ep)
        return health.ep;
    if (res == ResourceId::Anger)
        return world.ecs().has<AngerComponent>(entity) ? world.ecs().get<AngerComponent>(entity).value : Fixed{};
    return health.hp;
}

// 不含 Buff 加成的生命上限。
Fixed baseMaxHp(const World& world, Entity entity)
{
    if (!world.ecs().has<StatsComponent>(entity))
        return {};
    return world.ecs().get<StatsComponent>(entity).base[static_cast<size_t>(StatId::Hp)];
}

// 按类型计数时忽略正在退出的实例，叠层只算一个实例。
int32_t countTypes(const World& world, Entity entity, const std::vector<int32_t>& types)
{
    if (!world.ecs().has<BuffListComponent>(entity))
        return 0;
    int32_t count = 0;
    for (const auto& inst : world.ecs().get<BuffListComponent>(entity).instances)
    {
        if (inst.removing)
            continue;
        const auto* def = buffDef(inst.id);
        if (!def)
            continue;
        if (std::find(types.begin(), types.end(), def->admission.buffType) != types.end())
            ++count;
    }
    return count;
}

// 冷却中的基础装配栏数；同栏续段只计一次，爆气模式与额外链不计。
int32_t coolingBaseSkills(const World& world, Entity entity)
{
    if (!world.ecs().has<SkillBookComponent>(entity))
        return 0;
    int32_t count = 0;
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    for (size_t slot = 0; slot < book.entries.size(); ++slot)
    {
        if (book.entries[slot].kind != SkillEntryKind::Hotbar)
            continue;
        if (std::any_of(book.skills.begin(), book.skills.end(), [slot](const SkillRuntime& skill) {
                return skill.slot == static_cast<int32_t>(slot) && skill.link == 1 && skill.mode == 1 &&
                       skill.timing && skill.cd > Fixed{} && skill::rules::isBaseSkill(skill);
            }))
            ++count;
    }
    return count;
}

// 任一同规则实例达到层数要求即可，层数不跨实例累加。
bool hasRule(const World& world, Entity entity, int32_t rule, int32_t minStacks)
{
    if (!world.ecs().has<BuffListComponent>(entity))
        return false;
    for (const auto& inst : world.ecs().get<BuffListComponent>(entity).instances)
    {
        if (inst.removing)
            continue;
        const auto* def = buffDef(inst.id);
        if (!def || def->admission.ruleId != rule)
            continue;
        if (minStacks < 0 || inst.stacks >= minStacks)
            return true;
    }
    return false;
}

// 曝气取自施法状态，禁疗和免耗取自计数，其余状态按对应标记判断。
bool flagOn(const World& world, Entity entity, BuffFlag flag)
{
    if (flag == BuffFlag::Crazy || flag == BuffFlag::NotCrazy)
    {
        const bool crazy = world.ecs().has<SkillCastComponent>(entity) && world.ecs().get<SkillCastComponent>(entity).crazy;
        return flag == BuffFlag::Crazy ? crazy : !crazy;
    }
    if (flag == BuffFlag::NotSuperArmor)
        return !world.ecs().has<StatusFlagsComponent>(entity) ||
               !world.ecs().get<StatusFlagsComponent>(entity).active(mugen::ExtraState::SuperArmor);
    if (flag == BuffFlag::NoHeal)
        return world.ecs().has<StatusFlagsComponent>(entity) && world.ecs().get<StatusFlagsComponent>(entity).noHeal > 0;
    if (flag == BuffFlag::NoCrystalCost)
        return world.ecs().has<StatusFlagsComponent>(entity) && world.ecs().get<StatusFlagsComponent>(entity).noCrystal > 0;
    if (!world.ecs().has<StatusFlagsComponent>(entity))
        return false;
    const auto state = extraStateForBuffFlag(flag);
    return state && world.ecs().get<StatusFlagsComponent>(entity).active(*state);
}

// 施法组件记录技能簿的运行下标，超出当前技能簿时没有对应技能。
const SkillRuntime* casting(const World& world, Entity entity)
{
    if (!world.ecs().has<SkillCastComponent>(entity) || !world.ecs().has<SkillBookComponent>(entity))
        return nullptr;
    const auto index = world.ecs().get<SkillCastComponent>(entity).skill;
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    if (index < 0 || static_cast<size_t>(index) >= book.skills.size())
        return nullptr;
    return &book.skills[static_cast<size_t>(index)];
}

// 配置标识按技能簿插入顺序取首个匹配，保留重复标识的槽位别名。
const SkillRuntime* skillById(const World& world, Entity entity, int32_t configId)
{
    const auto* book = world.ecs().tryGet<SkillBookComponent>(entity);
    if (configId <= 0 || !book)
        return nullptr;
    const auto found = std::find_if(book->skills.begin(), book->skills.end(), [configId](const SkillRuntime& skill) {
        return skill.configId == configId;
    });
    return found == book->skills.end() ? nullptr : &*found;
}

// 槽位下标指向装配条目，允许同一条目对应多个技能段。
SkillEntryKey entryKey(const World& world, Entity entity, int32_t slot)
{
    if (!world.ecs().has<SkillBookComponent>(entity))
        return {};
    const auto& entries = world.ecs().get<SkillBookComponent>(entity).entries;
    if (slot < 0 || static_cast<size_t>(slot) >= entries.size())
        return {};
    return entries[static_cast<size_t>(slot)];
}

// 冷却、事件技能和前置技能条件可以脱离当前施法判断，其他条件要求有正在施放的技能。
bool evalSkill(const World& world, Entity entity, const Predicate& pred, const BuffInstance& inst)
{
    const auto* skill = casting(world, entity);
    const auto kind   = static_cast<SkillCheck>(pred.subKind);
    if (kind == SkillCheck::OnCooldown)
    {
        if (!world.ecs().has<SkillBookComponent>(entity))
            return false;
        const auto& book = world.ecs().get<SkillBookComponent>(entity);
        for (const auto& row : book.skills)
            if (row.cd > Fixed{} &&
                std::any_of(pred.targets.begin(), pred.targets.end(), [&](SkillEntryKey target) {
                    return matchesSkillEntry(target, book.entries[static_cast<size_t>(row.slot)]);
                }))
                return true;
        return false;
    }
    if (kind == SkillCheck::CommandAngle)
    {
        const auto* eventSkill = inst.skillId > 0 ? skillById(world, entity, inst.skillId) : skill;
        return eventSkill && skill::rules::isJoystickSkill(world, entity, eventSkill->configId);
    }
    if (kind == SkillCheck::OpeningStep)
    {
        // 仅在缺少事件技能时按当前施法的段数判断。
        if (inst.skillId <= 0)
            return skill && skill->link > 1;
        const auto* first = skillById(world, entity, inst.skillId);
        if (!first)
            return false;
        const int32_t slot = first->slot;
        const auto& skills = world.ecs().get<SkillBookComponent>(entity).skills;
        return std::any_of(skills.begin(), skills.end(), [&](const SkillRuntime& row) {
            return row.slot == slot && row.configId == inst.skillId && row.link > 1 && row.step == 1;
        });
    }
    if (kind == SkillCheck::ChainFirst || kind == SkillCheck::ChainLast || kind == SkillCheck::ChainNotLast)
    {
        // 绑定优先于事件技能。首个匹配确定槽位，同槽各模式共用最大段号。
        const int32_t demand = inst.boundSkill > 0 ? inst.boundSkill : inst.skillId;
        const auto* first = skillById(world, entity, demand);
        if (!first)
            return false;
        const int32_t slot = first->slot;
        const auto& skills = world.ecs().get<SkillBookComponent>(entity).skills;
        int32_t maxLink = 0;
        for (const auto& row : skills)
            if (row.slot == slot)
                maxLink = std::max(maxLink, row.link);
        if (maxLink <= 1)
            return false;
        return std::any_of(skills.begin(), skills.end(), [&](const SkillRuntime& row) {
            if (row.slot != slot || row.configId != demand)
                return false;
            if (kind == SkillCheck::ChainFirst)
                return row.link == 1;
            if (kind == SkillCheck::ChainLast)
                return row.link == maxLink;
            return row.link != maxLink;
        });
    }
    if (kind == SkillCheck::SameSlotNext || kind == SkillCheck::DifferentSlot)
    {
        const auto* current = skillById(world, entity, inst.skillId);
        const auto* front = skillById(world, entity, inst.frontSkillId);
        if (!current || !front)
            return false;
        const auto& entries = world.ecs().get<SkillBookComponent>(entity).entries;
        if (current->slot < 0 || static_cast<size_t>(current->slot) >= entries.size() ||
            front->slot < 0 || static_cast<size_t>(front->slot) >= entries.size())
            return false;
        const auto currentKey = entries[static_cast<size_t>(current->slot)];
        const auto frontKey = entries[static_cast<size_t>(front->slot)];
        if (kind == SkillCheck::SameSlotNext)
            return currentKey == frontKey && current->link == front->link + 1;
        return current->configId != front->configId && currentKey != frontKey;
    }
    if (!skill)
        return false;
    const auto key = entryKey(world, entity, skill->slot);
    switch (kind)
    {
    case SkillCheck::SlotList:
        return std::any_of(pred.targets.begin(), pred.targets.end(), [key](SkillEntryKey target) {
            return matchesSkillEntry(target, key);
        });
    case SkillCheck::SkillId:
        return skill->configId == pred.id ||
               std::find(pred.ids.begin(), pred.ids.end(), skill->configId) != pred.ids.end();
    case SkillCheck::ActionId:
    {
        if (!world.ecs().has<ActionTimelineComponent>(entity))
            return false;
        const int32_t clip = world.ecs().get<ActionTimelineComponent>(entity).clipId;
        if (pred.id != 0 && clip == pred.id)
            return true;
        return std::find(pred.ids.begin(), pred.ids.end(), clip) != pred.ids.end();
    }
    default:
        return false;
    }
}
}  // namespace

// 退出回调仍需要按原序号访问移除中的实例。
BuffInstance* findInstance(World& world, Entity entity, uint32_t serial)
{
    if (!world.ecs().has<BuffListComponent>(entity))
        return nullptr;
    for (auto& inst : world.ecs().get<BuffListComponent>(entity).instances)
        if (inst.serial == serial)
            return &inst;
    return nullptr;
}

// 只读查找保留移除中实例的可见性，与执行侧一致。
const BuffInstance* findInstance(const World& world, Entity entity, uint32_t serial)
{
    if (!world.ecs().has<BuffListComponent>(entity))
        return nullptr;
    for (const auto& inst : world.ecs().get<BuffListComponent>(entity).instances)
        if (inst.serial == serial)
            return &inst;
    return nullptr;
}

// 当前配置和初始配置分别按标识查找，缺失时由调用规则决定如何处理。
const BuffDef* buffDef(int32_t id)
{
    return conf::Config::instance().find<BuffDef>(id);
}

// 每次求值按身份读取当前层数，未关联普通 Buff 实例时按一层计算。
Fixed evalValue(const Query& query, const ValueExpr& expr)
{
    const auto& world = query.world;
    const auto* inst  = findInstance(world, query.self, query.serial);
    const int32_t stacks = inst ? inst->stacks : 1;
    const Entity self    = query.self;
    switch (expr.kind)
    {
    case ValueKind::None:
        return {};
    case ValueKind::Const:
        return expr.a;
    case ValueKind::PerStack:
        return expr.a * Fixed::fromInt(stacks);
    case ValueKind::MaxRatio:
    {
        const bool ratio = expr.res == ResourceId::Hp ? (expr.a >= Fixed{} && expr.a < Fixed::fromInt(1))
                                                        : expr.a <= Fixed::fromInt(1);
        return ratio ? expr.a * resourceMax(world, self, expr.res) : expr.a;
    }
    case ValueKind::HpAmount:
    {
        Fixed value = expr.a;
        if (expr.a >= Fixed{} && expr.a < Fixed::fromInt(1))
            value *= resourceMax(world, self, ResourceId::Hp);
        if (expr.a < Fixed{} && expr.b > Fixed{})
        {
            const Fixed floor = expr.b - resourceCur(world, self, ResourceId::Hp);
            if (value < floor)
                value = floor;
        }
        return value;
    }
    case ValueKind::BaseMaxHp:
        return baseMaxHp(world, self) * expr.a;
    case ValueKind::Lost:
    {
        const Fixed cap = resourceMax(world, self, expr.res);
        if (cap <= Fixed{})
            return {};
        return expr.a * (cap - resourceCur(world, self, expr.res)) / cap;
    }
    case ValueKind::Cur:
    {
        const Fixed cap = resourceMax(world, self, expr.res);
        if (cap <= Fixed{})
            return {};
        return expr.a * resourceCur(world, self, expr.res) / cap;
    }
    case ValueKind::CurMul:
        return resourceCur(world, self, expr.res) * expr.a;
    case ValueKind::HpMaxAdjust:
    {
        const Fixed hp = resourceCur(world, self, ResourceId::Hp);
        const Fixed den = Fixed::fromInt(1) + expr.a;
        if (den == Fixed{})
            return {};
        return hp / den - hp;
    }
    case ValueKind::SpeedBonus:
    {
        Fixed bonus{};
        if (expr.a != Fixed{} && world.ecs().has<StatsComponent>(self))
            bonus = (world.ecs().get<StatsComponent>(self).finalStat(BuffStat::MoveScaleX) -
                     Fixed::fromInt(1)) /
                    expr.a * expr.b;
        return std::clamp(bonus, Fixed{}, expr.c);
    }
    case ValueKind::TypeCount:
    case ValueKind::MaxTimes:
    {
        const Entity pool = expr.pool == 2 && inst && world.ecs().alive(inst->eventTarget) ? inst->eventTarget : self;
        const Fixed counted = expr.a * Fixed::fromInt(countTypes(world, pool, expr.types));
        Fixed value         = expr.b > Fixed{} ? std::min(counted, expr.b) : counted;
        if (expr.kind == ValueKind::MaxTimes)
            value = resourceMax(world, self, expr.res == ResourceId::None ? ResourceId::Hp : expr.res) * value;
        return value;
    }
    case ValueKind::CoolingSlots:
    {
        const Fixed counted = expr.a * Fixed::fromInt(coolingBaseSkills(world, self));
        return expr.b > Fixed{} ? std::min(counted, expr.b) : counted;
    }
    case ValueKind::CoolingSlotTable:
    {
        const auto index = coolingBaseSkills(world, self);
        if (index < 0 || static_cast<size_t>(index) >= expr.table.size())
            return {};
        return expr.table[static_cast<size_t>(index)];
    }
    case ValueKind::ComboTable:
    {
        int32_t grade = 0;
        if (world.ecs().has<ComboMeterComponent>(self))
            grade = world.ecs().get<ComboMeterComponent>(self).grade;
        if (grade < 0 || static_cast<size_t>(grade) >= expr.table.size())
            return expr.bias;
        return expr.table[static_cast<size_t>(grade)] + expr.bias;
    }
    case ValueKind::LastDamage:
        return (inst ? inst->damage : Fixed{}) * expr.a;
    case ValueKind::Reg:
        return query.reg * expr.a;
    case ValueKind::RegOfMax:
        return resourceMax(world, self, expr.res) * query.reg * expr.a;
    }
    return {};
}

// 空条件始终通过，其他条件只有在配置启用时才读取主体和事件事实。
bool evalPredicate(const Query& query, const Predicate& pred)
{
    if (pred.kind == PredKind::None)
        return true;
    if (pred.effect != OpEffect::Active)
        return false;
    const auto& world = query.world;
    const Entity who = subjectOf(query, pred.subject);
    const auto* inst = findInstance(world, query.self, query.serial);
    switch (pred.kind)
    {
    case PredKind::HasRule:
    {
        if (pred.allOf)
        {
            for (const int32_t id : pred.ids)
                if (!hasRule(world, who, id, pred.minStacks))
                    return false;
            return !pred.ids.empty();
        }
        if (!pred.ids.empty())
        {
            for (const int32_t id : pred.ids)
                if (hasRule(world, who, id, pred.minStacks))
                    return true;
            return false;
        }
        return hasRule(world, who, pred.id, pred.minStacks);
    }
    case PredKind::HasBuff:
        return rules::hasBuff(world, who, pred.id, pred.minStacks);
    case PredKind::HasBuffType:
    {
        if (!world.ecs().has<BuffListComponent>(who))
            return false;
        for (const auto& row : world.ecs().get<BuffListComponent>(who).instances)
        {
            const auto* def = buffDef(row.id);
            if (row.removing || !def)
                continue;
            if (def->admission.buffType == pred.id)
                return true;
            if (std::find(pred.ids.begin(), pred.ids.end(), def->admission.buffType) != pred.ids.end())
                return true;
        }
        return false;
    }
    case PredKind::HasFlag:
    {
        if (!pred.ids.empty())
        {
            for (const int32_t id : pred.ids)
                if (flagOn(world, who, static_cast<BuffFlag>(id)))
                    return true;
            return false;
        }
        return flagOn(world, who, static_cast<BuffFlag>(pred.id));
    }
    case PredKind::Motion:
    {
        const auto scale = world.ecs().has<StatsComponent>(who)
                               ? world.ecs().get<StatsComponent>(who).finalStat(BuffStat::MoveScaleX)
                               : Fixed::fromInt(1);
        switch (static_cast<MotionCheck>(pred.subKind))
        {
        case MotionCheck::SpeedUp:
            return scale > Fixed::fromInt(1);
        case MotionCheck::SpeedDown:
            return scale < Fixed::fromInt(1);
        case MotionCheck::Air:
        case MotionCheck::NotAir:
        {
            Entity subject = query.self;
            if (pred.subject == Subject::EventTarget)
                subject = inst ? inst->eventTarget : Entity{};
            else if (pred.subject == Subject::Applicator)
                subject = inst ? inst->applicator : Entity{};
            const auto* state = world.ecs().tryGet<RoleStateComponent>(subject);
            if (!state)
                return false;
            const bool air = state->state == RoleStateId::HitUp || state->state == RoleStateId::HitDown;
            if (pred.subKind == static_cast<int32_t>(MotionCheck::Air))
                return air;
            return !air && state->state != RoleStateId::GetUp && state->state != RoleStateId::HitFloor;
        }
        default:
            return false;
        }
    }
    case PredKind::Ratio:
    {
        const ResourceId which = pred.subKind == static_cast<int32_t>(RatioRes::Mp)   ? ResourceId::Mp
                                 : pred.subKind == static_cast<int32_t>(RatioRes::Ep) ? ResourceId::Ep
                                                                                        : ResourceId::Hp;
        const Fixed cap = resourceMax(world, who, which);
        if (cap <= Fixed{})
            return false;
        const Fixed ratio = resourceCur(world, who, which) / cap;
        if (pred.hasMin)
        {
            if (pred.minInclusive ? ratio < pred.min : ratio <= pred.min)
                return false;
        }
        if (pred.hasMax)
        {
            if (pred.maxInclusive ? ratio > pred.max : ratio >= pred.max)
                return false;
        }
        return true;
    }
    case PredKind::Delta:
    {
        if (!world.ecs().has<HealthComponent>(who))
            return false;
        const auto& health = world.ecs().get<HealthComponent>(who);
        switch (static_cast<DeltaCheck>(pred.subKind))
        {
        case DeltaCheck::LostHp:
            return health.hp < health.prevHp;
        case DeltaCheck::RecoveredHp:
            return health.hp > health.prevHp;
        case DeltaCheck::LostEp:
            return health.ep < health.prevEp;
        case DeltaCheck::RecoveredEp:
            return health.ep > health.prevEp;
        case DeltaCheck::HpChangePercent:
        {
            const Fixed delta = health.hp == Fixed{} ? Fixed{} : (health.hp - health.prevHp) / health.hp;
            if (pred.min < Fixed{})
                return delta <= pred.min;
            return pred.min > Fixed{} && delta >= pred.min;
        }
        default:
            return false;
        }
    }
    case PredKind::RoleType:
    {
        if (!world.ecs().has<IdentityComponent>(who))
            return false;
        const auto& identity = world.ecs().get<IdentityComponent>(who);
        const EntityRoleType type = identity.roleType;
        switch (static_cast<RoleCheck>(pred.subKind))
        {
        case RoleCheck::None:
            return false;
        case RoleCheck::IsBoss:
            return type == EntityRoleType::kBoss;
        case RoleCheck::NotBoss:
            // 「非首领」只指可被普通清怪效果针对的怪物；英雄、召唤物、机关等不算。
            return type == EntityRoleType::kMonster || type == EntityRoleType::kElite;
        case RoleCheck::TypeEq:
            return static_cast<int32_t>(type) == pred.id;
        case RoleCheck::Sign:
            return hasAny(identity.roleTags, pred.roleTags);
        }
        return false;
    }
    case PredKind::Skill:
        return inst && evalSkill(world, who, pred, *inst);
    case PredKind::Artifact:
    {
        if (!inst)
            return false;
        // 事件携带的神器标识/槽位与条件参数精确相等；参数 0 永不匹配正标识。
        switch (static_cast<ArtifactCheck>(pred.subKind))
        {
        case ArtifactCheck::Id:
            return inst->artifactId > 0 && std::any_of(pred.ids.begin(), pred.ids.end(), [&](int32_t id) {
                       return id == inst->artifactId;
                   });
        case ArtifactCheck::Index:
            return inst->artifactIndex > 0 && std::any_of(pred.ids.begin(), pred.ids.end(), [&](int32_t id) {
                       return id == inst->artifactIndex;
                   });
        case ArtifactCheck::None:
            return false;
        }
        return false;
    }
    case PredKind::Event:
    {
        // 能力只读取持有者当前同步命中作用域，不把事件载荷当作暴击历史。
        if (query.fromAbility && pred.subKind == static_cast<int32_t>(EventCheck::AbilityCrit))
        {
            const auto* abilities = world.ecs().tryGet<AbilityListComponent>(query.self);
            return abilities && abilities->hitCritical;
        }
        if (!inst)
            return false;
        switch (static_cast<EventCheck>(pred.subKind))
        {
        case EventCheck::TargetDead:
            return inst->targetDead ||
                   (world.ecs().alive(inst->eventTarget) && world.ecs().has<HealthComponent>(inst->eventTarget) &&
                    world.ecs().get<HealthComponent>(inst->eventTarget).dead);
        case EventCheck::Crit:
        case EventCheck::AbilityCrit:
            return inst->critical;
        case EventCheck::DarkHit:
        case EventCheck::LightHit:
        {
            const auto* hit = world.ecs().tryGet<HitStateComponent>(query.self);
            if (!hit || hit->beHitEffectId <= 0)
                return false;
            const auto* effect = conf::Config::instance().find<EffectDef>(hit->beHitEffectId);
            const int32_t type = pred.subKind == static_cast<int32_t>(EventCheck::DarkHit) ? 2 : 1;
            return effect && effect->effectType == type;
        }
        case EventCheck::UseTp:
            return inst->tpSpent >= pred.min;
        default:
            return false;
        }
    }
    case PredKind::Timer:
    {
        if (!world.ecs().has<RoleStateComponent>(who))
            return false;
        const auto& state = world.ecs().get<RoleStateComponent>(who);
        switch (static_cast<TimerCheck>(pred.subKind))
        {
        case TimerCheck::Moved:
            return state.movedSec >= pred.min;
        case TimerCheck::Standing:
            return state.standingSec >= pred.min;
        case TimerCheck::Moving:
            // 连续移动秒数须严格大于阈值，相等时尚未满足条件。
            return state.movedSec > pred.min;
        default:
            return false;
        }
    }
    case PredKind::Misc:
    {
        switch (static_cast<MiscCheck>(pred.subKind))
        {
        case MiscCheck::MpEnough:
            return world.ecs().has<HealthComponent>(who) && world.ecs().get<HealthComponent>(who).mp >= pred.min;
        case MiscCheck::CrystalEnough:
            return false;
        case MiscCheck::ComboEval:
        {
            const Fixed need = pred.hasMin ? pred.min : Fixed::fromInt(pred.id);
            return world.ecs().has<ComboMeterComponent>(who) &&
                   Fixed::fromInt(world.ecs().get<ComboMeterComponent>(who).grade) >= need;
        }
        case MiscCheck::Never:
            return false;
        default:
            return false;
        }
    }
    default:
        return false;
    }
}
}  // namespace mugen::sim::buff::detail
