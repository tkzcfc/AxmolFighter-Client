#include "mugen/sim/buff/AbilityRules.h"
#include "mugen/sim/buff/BuffInternal.h"
#include "mugen/sim/artifact/ArtifactRules.h"
#include "mugen/sim/base/Rng.h"
#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/MacroDefinition.h"
#include <algorithm>

namespace mugen::sim::buff::detail
{
namespace
{
using namespace conf::battle;

// 队列引用只表示尚未交付的根；取消发生在任何清理回调之前。
void cancelAbilityRoots(World& world, Entity holder, uint32_t serial)
{
    std::erase_if(world.ecs().singleton<EventQueue<SpawnRequest>>().items, [holder, serial](const SpawnRequest& request) {
        return request.abilityRootCreator.holder == holder && request.abilityRootCreator.serial == serial;
    });
}
}  // namespace

// 世代检查由 tryGet 完成，返回的实例只在下一次回调之前借用。
AbilityInstance* findAbility(World& world, Entity holder, uint32_t serial)
{
    auto* list = world.ecs().tryGet<AbilityListComponent>(holder);
    if (!list)
        return nullptr;
    for (auto& ability : list->instances)
        if (ability.serial == serial)
            return &ability;
    return nullptr;
}

// 激活与恢复共用放置入口。根可放在目标位置，战斗归属仍是能力持有者。
void queueAbilityRoots(World& world, Entity holder, uint32_t serial, const BuffOp& op, Entity target)
{
    if (op.i0 == 2)
        return;
    Entity base = holder;
    if (op.i0 == 3)
    {
        base = target;
        if (base == holder)
        {
            // 以自身为目标时取消这次放置并清除冷却。
            if (auto* ability = findAbility(world, holder, serial))
                ability->cdLeft = {};
            return;
        }
    }
    else if (op.i0 != 1)
    {
        MG_LOG_E("Unsupported ability effect placement type {}", op.i0);
        MG_ASSERT(false && "Ability effect placement type must be 1, 2 or 3");
        return;
    }
    SourceContext source;
    source.skillId = -1;
    source.creatorKind = EffectCreatorKind::Capability;
    for (const int32_t id : op.ids)
        effect::rules::spawnFromBase(world, holder, base, id, source, {holder, serial});
}

// 先捕获根和停止操作，再取消待出生请求。清理回调新产生的同序号请求留给后续交付。
void finishAbility(World& world, Entity holder, uint32_t serial, AbilityEnd end, Entity stopTarget)
{
    std::vector<Entity> roots;
    std::vector<BuffOp> ops;
    {
        auto* ability = findAbility(world, holder, serial);
        if (!ability || (end == AbilityEnd::Stop && !ability->active))
            return;
        roots = ability->rootEffects;
        if (end == AbilityEnd::Stop)
            if (const auto* def = conf::Config::instance().find<AbilityDef>(ability->id))
                ops = def->ops;
        ability->active = false;
    }
    cancelAbilityRoots(world, holder, serial);
    // 显式停止阻断后继特效，到期释放沿用各根自身的后继设置。
    for (const Entity root : roots)
    {
        if (auto* info = world.ecs().tryGet<EffectInfoComponent>(root))
        {
            if (end == AbilityEnd::Stop)
                info->next = false;
            life::rules::despawn(world, root, DespawnReason::Interrupted);
        }
    }
    if (end == AbilityEnd::Dispose)
    {
        if (auto* list = world.ecs().tryGet<AbilityListComponent>(holder))
            std::erase_if(list->instances, [serial](const AbilityInstance& ability) { return ability.serial == serial; });
        return;
    }
    // 保留根历史；配置 Buff 按停止调用的目标清理，不回溯激活时的目标。
    for (const auto& op : ops)
    {
        if (op.effect != OpEffect::Active || op.kind != BuffOpKind::Apply)
            continue;
        const Entity base = op.to == ApplyTo::Self ? holder : stopTarget;
        if (!world.ecs().alive(base))
            continue;
        for (const int32_t id : op.ids)
            removeChild(world, base, {}, id);
    }
}

// 任意历史根消失即放弃整组，不销毁仍存活的旧根，也不把待交付当作丢失。
void recoverAbilityRoots(World& world, Entity holder, uint32_t serial)
{
    std::vector<BuffOp> ops;
    Entity target;
    {
        auto* ability = findAbility(world, holder, serial);
        const auto* def = ability ? conf::Config::instance().find<AbilityDef>(ability->id) : nullptr;
        if (!ability || !ability->active || ability->cdLeft > Fixed{} || !def ||
            (world.setup().pvp ? def->cdPvp : def->cd) != "-1"_fx || def->intervalSec != "-1"_fx)
            return;
        const bool missing = std::any_of(ability->rootEffects.begin(), ability->rootEffects.end(),
                                         [&](Entity root) { return !world.ecs().alive(root); });
        if (!missing)
            return;
        ops = def->ops;
        target = ability->target;
        ability->rootEffects.clear();
    }
    cancelAbilityRoots(world, holder, serial);
    for (const auto& op : ops)
        if (op.effect == OpEffect::Active && op.kind == BuffOpKind::SpawnEffect)
            queueAbilityRoots(world, holder, serial, op, target);
}

namespace
{
// 触发和计时只保留能力身份。抢占、效果回收与操作执行都可能改变能力列表。
class AbilityRuntime
{
public:
    // 只在一次同步调用中使用，实例的持久状态由能力列表保存。
    AbilityRuntime(World& world, Entity holder, uint32_t serial) : m_world(world), m_holder(holder), m_serial(serial) {}

