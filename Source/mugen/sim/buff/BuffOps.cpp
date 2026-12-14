#include "mugen/sim/buff/BuffInternal.h"
#include "mugen/sim/base/Rng.h"
#include "mugen/sim/combat/DamageRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/motion/MotionComponents.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/MacroDefinition.h"
#include <algorithm>
#include <utility>

namespace mugen::sim::buff::detail
{
namespace
{
using namespace conf::battle;

// 动态属性只覆盖同一来源的同项修正，独立加成保留各自的记录。
void putStat(World& world, Entity entity, int32_t stat, Fixed value, uint32_t source, bool replace)
{
    if (!world.ecs().has<StatsComponent>(entity))
        return;
    auto& mods = world.ecs().get<StatsComponent>(entity).mods;
    if (replace)
    {
        for (auto& mod : mods)
            if (mod.source == source && mod.stat == stat)
            {
                mod.value = value;
                return;
            }
    }
    mods.push_back({stat, value, source});
}

// 回调负载来自该实例的有效常驻操作，安装槽只保存身份。
const BuffOp* persistentOp(const BuffDef& def, BuffOpKind kind)
{
    for (const auto& op : def.persistent)
        if (op.effect == OpEffect::Active && op.kind == kind)
            return &op;
    return nullptr;
}

// 首个直接归属的同配置召唤体取得不可变绑定，回调槽允许后安装者覆盖。
void bindSummon(World& world, Entity holder, uint32_t serial, int32_t roleId)
{
    auto* inst = findInstance(world, holder, serial);
    if (!inst || inst->removing || !inst->latched || inst->boundSummon.value != 0 || inst->summonByeFired || roleId <= 0)
        return;
    Entity summoned;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (summoned.value == 0 && identity.kind == SpawnKind::Role && identity.roleType == EntityRoleType::kSummon &&
            identity.owner == holder && identity.configId == roleId)
            summoned = entity;
    });
    if (summoned.value == 0)
        return;
    inst = findInstance(world, holder, serial);
    if (!inst || inst->removing)
        return;
    inst->boundSummon = summoned;
    world.ecs().get<BuffListComponent>(summoned).summonDeathHook = {holder, serial};
    const auto* health = world.ecs().tryGet<HealthComponent>(summoned);
    const auto* state = world.ecs().tryGet<RoleStateComponent>(summoned);
    if (health && health->dead && state && state->deathAnnounced)
        rules::notifySummonDeath(world, summoned);
}

// 将配置中的表现效果转换为角色提示，未支持的种类不产生事件。
void visualCue(World& world, Entity entity, VisualKind kind, int32_t on, int32_t inkSpineId)
{
    CueKind cue = CueKind::FightTip;
    if (kind == VisualKind::WhiteFrame)
        cue = CueKind::WhiteFrame;
    else if (kind == VisualKind::StealthView)
        cue = CueKind::StealthView;
    else if (kind == VisualKind::SuperArmorOutline)
        cue = CueKind::SuperArmorOutline;
    else if (kind == VisualKind::InkScreen)
        cue = CueKind::InkScreen;
    else
        return;
    CueEvent event;
    event.entity = entity;
    event.kind   = cue;
    event.param  = on;
    // 全屏墨渍只在合上（on != 0）时携带资源；解除不带，避免误停仍在播放的实例。
    if (cue == CueKind::InkScreen && on != 0)
        event.id = inkSpineId;
    world.ecs().singleton<EventQueue<CueEvent>>().push(event);
}

// 敌对关系由持有者的敌对掩码决定。
bool hostile(const IdentityComponent& self, const IdentityComponent& other)
{
    return hasAny(self.hostileMask, other.camp);
}

// 友方要求阵营相等。
bool sameCamp(const IdentityComponent& self, const IdentityComponent& other)
{
    return self.camp == other.camp;
}

// 每次直接施加都从父实例读取当前事件目标，按角色创建顺序收集接收者。
std::vector<Entity> selectTargets(Exec& exec, int32_t selector)
{
    auto& world = *exec.world;
    auto* inst  = findInstance(world, exec.self, exec.serial);
    const Entity eventTarget = inst ? inst->eventTarget : Entity{};
    const Entity self        = exec.self;
    std::vector<Entity> out;
    if (!world.ecs().has<IdentityComponent>(self))
        return out;
    const auto& selfId = world.ecs().get<IdentityComponent>(self);
    auto accept        = [&](Entity entity, const IdentityComponent& identity) {
        if (world.ecs().has<InactiveComponent>(entity) || world.ecs().has<DespawningComponent>(entity))
            return;
        if (identity.kind != SpawnKind::Role)
            return;
        switch (selector)
        {
        case 1:
            if (entity == self)
                out.push_back(entity);
            break;
        case 2:
            if (entity == eventTarget)
                out.push_back(entity);
            break;
        case 3:
            if (world.ecs().alive(eventTarget) && world.ecs().has<IdentityComponent>(eventTarget) &&
                sameCamp(world.ecs().get<IdentityComponent>(eventTarget), identity))
                out.push_back(entity);
            break;
        case 4:
            if (sameCamp(selfId, identity))
                out.push_back(entity);
            break;
        case 5:
            if (hostile(selfId, identity))
                out.push_back(entity);
            break;
        case 6:
            if (identity.roleType == mugen::EntityRoleType::kBoss)
                out.push_back(entity);
            break;
        case 7:
            if (identity.roleType == mugen::EntityRoleType::kMonster ||
                identity.roleType == mugen::EntityRoleType::kElite)
                out.push_back(entity);
            break;
        case 8:
            if (entity == self && eventTarget == self)
                out.push_back(entity);
            break;
        case 9:
            out.push_back(entity);
            break;
        case 10:
            if (entity != self && hostile(selfId, identity))
                out.push_back(entity);
            break;
        default:
            break;
        }
    };
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) { accept(entity, identity); });
    return out;
}

// 范围按地面横向和纵深计算，矩形边界也算命中。
bool inArea(World& world, Entity origin, Entity other, Fixed rx, Fixed rz)
{
    if (!world.ecs().has<TransformComponent>(origin) || !world.ecs().has<TransformComponent>(other))
        return false;
    const auto& a = world.ecs().get<TransformComponent>(origin).position;
    const auto& b = world.ecs().get<TransformComponent>(other).position;
    const Fixed dx = a.x > b.x ? a.x - b.x : b.x - a.x;
    const Fixed dz = a.z > b.z ? a.z - b.z : b.z - a.z;
    return dx <= rx && dz <= rz;
}

