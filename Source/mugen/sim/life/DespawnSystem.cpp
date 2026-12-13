// [9.3] DespawnSystem
// 读：回收标记、变身组、特效来源、位移、能力与 Buff 列表、身份和时间轴
// 写：回收标记、能力与 Buff 列表、位移、待销毁实体，能力退出可取消待出生的根
// 消费：`DespawnRequest`（处理后保留到帧末）
// 产生：`DespawnRequest`（同组及回调追加）、`SpawnRequest`（后继特效）、`DisplacementEvent`、`DespawnEvent`
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffInternal.h"
#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/motion/DisplacementRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/ClipDef.h"
#include <vector>

namespace mugen::sim
{
namespace
{
// 一批回收请求有两条进度，变身组须在处理下一项之前全部展开。
class DespawnBatch
{
public:
    // 两个游标只对本次调度有效。
    explicit DespawnBatch(World& world) : m_world(world) {}

    // 退出回调会追加请求，按值取当前项，下一轮再展开新增的组。
    void run()
    {
        while (m_processed < requests().size())
        {
            while (m_expanded < requests().size())
                expandGroup(requests()[m_expanded++]);
            process(requests()[m_processed++]);
        }
    }

private:
    const std::vector<DespawnRequest>& requests() const
    {
        return m_world.ecs().singleton<EventQueue<DespawnRequest>>().items;
    }

    // 其余形态沿用触发回收的原因，已标记的成员不重复入队。
    void expandGroup(DespawnRequest request)
    {
        auto& ecs = m_world.ecs();
        const Entity entity = request.entity;
        if (!ecs.alive(entity) || !ecs.has<TransformLinkComponent>(entity))
            return;
        const auto members = ecs.get<TransformLinkComponent>(entity).members;
        for (const Entity member : members)
        {
            if (member == entity || !ecs.alive(member) || ecs.has<DespawningComponent>(member))
                continue;
            life::rules::despawn(m_world, member, request.reason);
        }
    }

    // 退出回调前决定后继，回调和位移重置后才采集回收事件。
    void process(DespawnRequest request)
    {
        auto& ecs = m_world.ecs();
        const Entity entity = request.entity;
        if (!ecs.alive(entity))
            return;
        spawnSuccessor(entity);
        disposeAbilities(entity);
        removeBuffs(entity);
        if (ecs.has<DisplacementComponent>(entity))
            displacement::rules::reset(m_world, entity);
        emitDespawn(request);
        ecs.destroy(entity);
    }

    // 撞墙结束片段时禁止派生，其他路径还需允许后继且主人仍存活。
    void spawnSuccessor(Entity entity)
    {
        auto& ecs = m_world.ecs();
        const auto* info = ecs.tryGet<EffectInfoComponent>(entity);
        if (!info)
            return;
        const auto* row = conf::Config::instance().find<conf::battle::EffectDef>(info->configId);
        const bool blocked = ecs.has<DisplacementComponent>(entity) && ecs.get<DisplacementComponent>(entity).wall &&
                             ecs.get<DisplacementComponent>(entity).wallPolicy ==
                                 static_cast<int32_t>(conf::battle::ClipWallPolicy::EndClip);
        if (info->next && !blocked && row && row->nextEffectId > 0 && ecs.alive(info->owner))
            effect::rules::spawnChild(m_world, entity, row->nextEffectId);
    }

    // 只退出此刻已有的能力。回调可能改变列表，逐个按实例序号定位。
    void disposeAbilities(Entity entity)
    {
        std::vector<uint32_t> abilitySerials;
        if (const auto* list = m_world.ecs().tryGet<AbilityListComponent>(entity))
        {
            for (const auto& ability : list->instances)
                abilitySerials.push_back(ability.serial);
        }
        for (const uint32_t serial : abilitySerials)
            buff::detail::finishAbility(m_world, entity, serial, buff::detail::AbilityEnd::Dispose);
    }

    // 能力退出后再收集 Buff 配置 ID，保留列表顺序和重复项。
    void removeBuffs(Entity entity)
    {
        auto& ecs = m_world.ecs();
        if (!ecs.has<BuffListComponent>(entity))
            return;
        std::vector<int32_t> ids;
        for (const auto& inst : ecs.get<BuffListComponent>(entity).instances)
            if (!inst.removing)
                ids.push_back(inst.id);
        for (const int32_t id : ids)
            buff::rules::remove(m_world, entity, id);
    }

    // 销毁后无法再查询实体，事件保留最后的身份和片段。
    void emitDespawn(const DespawnRequest& request)
    {
        auto& ecs = m_world.ecs();
        const Entity entity = request.entity;
        DespawnEvent event;
        event.entity = entity;
        event.reason = request.reason;
        if (const auto* identity = ecs.tryGet<IdentityComponent>(entity))
        {
            event.kind     = identity->kind;
            event.configId = identity->configId;
        }
        if (const auto* timeline = ecs.tryGet<ActionTimelineComponent>(entity))
            event.clipId = timeline->clipId;
        ecs.singleton<EventQueue<DespawnEvent>>().push(event);
    }

    World& m_world;          // 本批请求所在的世界。
    size_t m_expanded = 0;   // 下一条待展开变身组的请求。
    size_t m_processed = 0;  // 下一条待执行回收的请求。
};
}  // namespace

// 本阶段仅标记销毁，实体槽位留到 flushDestroyed 时回收。
void runDespawn(World& world)
{
    DespawnBatch(world).run();
}
}  // namespace mugen::sim