    // 命中监听事件就更新目标。概率先于冷却判断，冷却中的事件也会消耗随机数。
    void trigger(TriggerPoint point, const BuffContext& context)
    {
        const BuffContext event = context;
        AbilityDef def;
        Entity applicator;
        int32_t boundSkill = -1;
        Fixed cdLeft;
        {
            auto* ability = findAbility(m_world, m_holder, m_serial);
            const auto* configured = ability ? conf::Config::instance().find<AbilityDef>(ability->id) : nullptr;
            if (!configured ||
                std::find(configured->events.begin(), configured->events.end(), point) == configured->events.end())
                return;
            if (configured->status != LowerStatus::Lowered)
                return;
            def = *configured;
            ability->target = event.target;
            applicator = ability->applicator;
            boundSkill = ability->boundSkill;
            cdLeft = ability->cdLeft;
        }
        const Fixed draw = rng::draw(m_world, rng::DrawKind::AbilityProb);
        if (draw > def.probability || cdLeft > Fixed{})
            return;
        Exec exec;
        exec.world       = &m_world;
        exec.self        = m_holder;
        exec.fromAbility = true;
        exec.abilityApplicator = applicator;
        exec.abilityContext = event;
        exec.abilitySerial = m_serial;
        if (!conditionsMet(exec, def))
            return;
        if (def.bindSkillType == 1 && event.skillId > 0 && boundSkill != event.skillId)
            return;
        if (!resolvePriority(def, event.target))
            return;
        {
            auto* ability = findAbility(m_world, m_holder, m_serial);
            if (!ability)
                return;
            ability->cdLeft = m_world.setup().pvp ? def.cdPvp : def.cd;
            ability->active = true;
            ability->spineElapsed = {};
        }
        runOps(exec, def.ops);
    }