// 正权重参与抽样。总权重非正时直接取首项，抽到区间上界时取末项。
int32_t pickWeighted(World& world, const std::vector<Fixed>& weights)
{
    if (weights.empty())
        return 0;
    Fixed total{};
    for (const Fixed weight : weights)
        if (weight > Fixed{})
            total += weight;
    if (total <= Fixed{})
        return 0;
    const Fixed draw = rng::draw(world, rng::DrawKind::Choice) / Fixed::fromInt(100) * total;
    Fixed walked{};
    for (size_t i = 0; i < weights.size(); ++i)
    {
        if (weights[i] <= Fixed{})
            continue;
        walked += weights[i];
        if (draw < walked)
            return static_cast<int32_t>(i);
    }
    return static_cast<int32_t>(weights.size() - 1);
}

// 清空一个冷却周期，同时补满可累积的施放次数。
void resetCooldown(SkillRuntime& skill)
{
    skill.cd = {};
    skill.timing = false;
    skill.releaseCount = skill.releaseMax;
}

// 按总充能时间的向上取整秒数筛槽；同槽任一步符合即整体重置。
void resetBaseSkillCooldowns(World& world, Entity entity, const BuffOp& op)
{
    if (!world.ecs().has<SkillBookComponent>(entity) || op.resetCount <= 0)
        return;
    auto& book = world.ecs().get<SkillBookComponent>(entity);
    std::vector<int32_t> slots;
    for (const auto& skill : book.skills)
    {
        if (!skill::rules::isBaseSkill(skill))
            continue;
        const int32_t extraCharges = std::max(0, skill.releaseMax - skill.releaseCount - 1);
        const Fixed seconds = ((skill.cd + Fixed::fromInt(extraCharges) * skill.coldMaxTime) /
                               Fixed::fromInt(1000)).ceil();
        const bool over = op.resetThresholdSeconds > Fixed{} && seconds > op.resetThresholdSeconds;
        const bool under = op.resetThresholdSeconds < Fixed{} && seconds < -op.resetThresholdSeconds;
        if (seconds != Fixed{} && (over || under) &&
            std::find(slots.begin(), slots.end(), skill.slot) == slots.end())
            slots.push_back(skill.slot);
    }
    const int32_t count = std::min(op.resetCount, static_cast<int32_t>(slots.size()));
    for (int32_t i = 0; i < count; ++i)
    {
        if (op.random)
        {
            const int32_t pick = rng::drawN(world, rng::DrawKind::Choice, i, static_cast<int32_t>(slots.size()) - 1);
            std::swap(slots[static_cast<size_t>(i)], slots[static_cast<size_t>(pick)]);
        }
        for (auto& skill : book.skills)
            if (skill.slot == slots[static_cast<size_t>(i)])
                resetCooldown(skill);
    }
}

// 按需修改时优先绑定技能，再看事件技能。两者都没有时作用于全部技能。
void eachCdSkill(World& world, Entity entity, const BuffOp& op, int32_t bound, int32_t eventSkill, const auto& fn)
{
    if (!world.ecs().has<SkillBookComponent>(entity))
        return;
    auto& book = world.ecs().get<SkillBookComponent>(entity);
    const int32_t demand = bound > 0 ? bound : eventSkill;
    for (auto& skill : book.skills)
    {
        const auto key = book.entries[static_cast<size_t>(skill.slot)];
        switch (op.cdTarget)
        {
        case CdTarget::Slots:
            if (std::any_of(op.targets.begin(), op.targets.end(), [key](SkillEntryKey target) {
                    return matchesSkillEntry(target, key);
                }))
                fn(skill);
            break;
        case CdTarget::All:
            fn(skill);
            break;
        case CdTarget::Demand:
            if (demand <= 0 || skill.configId == demand)
                fn(skill);
            break;
        case CdTarget::BaseSkills:
            if (skill::rules::isBaseSkill(skill))
                fn(skill);
            break;
        case CdTarget::Bound:
            if (bound > 0 && skill.configId == bound)
                fn(skill);
            break;
        case CdTarget::None:
        case CdTarget::ArtifactSlots:
            break;
        }
    }
}

// 先确定槽位顺序，按原槽下标读取阈值和增量。剩余时间恰等于阈值时不修改。
void applyPerSlotCd(World& world, Entity entity, const BuffOp& op)
{
    if (!world.ecs().has<SkillBookComponent>(entity) || op.targets.empty())
        return;
    auto& book          = world.ecs().get<SkillBookComponent>(entity);
    const int32_t total = static_cast<int32_t>(op.targets.size());
    int32_t n           = op.i0;
    if (n > total)
        n = total;
    if (n <= 0)
        return;
    std::vector<int32_t> order(static_cast<size_t>(total));
    for (int32_t i = 0; i < total; ++i)
        order[static_cast<size_t>(i)] = i;
    if (op.pick == PickMode::RandomOne)
    {
        for (int32_t i = 0; i < n; ++i)
        {
            const int32_t span = total - i;
            int32_t off        = 0;
            if (span > 1)
            {
                const int64_t draw = rng::draw(world, rng::DrawKind::Choice).toInt();
                off                = static_cast<int32_t>(draw % span);
                if (off < 0)
                    off = 0;
            }
            std::swap(order[static_cast<size_t>(i)], order[static_cast<size_t>(i + off)]);
        }
    }
    for (int32_t i = 0; i < n; ++i)
    {
        const int32_t index       = order[static_cast<size_t>(i)];
        const auto target         = op.targets[static_cast<size_t>(index)];
        const Fixed threshold     = static_cast<size_t>(index) < op.table.size()
                                        ? op.table[static_cast<size_t>(index)]
                                        : Fixed{};
        const int32_t base        = static_cast<size_t>(index) < op.ids2.size()
                                        ? op.ids2[static_cast<size_t>(index)]
                                        : 1;
        const Fixed amount        = static_cast<size_t>(index) < op.extra.size()
                                        ? op.extra[static_cast<size_t>(index)]
                                        : Fixed{};
        const Fixed absAmount     = amount < Fixed{} ? -amount : amount;
        for (auto& skill : book.skills)
        {
            if (!matchesSkillEntry(target, book.entries[static_cast<size_t>(skill.slot)]))
                continue;
            const Fixed time = skill.cd;
            if (time == Fixed{})
                continue;
            const bool over  = threshold > Fixed{} && time > threshold;
            const bool under = threshold < Fixed{} && time < -threshold;
            if (!over && !under)
                continue;
            if (absAmount <= Fixed::fromInt(1))
            {
                const Fixed scale = Fixed::fromInt(1) + amount;
                if (base == 1)
                    skill.cd = skill.coldMaxTime * scale;
                else if (base == 2)
                    skill.cd = skill.cd * scale;
            }
            else
            {
                const Fixed delta = amount * Fixed::fromInt(1000);
                skill.cd += delta;
                skill.coldMaxTime += delta;
            }
            if (skill.cd < Fixed{})
                skill.cd = {};
            skill.timing = skill.cd > Fixed{};
        }
    }
}

}  // namespace

