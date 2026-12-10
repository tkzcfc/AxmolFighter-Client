// [7.1] CollisionSystem
// 读：`HitboxesComponent`、`IdentityComponent`(阵营)、`ContactMemoryComponent`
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

// 一组盒的 X 轴并集（半开），用于广阶筛。
struct XSpan
{
    // 是否已纳入任意盒。
    bool any = false;
    // 并集左端。
    Fixed minX;
    // 并集右端（不含）。
    Fixed maxX;
};

// 把一个世界盒的 X 区间并进 span。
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

// 并入一组盒的 X 并集。
void includeBoxesX(XSpan& span, const std::vector<WorldBox>& boxes)
{
    for (const WorldBox& box : boxes)
        includeBoxX(span, box);
}

// 创建序位阶：按实体索引存代数与行走下标，避免回收槽串号。
struct RankSlot
{
    // 该槽当前活实体的代数。
    uint32_t generation = 0;
    // Identity 行走下标；与旧 std::find 结果一致。
    size_t rank = 0;
    // 该索引当前是否挂着 Identity 实体。
    bool occupied = false;
};

// 扫描线事件：同一 x 上先 End 后 Start，保证半开区间不误判相接。
enum class SweepKind : uint8_t
{
    // 区间右端离开扫描线。
    End = 0,
    // 区间左端踩上扫描线。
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

// 先按 x，同 x 上 End 先于 Start，再按攻击/受击与下标，保证广阶确定。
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

// 按 X 轴排序扫描，收集攻击并集与受击并集互相重叠的有向对。
// 返回的每个攻击体候选表按 colliders 下标升序，与旧嵌套循环的内层走访顺序一致。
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
}  // namespace

// 系统 CollisionSystem：7.1 行，见 DESIGN.md §3.2。
void runCollision(World& world)
{
    const uint64_t frame = world.frame();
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

    std::vector<XSpan> attacks(colliders.size());
    std::vector<XSpan> damages(colliders.size());
    for (size_t index = 0; index < colliders.size(); ++index)
    {
        const auto& boxes = world.ecs().get<HitboxesComponent>(colliders[index]);
        includeBoxesX(attacks[index], boxes.attack);
        includeBoxesX(damages[index], boxes.damage);
    }
    const std::vector<std::vector<size_t>> candidates = queryXPairs(attacks, damages);

    for (size_t index = 0; index < colliders.size(); ++index)
    {
        const Entity collider = colliders[index];
        const auto& sourceIdent = world.ecs().get<IdentityComponent>(collider);
        if (sourceIdent.kind == SpawnKind::Portal)
            continue;
        const auto& source = world.ecs().get<HitboxesComponent>(collider);
        if (!world.ecs().has<ContactMemoryComponent>(collider))
            world.ecs().add(collider, ContactMemoryComponent{});
        auto& memory = world.ecs().get<ContactMemoryComponent>(collider);
        std::vector<Entity> active;
        for (const size_t otherIndex : candidates[index])
        {
            const Entity other = colliders[otherIndex];
            const auto& target      = world.ecs().get<HitboxesComponent>(other);
            const auto& targetIdent = world.ecs().get<IdentityComponent>(other);
            // 出生帧内实体不参与碰撞（R3）。
            if (sourceIdent.born.frame == frame || targetIdent.born.frame == frame)
                continue;
            if (!inHostileMasks(sourceIdent, targetIdent))
                continue;
            FixedVec3 point;
            if (!isContacting(source, target, point))
                continue;
            active.push_back(other);
            const bool began = std::find(memory.contacts.begin(), memory.contacts.end(), other) ==
                               memory.contacts.end();
            ContactEvent event;
            event.a     = collider;
            event.b     = other;
            event.phase = began ? ContactPhase::Began : ContactPhase::Continue;
            event.point = point;
            world.ecs().singleton<EventQueue<ContactEvent>>().push(event);
        }
        for (const Entity old : memory.contacts)
        {
            if (std::find(active.begin(), active.end(), old) != active.end())
                continue;
            ContactEvent event;
            event.a     = collider;
            event.b     = old;
            event.phase = ContactPhase::End;
            world.ecs().singleton<EventQueue<ContactEvent>>().push(event);
        }
        memory.contacts = std::move(active);
    }
    // R5：接触按（攻击实体创建序，目标创建序）排序，与 CombatSystem 微管线一致。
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
}  // namespace mugen::sim