    // 即使基础推进因死亡等条件早退，也要重查到期。只有精确的 −1 秒表示无限期。
    void tick(Fixed seconds)
    {
        advance(seconds);
        bool expired = false;
        {
            const auto* ability = findAbility(m_world, m_holder, m_serial);
            expired = ability && ability->endLeft <= Fixed{} && ability->endLeft != Fixed::fromInt(-1);
        }
        if (expired)
            finishAbility(m_world, m_holder, m_serial, AbilityEnd::Dispose);
    }

private:
    // 能力只接受暴击、连击评价和曝气三种条件，其他载荷不能借用普通 Buff 的条件。
    bool conditionsMet(const Exec& exec, const AbilityDef& def) const
    {
        for (const auto& pred : def.conditions)
        {
            const bool supported =
                (pred.sourceId == 1 && pred.kind == PredKind::Event &&
                 pred.subKind == static_cast<int32_t>(EventCheck::AbilityCrit)) ||
                (pred.sourceId == 2 && pred.kind == PredKind::Misc &&
                 pred.subKind == static_cast<int32_t>(MiscCheck::ComboEval)) ||
                (pred.sourceId == 3 && pred.kind == PredKind::HasFlag && pred.id == static_cast<int32_t>(BuffFlag::Crazy));
            if (!supported ||
                !evalPredicate(Query{*exec.world, exec.self, exec.serial, exec.reg, exec.fromAbility}, pred))
                return false;
        }
        return true;
    }

    // 按列表顺序逐个抢占。后续遇到更高优先级时，前面已停止的能力不会恢复。
    bool resolvePriority(const AbilityDef& def, Entity target)
    {
        std::vector<uint32_t> siblings;
        {
            const auto* list = m_world.ecs().tryGet<AbilityListComponent>(m_holder);
            if (!list)
                return false;
            for (const auto& ability : list->instances)
            {
                const auto* other = conf::Config::instance().find<AbilityDef>(ability.id);
                if (ability.serial != m_serial && other && other->ruleId == def.ruleId)
                    siblings.push_back(ability.serial);
            }
        }
        for (const uint32_t sibling : siblings)
        {
            int32_t priority = 0;
            {
                const auto* ability = findAbility(m_world, m_holder, sibling);
                const auto* other = ability ? conf::Config::instance().find<AbilityDef>(ability->id) : nullptr;
                if (!ability || !ability->active || !other || other->ruleId != def.ruleId)
                    continue;
                priority = other->priority;
            }
            if (priority > def.priority)
                return false;
            if (priority < def.priority)
                finishAbility(m_world, m_holder, sibling, AbilityEnd::Stop, target);
            if (!findAbility(m_world, m_holder, m_serial))
                return false;
        }
        return true;
    }

    // 先扣冷却再累计周期。达到间隔即触发，回调后只扣一个周期，保留超额时间。
    void advance(Fixed seconds)
    {
        if (m_world.ecs().has<DespawningComponent>(m_holder) || m_world.ecs().has<InactiveComponent>(m_holder) ||
            room::rules::roleUpdatesBlocked(m_world, m_holder))
            return;
        if (const auto* health = m_world.ecs().tryGet<HealthComponent>(m_holder); health && health->dead)
            return;
        Fixed interval;
        int32_t spineInterval = 0;
        bool ready = false;
        {
            auto* ability = findAbility(m_world, m_holder, m_serial);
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
            trigger(TriggerPoint::AbilityTime, BuffContext{});
            auto* ability = findAbility(m_world, m_holder, m_serial);
            if (!ability)
                return;
            // 即使没有监听时间事件，也消耗这次间隔。
            ability->elapsed -= interval;
        }
        recoverAbilityRoots(m_world, m_holder, m_serial);
        advanceLifetime(seconds, spineInterval);
    }

    // 自然播放结束只退出活动状态，持续时间独立扣减，归零后由外层释放实例。
    void advanceLifetime(Fixed seconds, int32_t spineInterval)
    {
        auto* ability = findAbility(m_world, m_holder, m_serial);
        if (!ability)
            return;
        if (ability->active && spineInterval > 0)
        {
            ability->spineElapsed += seconds;
            if (ability->spineElapsed >= Fixed::fromInt(spineInterval))
            {
                ability->active = false;
                ability->spineElapsed = {};
            }
        }
        if (ability->endLeft >= Fixed{})
            ability->endLeft -= seconds;
    }