// 只重试已生效、未绑定且尚未收到结束通知的链接。基础计时早退不取消等待。
void retrySummonBinding(World& world, Entity entity, uint32_t serial)
{
    const auto* inst = findInstance(world, entity, serial);
    const auto* def = inst ? buffDef(inst->id) : nullptr;
    if (!inst || inst->removing || !def || inst->boundSummon.value != 0 || inst->summonByeFired)
        return;
    const auto* link = persistentOp(*def, BuffOpKind::SummonLink);
    if (!link)
        return;
    const int32_t roleId = link->summonRoleId;
    bindSummon(world, entity, serial, roleId);
}

// 完成事实先于反响；只有本实例的两种保护被反转，其他属性仍由正常生命周期管理。
void summonBye(World& world, Entity entity, uint32_t serial)
{
    auto* inst = findInstance(world, entity, serial);
    const auto* def = inst ? buffDef(inst->id) : nullptr;
    if (!inst || !def || inst->summonByeFired || !persistentOp(*def, BuffOpKind::SummonLink))
        return;
    const auto* ability = persistentOp(*def, BuffOpKind::Ability);
    const int32_t abilityId = ability ? ability->i0 : 0;
    inst->summonByeFired = true;
    if (auto* stats = world.ecs().tryGet<StatsComponent>(entity))
        std::erase_if(stats->mods, [serial](const StatMod& mod) {
            return mod.source == serial &&
                   (mod.stat == static_cast<int32_t>(BuffStat::AvoidHurt) ||
                    mod.stat == static_cast<int32_t>(BuffStat::HpLock));
        });

    const auto* list = world.ecs().tryGet<BuffListComponent>(entity);
    if (!list || abilityId <= 0)
        return;
    const uint32_t rattleSerial = list->dummyRattleSerial;
    const auto* rattle = findInstance(world, entity, rattleSerial);
    const auto* rattleDef = rattle ? buffDef(rattle->id) : nullptr;
    if (!rattle || rattle->removing || !rattleDef)
        return;
    const auto* callback = persistentOp(*rattleDef, BuffOpKind::OnSummonDeath);
    if (!callback || callback->i0 != abilityId)
        return;
    const auto ids = callback->ids;
    for (const int32_t id : ids)
    {
        if (!world.ecs().alive(entity))
            return;
        admitEntityBuff(world, entity, id);
    }
}

// 每层退出先清回调槽。嵌套操作可能装入新回调，常驻效果撤销时不能再清一次。
void exitSummonCallbacks(World& world, Entity entity, uint32_t serial)
{
    const auto* inst = findInstance(world, entity, serial);
    const auto* def = inst ? buffDef(inst->id) : nullptr;
    if (!inst || !def || !inst->latched)
        return;
    const bool linked = persistentOp(*def, BuffOpKind::SummonLink) != nullptr;
    const bool rattle = persistentOp(*def, BuffOpKind::OnSummonDeath) != nullptr;
    const Entity summoned = inst->boundSummon;
    if (rattle)
        world.ecs().get<BuffListComponent>(entity).dummyRattleSerial = 0;
    if (linked)
    {
        if (auto* remote = world.ecs().tryGet<BuffListComponent>(summoned);
            remote && remote->summonDeathHook.holder == entity && remote->summonDeathHook.serial == serial)
            remote->summonDeathHook = {};
        summonBye(world, entity, serial);
    }
}

// 退出时只清理已触发的状态子效果。普通监视器保留子效果，分层 Kids 遵循 Exit 掩码。
void exitChildren(World& world, Entity entity, uint32_t serial, bool layerExit)
{
    auto* inst = findInstance(world, entity, serial);
    const auto* def = inst ? buffDef(inst->id) : nullptr;
    if (!inst || !def)
        return;
    const Entity target = inst->eventTarget;
    std::vector<int32_t> children;
    for (size_t i = 0; i < def->watch.size(); ++i)
    {
        const auto& op = def->watch[i];
        if (op.kind != BuffOpKind::StateTimer)
            continue;
        const uint32_t mask = 1u << static_cast<uint32_t>(i);
        if ((inst->watchBits & mask) == 0)
            continue;
        // 先撤掉清理标记，后续子效果的移除钩子可能重入当前父实例。
        inst->watchBits &= ~mask;
        children.insert(children.end(), op.ids.begin(), op.ids.end());
    }
    if (layerExit && inst->latched && (def->activation.releaseOn & static_cast<int32_t>(BuffHook::Exit)) != 0)
        for (const auto& op : def->persistent)
            if (op.effect == OpEffect::Active && op.kind == BuffOpKind::Kids)
                children.insert(children.end(), op.ids.begin(), op.ids.end());
    for (const int32_t id : children)
        removeChild(world, entity, target, id);
}

// 无法移动时位移倍率清零；可移动时按移速修正重建。
void syncMoveScale(World& world, Entity entity)
{
    if (!world.ecs().has<DisplacementComponent>(entity))
        return;
    auto& scale = world.ecs().get<DisplacementComponent>(entity).velocityScale;
    if (world.ecs().has<StatusFlagsComponent>(entity) && !world.ecs().get<StatusFlagsComponent>(entity).canMove())
    {
        scale = {};
        return;
    }
    Fixed x = Fixed::fromInt(1);
    Fixed z = Fixed::fromInt(1);
    if (world.ecs().has<StatsComponent>(entity))
    {
        const auto& stats = world.ecs().get<StatsComponent>(entity);
        x = stats.finalStat(BuffStat::MoveScaleX);
        z = stats.finalStat(BuffStat::MoveScaleZ);
    }
    scale = {x, Fixed::fromInt(1), z};
}

