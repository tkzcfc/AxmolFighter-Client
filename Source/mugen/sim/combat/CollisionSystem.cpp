// [7.1] CollisionSystem
// 读：帧号、`IdentityComponent`、`HitboxesComponent`、`EffectInfoComponent`、特效与命中配置、`InactiveComponent`、`DespawningComponent`、`ContactMemoryComponent`
// 写：`ContactMemoryComponent`
// 消费：—
// 产生：`ContactEvent`
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/anim/HitboxRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace mugen::sim
{
namespace
{
// 双方阵营掩码是否互相允许碰撞。
bool inHostileMasks(const IdentityComponent& first, const IdentityComponent& second)
{
    return hasAny(first.hostileMask, second.camp) && hasAny(second.hostileMask, first.camp);
}
// 攻击框 × 受击框的首个三维接触点（x 横向、y 高度、z 纵深）。
bool isContacting(const HitboxesComponent& first, const HitboxesComponent& second, FixedVec3& point)
{
    for (const auto& attack : first.attack)
        for (const auto& damage : second.damage)
            if (worldBoxesOverlap(attack, damage, &point))
                return true;
    return false;
}

// 一组盒的 X 轴包围区间，初筛时允许盒间空隙也成为候选。
struct XSpan
{
    // 是否已纳入任意盒。
    bool any = false;
    // 左端（含）。
    Fixed minX;
    // 右端（不含）。
    Fixed maxX;
};

// 宽度为负时交换端点，保证左右边界有序。
void includeBoxX(XSpan& span, const WorldBox& box)
{
    Fixed lo = box.pos.x;
    Fixed hi = box.pos.x + box.size.x;
    if (hi < lo)
    {
        const Fixed tmp = lo;
        lo              = hi;
        hi              = tmp;
    }
    if (!span.any)
    {
        span.any  = true;
        span.minX = lo;
        span.maxX = hi;
        return;
    }
    if (lo < span.minX)
        span.minX = lo;
    if (hi > span.maxX)
        span.maxX = hi;
}

// 攻击框和受击框分别计算包围区间。
void includeBoxesX(XSpan& span, const std::vector<WorldBox>& boxes)
{
    for (const WorldBox& box : boxes)
        includeBoxX(span, box);
}

// 按槽位查询创建顺序时还需核对世代，避免旧接触指向复用槽位的新实体。
struct RankSlot
{
    // 该槽当前活实体的代数。
    uint32_t generation = 0;
    // 实体在身份组件遍历中的序号。
    size_t rank = 0;
    // 该索引当前是否挂着 Identity 实体。
    bool occupied = false;
};

// 扫描线事件：同一 x 上先 End 后 Start，保证半开区间不误判相接。
enum class SweepKind : uint8_t
{
    // 区间右端离开扫描线。
    End = 0,
    // 区间左端进入扫描线。
    Start = 1
};

// 攻击或受击 X 区间的端点。
struct SweepEvent
{
    // 端点横坐标。
    Fixed x;
    // 进入或离开扫描线。
    SweepKind kind = SweepKind::End;
    // true 为攻击区间，false 为受击区间。
    bool attack = false;
    // 碰撞体在 colliders 中的下标。
    size_t index = 0;
};

// 同类端点重合时先处理受击框，再按碰撞体下标打破平局。
bool operator<(const SweepEvent& left, const SweepEvent& right)
{
    if (left.x != right.x)
        return left.x < right.x;
    if (left.kind != right.kind)
        return left.kind < right.kind;
    if (left.attack != right.attack)
        return left.attack < right.attack;
    return left.index < right.index;
}

// 从活跃下标表移除 index（顺序不保留，候选对之后会再排）。
void deactivate(std::vector<size_t>& active, size_t index)
{
    const auto it = std::find(active.begin(), active.end(), index);
    if (it == active.end())
        return;
    *it = active.back();
    active.pop_back();
}

// 记一条有向候选：攻击体 i 的攻击框 × 受击体 j 的受击框。
void addCandidate(std::vector<std::vector<size_t>>& candidates, size_t attacker, size_t target)
{
    if (attacker == target)
        return;
    candidates[attacker].push_back(target);
}

// X 轴扫描只筛选候选对。按碰撞体下标排序去重，恢复目标创建顺序。
std::vector<std::vector<size_t>> queryXPairs(const std::vector<XSpan>& attacks, const std::vector<XSpan>& damages)
{
    const size_t count = attacks.size();
    std::vector<std::vector<size_t>> candidates(count);
    std::vector<SweepEvent> events;
    events.reserve(count * 4);
    for (size_t index = 0; index < count; ++index)
    {
        const XSpan& attack = attacks[index];
        if (attack.any && attack.minX < attack.maxX)
        {
            events.push_back({attack.minX, SweepKind::Start, true, index});
            events.push_back({attack.maxX, SweepKind::End, true, index});
        }
        const XSpan& damage = damages[index];
        if (damage.any && damage.minX < damage.maxX)
        {
            events.push_back({damage.minX, SweepKind::Start, false, index});
            events.push_back({damage.maxX, SweepKind::End, false, index});
        }
    }
    std::sort(events.begin(), events.end());
    std::vector<size_t> activeAttack;
    std::vector<size_t> activeDamage;
    for (const SweepEvent& event : events)
    {
        if (event.kind == SweepKind::Start)
        {
            if (event.attack)
            {
                for (const size_t target : activeDamage)
                    addCandidate(candidates, event.index, target);
                activeAttack.push_back(event.index);
            }
            else
            {
                for (const size_t attacker : activeAttack)
                    addCandidate(candidates, attacker, event.index);
                activeDamage.push_back(event.index);
            }
            continue;
        }
        if (event.attack)
            deactivate(activeAttack, event.index);
        else
            deactivate(activeDamage, event.index);
    }
    for (std::vector<size_t>& list : candidates)
    {
        std::sort(list.begin(), list.end());
        list.erase(std::unique(list.begin(), list.end()), list.end());
    }
    return candidates;
}

// 传送门可作为接触目标。特效只有配置了有效命中行才参与碰撞。
std::vector<Entity> collectColliders(World& world)
{
    std::vector<Entity> colliders;
    world.ecs().each<IdentityComponent, HitboxesComponent>([&](Entity entity, const IdentityComponent& identity, const HitboxesComponent&) {
        if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
            return;
        if (identity.kind == SpawnKind::Effect)
        {
            const auto* effectInfo = world.ecs().tryGet<EffectInfoComponent>(entity);
            if (!effectInfo)
                return;
            const auto* effectRow = conf::Config::instance().find<conf::battle::EffectDef>(effectInfo->configId);
            if (!effectRow || !conf::Config::instance().find<conf::battle::HitDef>(effectRow->hitId))
                return;
        }
        colliders.push_back(entity);
    });
    return colliders;
}

// 特效和角色使用同一批碰撞体下标，区分攻击方向。
std::vector<std::vector<size_t>> collectCandidates(const World& world, const std::vector<Entity>& colliders)
{
    std::vector<XSpan> attacks(colliders.size());
    std::vector<XSpan> damages(colliders.size());
    for (size_t index = 0; index < colliders.size(); ++index)
    {
        const auto& boxes = world.ecs().get<HitboxesComponent>(colliders[index]);
        includeBoxesX(attacks[index], boxes.attack);
        includeBoxesX(damages[index], boxes.damage);
    }
    return queryXPairs(attacks, damages);
}

// 结束接触时已没有交点，点坐标留空。
void emitContact(World& world, Entity source, Entity target, ContactPhase phase, FixedVec3 point = {})
{
    ContactEvent event;
    event.a     = source;
    event.b     = target;
    event.phase = phase;
    event.point = point;
    world.ecs().singleton<EventQueue<ContactEvent>>().push(event);
}

// 每个攻击体先报告本帧接触，再按上次记录补发 End。候选为空也要清理旧接触。
void updateContacts(World& world, uint64_t frame, Entity collider, const std::vector<Entity>& colliders,
                    const std::vector<size_t>& candidates)
{
    auto& ecs = world.ecs();
    const auto& sourceIdent = ecs.get<IdentityComponent>(collider);
    if (sourceIdent.kind == SpawnKind::Portal)
        return;
    const auto& source = ecs.get<HitboxesComponent>(collider);
    if (!ecs.has<ContactMemoryComponent>(collider))
        ecs.add(collider, ContactMemoryComponent{});
    auto& memory = ecs.get<ContactMemoryComponent>(collider);
    std::vector<Entity> active;
    for (const size_t otherIndex : candidates)
    {
        const Entity other = colliders[otherIndex];
        const auto& target      = ecs.get<HitboxesComponent>(other);
        const auto& targetIdent = ecs.get<IdentityComponent>(other);
        // 出生帧即使已采到碰撞框，双方也不能建立接触。
        if (sourceIdent.born.frame == frame || targetIdent.born.frame == frame)
            continue;
        if (!inHostileMasks(sourceIdent, targetIdent))
            continue;
        FixedVec3 point;
        if (!isContacting(source, target, point))
            continue;
        active.push_back(other);
        const bool began = std::find(memory.contacts.begin(), memory.contacts.end(), other) == memory.contacts.end();
        emitContact(world, collider, other, began ? ContactPhase::Began : ContactPhase::Continue, point);
    }
    for (const Entity old : memory.contacts)
    {
        if (std::find(active.begin(), active.end(), old) != active.end())
            continue;
        emitContact(world, collider, old, ContactPhase::End);
    }
    memory.contacts = std::move(active);
}

// 先按攻击体再按目标创建顺序稳定排序。失效句柄排在所有当前实体之后。
void sortContacts(World& world)
{
    std::vector<RankSlot> rankByIndex;
    size_t createdCount = 0;
    uint32_t maxIndex   = 0;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent&) {
        if (entity.index() > maxIndex)
            maxIndex = entity.index();
        ++createdCount;
    });
    rankByIndex.resize(static_cast<size_t>(maxIndex) + 1);
    size_t walkRank = 0;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent&) {
        RankSlot& slot  = rankByIndex[entity.index()];
        slot.generation = entity.generation();
        slot.rank       = walkRank++;
        slot.occupied   = true;
    });
    auto rankOf = [&](Entity entity) {
        const uint32_t index = entity.index();
        if (index >= rankByIndex.size())
            return createdCount;
        const RankSlot& slot = rankByIndex[index];
        if (!slot.occupied || slot.generation != entity.generation())
            return createdCount;
        return slot.rank;
    };
    auto& queue = world.ecs().singleton<EventQueue<ContactEvent>>().items;
    std::stable_sort(queue.begin(), queue.end(), [&](const ContactEvent& a, const ContactEvent& b) {
        const size_t attacker = rankOf(a.a);
        const size_t other    = rankOf(b.a);
        if (attacker != other)
            return attacker < other;
        return rankOf(a.b) < rankOf(b.b);
    });
}
}  // namespace

// 只对候选对做三轴相交检测，所有攻击体更新完记忆后再统一排序。
void runCollision(World& world)
{
    const uint64_t frame = world.frame();
    const auto colliders = collectColliders(world);
    const auto candidates = collectCandidates(world, colliders);
    for (size_t index = 0; index < colliders.size(); ++index)
        updateContacts(world, frame, colliders[index], colliders, candidates[index]);
    sortContacts(world);
}
}  // namespace mugen::sim