    World& m_world;     // 当前战斗的随机数和事件队列。
    Entity m_holder;    // 能力持有者，可能与施加者不同。
    uint32_t m_serial;  // 持有者列表内的能力序号。
};
}  // namespace

// 定向事件和普通派发共用同一套触发与抢占规则。
void triggerAbility(World& world, Entity holder, uint32_t serial, TriggerPoint point,
                    const BuffContext& context)
{
    // 普通广播与特效定向事件都没有本次施放的槽位所有权。
    if (point != TriggerPoint::ArtifactButton)
        AbilityRuntime(world, holder, serial).trigger(point, context);
}

// 先确定本轮持有者，再逐人采样序号。前一人的回调可能改变后一人的能力列表。
void tickAbilities(World& world, Fixed seconds)
{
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
            AbilityRuntime(world, entity, serial).tick(seconds);
    }
}
}  // namespace mugen::sim::buff::detail

namespace mugen::sim::buff::rules
{
namespace
{
using namespace conf::battle;

// 能力准入和定向触发都只操作仍在场的持有者。
bool acceptsAbility(const World& world, Entity entity)
{
    return world.ecs().alive(entity) && !world.ecs().has<InactiveComponent>(entity) &&
           !world.ecs().has<DespawningComponent>(entity) && world.ecs().has<AbilityListComponent>(entity);
}

// 序号高两位保存来源槽，零为普通能力。实例与根请求已反射完整序号，普通序号保持原值。
constexpr uint32_t kAbilitySourceShift = 30;
static_assert(kArtifactSlotCount < (1u << (32 - kAbilitySourceShift)));

// 同一持有者按来源槽和配置共同复用实例，零序号表示未找到。
uint32_t firstAbilitySerial(const AbilityListComponent& list, int32_t abilityId, uint32_t artifactIndex)
{
    for (const auto& instance : list.instances)
        if (instance.id == abilityId && (instance.serial >> kAbilitySourceShift) == artifactIndex)
            return instance.serial;
    return 0;
}

// 返回本次准入的实例序号；INIT 可能增删实例，调用方不能依赖列表位置。
uint32_t admitAbilitySerial(World& world, Entity entity, int32_t abilityId, Entity applicator,
                            std::optional<int32_t> boundSkill, uint32_t artifactIndex)
{
    if (!acceptsAbility(world, entity))
        return 0;
    const auto* ability = conf::Config::instance().find<AbilityDef>(abilityId);
    if (!ability)
        return 0;
    if (world.setup().pvp)
    {
        if (ability->pvpSetting == 0)
            return 0;
        if (ability->pvpSetting > 1)
            ability = conf::Config::instance().find<AbilityDef>(ability->pvpSetting);
    }
    if (!ability || ability->status == LowerStatus::Unsupported)
        return 0;

    const AbilityDef def = *ability;
    uint32_t serial = 0;
    bool created = false;
    {
        auto& list = world.ecs().get<AbilityListComponent>(entity);
        if (artifactIndex != 0 || def.subType != -1)
            serial = firstAbilitySerial(list, def.id, artifactIndex);
        if (serial == 0)
        {
            if (list.nextSerial >= (1u << kAbilitySourceShift))
            {
                MG_LOG_E("Ability serial exhausted for holder {}", entity.value);
                MG_ASSERT(false && "Ability serial exhausted");
                return 0;
            }
            AbilityInstance added;
            added.serial     = (artifactIndex << kAbilitySourceShift) | list.nextSerial++;
            added.id         = def.id;
            added.endLeft    = def.endedType == 1 ? def.endedValue : Fixed::fromInt(-1);
            added.applicator = applicator.value != 0 ? applicator : entity;
            serial = added.serial;
            list.instances.push_back(added);
            created = true;
        }
    }
    if (created)
        detail::triggerAbility(world, entity, serial, TriggerPoint::InitAbility);
    // INIT 中的同步回调可以扩容或移除列表；显式绑定只写回原来的序号。
    if (boundSkill && def.bindSkillType == 1)
        if (auto* admitted = detail::findAbility(world, entity, serial))
            admitted->boundSkill = *boundSkill;
    return serial;
}
}  // namespace

// 普通准入由配置决定是否复用，只有新实例收到初始化事件。
void admitAbility(World& world, Entity entity, int32_t abilityId, Entity applicator, std::optional<int32_t> boundSkill)
{
    admitAbilitySerial(world, entity, abilityId, applicator, boundSkill, 0);
}

// 到期时重新核对槽位。按钮能力按需准入，复用同一实例的冷却与根特效历史。
void fireArtifactButton(World& world, Entity holder, int32_t index, int32_t artifactId)
{
    if (!acceptsAbility(world, holder) || world.setup().pvp || world.setup().mode == WorldMode::Town ||
        index < 1 || static_cast<size_t>(index) > kArtifactSlotCount || artifactId <= 0)
        return;
    const auto* slots = world.ecs().tryGet<ArtifactSlotsComponent>(holder);
    if (!slots)
        return;
    const auto& slot = slots->slots[static_cast<size_t>(index - 1)];
    if (slot.armamentId <= 0 || slot.skillId != artifactId || slot.uses <= 0 || slot.delayLeft > Fixed{})
        return;
    const auto* row = artifact::rules::findStarRow(slot.armamentId, slot.occupation, slot.star);
    if (!row || row->skillId != artifactId)
        return;

    BuffContext ctx;
    ctx.applicator    = holder;
    ctx.target        = holder;
    ctx.artifactId    = artifactId;
    ctx.artifactIndex = index;
    for (const int32_t id : artifact::rules::buttonAbilityIds(*row))
    {
        const uint32_t serial = admitAbilitySerial(world, holder, id, holder, std::nullopt, static_cast<uint32_t>(index));
        if (serial != 0 && acceptsAbility(world, holder))
            detail::AbilityRuntime(world, holder, serial).trigger(TriggerPoint::ArtifactButton, ctx);
    }
}

// 只触发指定能力，供特效的正面命中配置选择对应能力事件。
void fireAbility(World& world, Entity entity, int32_t abilityId, TriggerPoint point)
{
    if (!acceptsAbility(world, entity))
        return;
    const uint32_t serial = firstAbilitySerial(world.ecs().get<AbilityListComponent>(entity), abilityId, 0);
    if (serial != 0)
        detail::triggerAbility(world, entity, serial, point);
}

// 普通特效允许空身份，能力根要求创建实例仍存在且持有者未被标记回收。
bool validRootCreator(World& world, AbilityRef creator)
{
    const bool abilityRoot = creator.holder.value != 0 || creator.serial != 0;
    if (abilityRoot && (creator.serial == 0 || !detail::findAbility(world, creator.holder, creator.serial) ||
                        world.ecs().has<DespawningComponent>(creator.holder)))
        return false;
    return true;
}

// 此前均为无回调装配，已验证的创建者仍是原序号；非活动本身不取消交付。
void registerRoot(World& world, AbilityRef creator, Entity entity)
{
    if (creator.holder.value != 0 || creator.serial != 0)
        detail::findAbility(world, creator.holder, creator.serial)->rootEffects.push_back(entity);
}

// 历史保留原有世代身份，查询不清理失效根，也不要求能力活动。
bool continueRootBirth(World& world, Entity entity, AbilityRef creator)
{
    if (!world.ecs().alive(entity) || world.ecs().has<DespawningComponent>(entity))
        return false;
    if (creator.holder.value == 0 && creator.serial == 0)
        return true;
    if (world.ecs().has<DespawningComponent>(creator.holder))
        return false;
    const auto* ability = detail::findAbility(world, creator.holder, creator.serial);
    return ability && std::find(ability->rootEffects.begin(), ability->rootEffects.end(), entity) !=
                          ability->rootEffects.end();
}
}  // namespace mugen::sim::buff::rules