namespace
{
// 按来源撤销属性、技能、免疫和嘲讽登记。即使当前定义缺失，这些记录也要清掉。
void eraseSourceModifiers(World& world, Entity entity, uint32_t serial)
{
    if (world.ecs().has<StatsComponent>(entity))
    {
        auto& mods = world.ecs().get<StatsComponent>(entity).mods;
        std::erase_if(mods, [serial](const StatMod& mod) { return mod.source == serial; });
    }
    if (world.ecs().has<SkillBookComponent>(entity))
    {
        auto& mods = world.ecs().get<SkillBookComponent>(entity).mods;
        std::erase_if(mods, [serial](const SkillMod& mod) { return mod.source == serial; });
    }
    if (world.ecs().has<BuffListComponent>(entity))
    {
        auto& immune = world.ecs().get<BuffListComponent>(entity).immunity;
        std::erase_if(immune, [serial](const BuffImmune& row) { return row.source == serial; });
    }
    if (world.ecs().has<TauntTableComponent>(entity))
    {
        auto& entries = world.ecs().get<TauntTableComponent>(entity).entries;
        std::erase_if(entries, [serial](const TauntEntry& row) { return row.source == serial; });
    }
}

// 指定槽位可随机取一项，其他作用域只登记一条修正。退出时用实例序号统一撤销。
void applySkillMod(World& world, Entity self, uint32_t serial, const BuffOp& op, Fixed value)
{
    if (world.ecs().has<SkillBookComponent>(self))
    {
        auto& book = world.ecs().get<SkillBookComponent>(self);
        if (op.scope == SkillScope::Slots)
        {
            if (op.random && !op.targets.empty())
            {
                const int32_t index = rng::drawN(world, rng::DrawKind::Choice, 0,
                                                static_cast<int32_t>(op.targets.size()) - 1);
                book.mods.push_back({op.field, op.scope, op.targets[static_cast<size_t>(index)], value, serial});
            }
            else
                for (const auto target : op.targets)
                    book.mods.push_back({op.field, op.scope, target, value, serial});
        }
        else
            book.mods.push_back({op.field, op.scope, {}, value, serial});
    }
}

// 先对单层伤害向下取整再乘层数，生命结算仍使用准入时捕获的施加者。
void applyPeriodicHp(World& world, Entity self, const BuffInstance* inst, Fixed value)
{
    const Entity attacker = inst->applicator.value != 0 ? inst->applicator : self;
    Fixed addition{};
    if (const auto* identity = world.ecs().tryGet<IdentityComponent>(attacker))
        addition = std::max(Fixed{}, Fixed::fromInt(identity->level)) *
                   conf::kBuffHurtDefaultAddition;
    const Fixed hurt =
        (combat::rules::standardHurt(world, attacker) * (value * (Fixed::fromInt(1) + addition))).floor() *
        Fixed::fromInt(std::max(1, inst->stacks));
    if (hurt != Fixed{} && world.ecs().has<HealthComponent>(self))
        health::rules::applyDelta(world, self, hurt, hurt < Fixed{} ? HpCause::Dot : HpCause::Heal,
                                  inst->applicator, {});
}

// 生命变更走统一结算，能量和法力限制在上限内，怒气只限制下限。
void applyResource(Exec& exec, const BuffOp& op, const BuffInstance* inst, Fixed value)
{
    auto& world = *exec.world;
    const Entity self = exec.self;
    if (op.res == ResourceId::Hp && world.ecs().has<HealthComponent>(self))
    {
        const HpCause cause = value >= Fixed{} ? HpCause::Heal : HpCause::Dot;
        const Entity applicator = exec.fromAbility ? exec.abilityApplicator : inst->applicator;
        health::rules::applyDelta(world, self, value, cause, applicator, {}, op.ignoreShield);
    }
    else if (op.res == ResourceId::Mp && world.ecs().has<HealthComponent>(self))
    {
        auto& health = world.ecs().get<HealthComponent>(self);
        health.mp  = std::clamp(health.mp + value, Fixed{}, health.maxMp);
    }
    else if (op.res == ResourceId::Ep && world.ecs().has<HealthComponent>(self))
    {
        auto& health = world.ecs().get<HealthComponent>(self);
        health.ep  = std::clamp(health.ep + value, Fixed{}, health.maxEp);
    }
    else if (op.res == ResourceId::Anger && world.ecs().has<AngerComponent>(self))
    {
        auto& anger = world.ecs().get<AngerComponent>(self);
        anger.value = std::max(Fixed{}, anger.value + value);
    }
}

// 子效果共享本次钩子捕获的目标和技能。每次准入前确认父实例仍在。
void applyKids(World& world, Entity self, uint32_t serial, const BuffInstance& parent, const BuffOp& op)
{
    const Entity target = parent.eventTarget;
    BuffContext child;
    child.boundSkill = parent.boundSkill;
    child.frontSkillId = parent.skillId > 0 ? parent.skillId : 0;
    const auto ids = op.ids;
    for (const int32_t id : ids)
    {
        if (!findInstance(world, self, serial))
            return;
        admitChild(world, self, target, id, child);
    }
}

// 能力先选择持有者或事件目标，子效果再按自身选择器分派，接收者使用独立的准入上下文。
void applyAbilityBuffs(Exec& exec, const BuffOp& op)
{
    auto& world = *exec.world;
    const Entity self = exec.self;
    MG_ASSERT(op.pick == PickMode::All && "Ability Apply requires PickMode::All");
    MG_ASSERT((op.to == ApplyTo::Self || op.to == ApplyTo::EventTarget) &&
              "Ability Apply requires a holder or event target pool");
    const Entity base = op.to == ApplyTo::EventTarget ? exec.abilityContext.target : self;
    if (!world.ecs().alive(base) || !world.ecs().has<BuffListComponent>(base))
        return;
    const auto ids = op.ids;
    for (const int32_t id : ids)
    {
        const auto* ability = findAbility(world, self, exec.abilitySerial);
        if (!ability || !ability->active)
            break;
        admitEntityBuff(world, base, id);
    }
}

// 普通施加每次操作只选一次配置，所有副本共用结果。顺序选择在子回调前推进游标。
std::vector<int32_t> pickBuffIds(World& world, BuffInstance& inst, const BuffOp& op)
{
    std::vector<int32_t> ids = op.ids;
    if (op.pick == PickMode::Weighted || op.pick == PickMode::RandomOne)
    {
        int32_t index;
        if (op.pick == PickMode::Weighted)
            index = pickWeighted(world, op.table);
        else
            index = static_cast<int32_t>(rng::draw(world, rng::DrawKind::Choice).toInt()) %
                    std::max(1, static_cast<int32_t>(ids.size()));
        if (!ids.empty())
            ids = {ids[static_cast<size_t>(std::clamp(index, 0, static_cast<int32_t>(ids.size()) - 1))]};
    }
    else if (op.pick == PickMode::Sequential && !ids.empty())
    {
        const int32_t index = inst.cursor % static_cast<int32_t>(ids.size());
        inst.cursor++;
        ids = {ids[static_cast<size_t>(index)]};
    }
    return ids;
}

// 对每个子配置重新选取接收者。直接指定施加者时保留原句柄，其他选择器从当前世界取目标。
void applyToTargets(Exec& exec, const BuffOp& op, Entity applicator, int32_t id, const BuffContext& context)
{
    auto& world = *exec.world;
    const Entity self = exec.self;
    int32_t selector  = 1;
    if (op.to == ApplyTo::Applicator)
        selector = 0;
    else if (op.to == ApplyTo::EventTarget)
        selector = 2;
    else if (op.to == ApplyTo::Self)
        selector = 1;
    else if (op.to == ApplyTo::Area)
        selector = op.i0;
    std::vector<Entity> targets;
    if (selector == 0)
        targets = {applicator};
    else
        targets = selectTargets(exec, selector);
    for (Entity target : targets)
    {
        if (op.to == ApplyTo::Area && !inArea(world, self, target, op.f0, op.f1))
            continue;
        if (!world.ecs().alive(target) || !world.ecs().has<BuffListComponent>(target))
            continue;
        rules::admit(world, target, id, context);
    }
}

// 先固定副本数、配置和父技能信息。每个副本按配置顺序同步准入，父实例消失时停止后续配置。
void applyBuffs(Exec& exec, const BuffOp& op, Fixed value)
{
    auto& world = *exec.world;
    const Entity self = exec.self;
    const uint32_t serial = exec.serial;
    auto* inst = findInstance(world, self, serial);
    if (!inst)
        return;
    const int32_t copies = op.value.kind == ValueKind::None ? 1 : static_cast<int32_t>(value.toInt());
    if (copies <= 0)
        return;
    const auto ids = pickBuffIds(world, *inst, op);
    const Entity eventTarget = inst->eventTarget;
    const Entity applicator = inst->applicator;
    BuffContext context;
    context.applicator = applicator.value != 0 ? applicator : self;
    context.boundSkill = inst->boundSkill;
    context.frontSkillId = inst->skillId > 0 ? inst->skillId : 0;
    context.target = eventTarget;
    for (int32_t n = 0; n < copies; ++n)
        for (const int32_t id : ids)
        {
            if (!findInstance(world, self, serial))
                return;
            if (op.to == ApplyTo::ByChildTarget || op.to == ApplyTo::None)
            {
                admitChild(world, self, eventTarget, id, context);
                continue;
            }
            applyToTargets(exec, op, applicator, id, context);
        }
}

// 先记录匹配实例与指定层数。全部移除时按执行时的层数处理，允许前序退出回调补层。
int32_t removeMatchingLayers(World& world, Entity self, const BuffOp& removal)
{
    std::vector<std::pair<uint32_t, int32_t>> matches;
    for (const auto& row : world.ecs().get<BuffListComponent>(self).instances)
    {
        if (row.removing)
            continue;
        const auto* def = buffDef(row.id);
        auto found = removal.ids.end();
        if (removal.by == RemoveBy::Id)
            found = std::find(removal.ids.begin(), removal.ids.end(), row.id);
        else if (removal.by == RemoveBy::Rule && def)
            found = std::find(removal.ids.begin(), removal.ids.end(), def->admission.ruleId);
        else if (removal.by == RemoveBy::Type && def)
            found = std::find(removal.ids.begin(), removal.ids.end(), def->admission.buffType);
        if (found == removal.ids.end())
            continue;
        const int32_t count = removal.stacks == StackSel::All
                                  ? row.stacks
                                  : removal.ids2[static_cast<size_t>(found - removal.ids.begin())];
        if (count > 0)
            matches.emplace_back(row.serial, count);
    }
    int32_t removed = 0;
    const RemovalPulse pulse = removal.stacks == StackSel::All ? RemovalPulse::Emit : RemovalPulse::Silent;
    for (const auto& [targetSerial, count] : matches)
    {
        const auto* current = findInstance(world, self, targetSerial);
        if (!current)
            continue;
        const int32_t layers = removal.stacks == StackSel::All ? current->stacks : count;
        if (removeLayers(world, self, targetSerial, layers, true, pulse) > 0)
            ++removed;
    }
    return removed;
}

// 表达式按次数静默移除子效果，列表按指定层数静默处理，全部移除保留末层的行为通知。
void executeRemoval(Exec& exec, const BuffOp& op, Fixed value, const BuffInstance* inst)
{
    auto& world = *exec.world;
    const Entity self = exec.self;
    // 退出回调可能删除执行者，先复制本次移除所需的参数。
    const BuffOp removal = op;
    const bool expr = removal.stacks == StackSel::Expr;
    const bool supported =
        (removal.by == RemoveBy::Id || removal.by == RemoveBy::Rule || removal.by == RemoveBy::Type) &&
        (removal.stacks == StackSel::All || removal.stacks == StackSel::Listed || expr) &&
        (expr ? removal.by == RemoveBy::Id && removal.to == ApplyTo::ByChildTarget
              : removal.to == ApplyTo::None || removal.to == ApplyTo::Self) &&
        (removal.stacks != StackSel::Listed ||
         (removal.by == RemoveBy::Id && removal.ids.size() == removal.ids2.size()));
    if (!supported)
    {
        MG_LOG_E("Unsupported buff removal operands");
        MG_ASSERT(supported && "Buff removal routing and layer operands must be supported");
        return;
    }
    int32_t removed = 0;
    if (expr)
    {
        const int32_t calls = static_cast<int32_t>(value.toInt());
        const Entity target = inst ? inst->eventTarget : exec.abilityContext.target;
        for (int32_t pass = 0; pass < calls; ++pass)
            for (const int32_t id : removal.ids)
                removed += removeChild(world, self, target, id, RemovalPulse::Silent);
    }
    else
    {
        if (!world.ecs().has<BuffListComponent>(self))
            return;
        removed = removeMatchingLayers(world, self, removal);
    }
    // 寄存器计实例而不计层数；正上限只封顶结果，不截断移除工作。
    exec.reg = Fixed::fromInt(removal.i0 > 0 && removed > removal.i0 ? removal.i0 : removed);
}

// 同一实例满足层数筛选后只计一次，不按层数加权。
int32_t countMatchingBuffs(const World& world, Entity self, const BuffOp& op)
{
    int32_t count = 0;
    if (world.ecs().has<BuffListComponent>(self))
        for (const auto& row : world.ecs().get<BuffListComponent>(self).instances)
        {
            if (row.removing)
                continue;
            const auto* def = buffDef(row.id);
            bool match      = false;
            if (op.countBy == CountBy::Id)
                match = row.id == op.i0;
            else if (op.countBy == CountBy::Rule && def)
                match = def->admission.ruleId == op.i0;
            else if (op.countBy == CountBy::Type && def)
                match = def->admission.buffType == op.i0;
            if (!match)
                continue;
            const bool stacks = op.stackCmp == StackCmp::None ||
                                (op.stackCmp == StackCmp::AtLeast && row.stacks >= op.i1) ||
                                (op.stackCmp == StackCmp::Equal && row.stacks == op.i1) ||
                                (op.stackCmp == StackCmp::NotEqual && row.stacks != op.i1) ||
                                (op.stackCmp == StackCmp::Below && row.stacks < op.i1);
            if (stacks)
                ++count;
        }
    return count;
}

// 技能冷却以毫秒保存。固定增减量由秒换算，基础比例直接使用当前战斗模式的配置毫秒数。
void modifyCooldown(World& world, Entity self, const BuffOp& op, Fixed value, const BuffInstance* inst)
{
    if (op.cdMode == CdMode::Reset && op.cdTarget == CdTarget::BaseSkills)
    {
        resetBaseSkillCooldowns(world, self, op);
        return;
    }
    if (op.cdMode == CdMode::PerSlot)
    {
        applyPerSlotCd(world, self, op);
        return;
    }
    eachCdSkill(world, self, op, inst->boundSkill, inst->skillId, [&](SkillRuntime& skill) {
        switch (op.cdMode)
        {
        case CdMode::Reset:
            resetCooldown(skill);
            break;
        case CdMode::SetRatio:
            skill.cd = skill.coldMaxTime * value;
            break;
        case CdMode::Add:
            skill.cd += value * Fixed::fromInt(1000);
            break;
        case CdMode::Reduce:
            skill.cd = std::max(Fixed{}, skill.cd - value * Fixed::fromInt(1000));
            break;
        case CdMode::AddBaseRatio:
        {
            const auto& def = conf::Config::instance().get<SkillDef>(skill.configId);
            const int64_t baseMs = world.setup().pvp ? def.pvpCdMs : def.cdMs;
            skill.cd += Fixed::fromInt(baseMs) * value;
            break;
        }
        case CdMode::None:
        case CdMode::PerSlot:
            break;
        }
    });
}

// 首次选择后实例固定使用该分支，嵌套操作与外层共享寄存器。
void executeChoice(Exec& exec, const BuffOp& op, BuffInstance& inst)
{
    auto& world = *exec.world;
    if (inst.choice < 0)
    {
        const int32_t count = static_cast<int32_t>(op.ids2.size());
        if (count == 0)
            inst.choice = 0;
        else if (op.pick == PickMode::RandomOne)
            inst.choice = rng::drawN(world, rng::DrawKind::Choice, 0, count - 1);
        else
            inst.choice = pickWeighted(world, op.table) % count;
    }
    const auto* def = buffDef(inst.id);
    if (!def || inst.choice < 0 || static_cast<size_t>(inst.choice) >= op.ids2.size())
        return;
    int32_t begin = op.choiceBegin;
    for (int32_t i = 0; i < inst.choice; ++i)
        begin += op.ids2[static_cast<size_t>(i)];
    const int32_t length = op.ids2[static_cast<size_t>(inst.choice)];
    for (int32_t i = 0; i < length; ++i)
    {
        const size_t index = static_cast<size_t>(begin + i);
        if (index < def->choicePool.size())
            execOp(exec, def->choicePool[index]);
    }
}
}  // namespace

// 常驻效果按配置顺序撤销。子效果退出可能重入，因此先固定事件目标和操作列表。
void revoke(World& world, Entity entity, uint32_t serial, bool removeKids)
{
    eraseSourceModifiers(world, entity, serial);
    auto* inst = findInstance(world, entity, serial);
    const auto* def = inst ? buffDef(inst->id) : nullptr;
    if (!def || !world.ecs().has<StatusFlagsComponent>(entity))
        return;
    const Entity target = inst->eventTarget;
    const auto persistent = def->persistent;
    for (const auto& op : persistent)
    {
        if (op.effect != OpEffect::Active)
            continue;
        if (op.kind == BuffOpKind::Flag)
        {
            if (auto* flags = world.ecs().tryGet<StatusFlagsComponent>(entity))
                flags->removeFlag(op.flag);
        }
        else if (op.kind == BuffOpKind::Shield && world.ecs().has<HealthComponent>(entity))
            world.ecs().get<HealthComponent>(entity).shield = {};
        else if (op.kind == BuffOpKind::Visual)
            visualCue(world, entity, op.visual, 0, 0);
        else if (op.kind == BuffOpKind::Kids && removeKids)
        {
            for (const int32_t id : op.ids)
                removeChild(world, entity, target, id);
        }
    }
    syncMoveScale(world, entity);
}

// 飘字跟随实际生效的目标，表现层按 Buff 标识读取类型。
static void emitBuffHurtWord(World& world, Entity self, int32_t buffId)
{
    CueEvent event;
    event.entity = self;
    event.kind   = CueKind::BuffHurtWord;
    event.id     = buffId;
    world.ecs().singleton<EventQueue<CueEvent>>().push(event);
}

// 操作先检查条件和首次生效限制，再按当前寄存器求值。能力操作没有对应的普通 Buff 实例。
void execOp(Exec& exec, const BuffOp& op)
{
    if (op.effect != OpEffect::Active)
        return;
    if (op.when.kind != PredKind::None &&
        !evalPredicate(Query{*exec.world, exec.self, exec.serial, exec.reg, exec.fromAbility}, op.when))
        return;
    if (op.onLatch && !exec.justLatched)
        return;
    auto& world = *exec.world;
    auto* inst  = findInstance(world, exec.self, exec.serial);
    if (!inst && !exec.fromAbility)
        return;
    const uint32_t serial = exec.serial;
    const Entity self     = exec.self;
    // 一次反转后，刷新与非末层属性重算都不能重新添加本实例的保护。
    if (inst && !exec.fromAbility && inst->summonByeFired &&
        (op.kind == BuffOpKind::HpLock ||
         (op.kind == BuffOpKind::Stat && (op.stat == BuffStat::AvoidHurt || op.stat == BuffStat::HpLock))))
        return;
    const Fixed value = evalValue(Query{*exec.world, exec.self, exec.serial, exec.reg, exec.fromAbility}, op.value);
    switch (op.kind)
    {
    case BuffOpKind::Stat:
        putStat(world, self, static_cast<int32_t>(op.stat), value, serial, op.live);
        if (op.stat == BuffStat::MoveScaleX || op.stat == BuffStat::MoveScaleZ)
            syncMoveScale(world, self);
        break;
    case BuffOpKind::Flag:
        if (world.ecs().has<StatusFlagsComponent>(self))
            world.ecs().get<StatusFlagsComponent>(self).addFlag(op.flag);
        if (op.flag == BuffFlag::Durance || op.flag == BuffFlag::Palsy || op.flag == BuffFlag::Stun ||
            op.flag == BuffFlag::Frozen)
            syncMoveScale(world, self);
        break;
    case BuffOpKind::SkillMod:
        applySkillMod(world, self, serial, op, value);
        break;
    case BuffOpKind::Immune:
        if (world.ecs().has<BuffListComponent>(self))
        {
            auto& list = world.ecs().get<BuffListComponent>(self);
            if (op.immune == ImmuneSel::All)
                list.immunity.push_back({static_cast<int32_t>(ImmuneSel::All), 0, serial});
            else
                for (const int32_t key : op.ids)
                    list.immunity.push_back({static_cast<int32_t>(op.immune), key, serial});
        }
        break;
    case BuffOpKind::HpLock:
        putStat(world, self, static_cast<int32_t>(BuffStat::HpLock), value, serial, true);
        break;
    case BuffOpKind::Shield:
        if (world.ecs().has<HealthComponent>(self))
            world.ecs().get<HealthComponent>(self).shield = value;
        break;
    case BuffOpKind::Taunt:
        if (world.ecs().has<TauntTableComponent>(self))
            world.ecs().get<TauntTableComponent>(self).entries.push_back({inst->applicator, value, serial});
        break;
    case BuffOpKind::Kids:
        applyKids(world, self, serial, *inst, op);
        break;
    case BuffOpKind::Visual:
        visualCue(world, self, op.visual, 1, op.inkSpineId);
        break;
    case BuffOpKind::Dot:
        if (exec.enterHurtWord == BuffHurtWord::Poison || exec.enterHurtWord == BuffHurtWord::Cold)
            emitBuffHurtWord(world, self, inst->id);
        applyPeriodicHp(world, self, inst, value);
        break;
    case BuffOpKind::Resource:
        applyResource(exec, op, inst, value);
        break;
    case BuffOpKind::Apply:
        if (exec.fromAbility)
            applyAbilityBuffs(exec, op);
        else
            applyBuffs(exec, op, value);
        break;
    case BuffOpKind::Remove:
        executeRemoval(exec, op, value, inst);
        break;
    case BuffOpKind::Count:
        exec.reg = Fixed::fromInt(countMatchingBuffs(world, self, op));
        break;
    case BuffOpKind::Cooldown:
        modifyCooldown(world, self, op, value, inst);
        break;
    case BuffOpKind::Extend:
        if (world.ecs().has<BuffListComponent>(self))
            for (auto& row : world.ecs().get<BuffListComponent>(self).instances)
            {
                const auto* def = buffDef(row.id);
                if (def && def->admission.ruleId == op.i0)
                {
                    row.maxTimes += op.i1;
                    break;
                }
            }
        break;
    case BuffOpKind::Ability:
        rules::admitAbility(world, self, op.i0 != 0 ? op.i0 : (op.ids.empty() ? 0 : op.ids.front()),
                            inst ? inst->applicator : self);
        break;
    case BuffOpKind::SpawnEffect:
        if (exec.fromAbility)
        {
            queueAbilityRoots(world, self, exec.abilitySerial, op, exec.abilityContext.target);
            break;
        }
        for (const int32_t id : op.ids)
        {
            SourceContext source;
            source.skillId = inst ? inst->skillId : -1;
            effect::rules::spawnFromRole(world, self, id, source);
        }
        break;
    case BuffOpKind::EnterCrazy:
        if (world.ecs().has<SkillCastComponent>(self))
        {
            auto& cast = world.ecs().get<SkillCastComponent>(self);
            if (!cast.crazy)
            {
                cast.crazy = true;
                // 只有实际开启曝气的 Buff 实例取得残影所有权；刷新不能抹掉已取得的门闩。
                if (!exec.fromAbility)
                    inst->latched = true;
            }
        }
        break;
    case BuffOpKind::Interrupt:
        if (world.ecs().has<SkillCastComponent>(self))
            skill::rules::forceInterrupt(world, self);
        break;
    case BuffOpKind::SetCost:
        break;
    case BuffOpKind::Sound:
        if (op.i0 > 0)
        {
            CueEvent event;
            event.entity = self;
            event.kind   = CueKind::Sound;
            event.id     = op.i0;
            world.ecs().singleton<EventQueue<CueEvent>>().push(event);
        }
        break;
    case BuffOpKind::ExitSelf:
        destroySerial(world, self, serial);
        break;
    case BuffOpKind::Choice:
        executeChoice(exec, op, *inst);
        break;
    case BuffOpKind::SummonLink:
        if (!exec.fromAbility)
        {
            const int32_t roleId = op.summonRoleId;
            bindSummon(world, self, serial, roleId);
        }
        break;
    case BuffOpKind::OnSummonDeath:
        if (!exec.fromAbility && exec.justLatched)
            world.ecs().get<BuffListComponent>(self).dummyRattleSerial = serial;
        break;
    case BuffOpKind::Watch:
    case BuffOpKind::StateTimer:
    case BuffOpKind::None:
        break;
    }
}

// 每组瞬时操作独享从零开始的寄存器。实例消失或能力停止时也恢复调用方的值。
void runOps(Exec& exec, const std::vector<BuffOp>& ops)
{
    const Fixed saved = exec.reg;
    exec.reg        = {};
    for (const auto& op : ops)
    {
        if (exec.fromAbility)
        {
            const auto* ability = findAbility(*exec.world, exec.self, exec.abilitySerial);
            if (!ability || !ability->active)
                break;
        }
        else if (!findInstance(*exec.world, exec.self, exec.serial))
            break;
        execOp(exec, op);
    }
    exec.reg = saved;
}

namespace
{
// 首次生效时移除和计数先写寄存器，常驻修正才能读到本次结果。
bool writesRegister(BuffOpKind kind)
{
    return kind == BuffOpKind::Remove || kind == BuffOpKind::Count;
}

// 三段操作共用寄存器。任一回调删除本实例后，不再处理后续操作或释放钩子。
bool applyFirstLatch(Exec& exec, const std::vector<BuffOp>& ops, const std::vector<BuffOp>& persistent)
{
    exec.justLatched = true;
    for (const auto& op : ops)
    {
        if (!findInstance(*exec.world, exec.self, exec.serial))
            return false;
        if (writesRegister(op.kind))
            execOp(exec, op);
    }
    if (!findInstance(*exec.world, exec.self, exec.serial))
        return false;
    for (const auto& op : persistent)
    {
        if (!findInstance(*exec.world, exec.self, exec.serial))
            return false;
        execOp(exec, op);
    }
    for (const auto& op : ops)
    {
        if (!findInstance(*exec.world, exec.self, exec.serial))
            return false;
        if (!writesRegister(op.kind))
            execOp(exec, op);
    }
    return true;
}

// 重复生效仅重施显式刷新项、动态属性以及 Tick 或 Begin 触发的子效果。
bool reapplyPersistent(Exec& exec, const std::vector<BuffOp>& persistent, int32_t hook)
{
    const int32_t childHooks = static_cast<int32_t>(BuffHook::Tick) | static_cast<int32_t>(BuffHook::Begin);
    for (const auto& op : persistent)
    {
        if (op.reapply || (op.kind == BuffOpKind::Kids && (hook & childHooks) != 0) ||
            (op.kind == BuffOpKind::Stat && op.live))
        {
            if (!findInstance(*exec.world, exec.self, exec.serial))
                return false;
            execOp(exec, op);
        }
    }
    return true;
}
}  // namespace

// Exit 先撤回调和状态子效果，再按重取的定义选择操作。执行后的释放仍使用这次捕获的掩码。
void onHook(World& world, Entity entity, uint32_t serial, int32_t hook)
{
    auto* inst = findInstance(world, entity, serial);
    const auto* def = inst ? buffDef(inst->id) : nullptr;
    if (!inst || !def)
        return;
    if (hook == static_cast<int32_t>(BuffHook::Exit))
    {
        exitSummonCallbacks(world, entity, serial);
        inst = findInstance(world, entity, serial);
        if (!inst)
            return;
        exitChildren(world, entity, serial);
        inst = findInstance(world, entity, serial);
        def = inst ? buffDef(inst->id) : nullptr;
        if (!inst || !def)
            return;
    }
    const bool was      = inst->latched;
    const bool latchNow = !was && (def->activation.latchOn & hook) != 0;
    Exec exec;
    exec.world  = &world;
    exec.self   = entity;
    exec.serial = serial;
    const auto persistent = def->persistent;
    const int32_t releaseOn = def->activation.releaseOn;
    std::vector<BuffOp> ops;
    if (hook == static_cast<int32_t>(BuffHook::Enter))
    {
        exec.enterHurtWord = def->presentation.hurtWord;
        ops = def->onEnter;
    }
    else if (hook == static_cast<int32_t>(BuffHook::Tick))
        ops = def->onTick;
    else if (hook == static_cast<int32_t>(BuffHook::Begin))
        ops = def->onBegin;
    else if (hook == static_cast<int32_t>(BuffHook::End))
        ops = def->onEnd;
    else if (hook == static_cast<int32_t>(BuffHook::Exit))
        ops = def->onExit;
    if (latchNow)
    {
        inst->latched = true;
        const auto word = def->presentation.hurtWord;
        if (word == BuffHurtWord::Stun || word == BuffHurtWord::Durance)
            emitBuffHurtWord(world, entity, inst->id);
        if (!applyFirstLatch(exec, ops, persistent))
            return;
    }
    else
    {
        if (was && (def->activation.latchOn & hook) != 0 && !reapplyPersistent(exec, persistent, hook))
            return;
        inst = findInstance(world, entity, serial);
        if (!inst)
            return;
        runOps(exec, ops);
    }
    inst = findInstance(world, entity, serial);
    if (!inst)
        return;
    if ((releaseOn & hook) != 0 && inst->latched)
    {
        inst->latched = false;
        revoke(world, entity, serial);
    }
}

// Exit 期间仍能按序号查到实例，removing 拦截重复删除。擦除后先写事实，再按需触发移除事件。
void destroySerial(World& world, Entity entity, uint32_t serial, RemovalPulse pulse)
{
    auto* inst = findInstance(world, entity, serial);
    if (!inst || !world.ecs().has<BuffListComponent>(entity))
        return;
    if (inst->removing)
        return;
    inst->removing = true;
    const int32_t id = inst->id;
    onHook(world, entity, serial, static_cast<int32_t>(BuffHook::Exit));
    inst = findInstance(world, entity, serial);
    if (inst && inst->latched)
    {
        inst->latched = false;
        // 退出钩子没有撤销时，仍撤销属性与标记，但留下已经加上的子 Buff。
        revoke(world, entity, serial, false);
    }
    if (!world.ecs().has<BuffListComponent>(entity))
        return;
    auto& list = world.ecs().get<BuffListComponent>(entity);
    std::erase_if(list.instances, [serial](const BuffInstance& row) { return row.serial == serial; });
    BuffEvent event;
    event.entity = entity;
    event.buffId = id;
    event.serial = serial;
    event.phase  = BuffPhase::Removed;
    world.ecs().singleton<EventQueue<BuffEvent>>().push(event);
    if (pulse == RemovalPulse::Emit)
    {
        BuffContext ctx;
        ctx.target = entity;
        rules::fire(world, entity, TriggerPoint::RemoveBuff, ctx);
    }
}
}  // namespace mugen::sim::buff::detail
