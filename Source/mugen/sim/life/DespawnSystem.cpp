// [9.3] DespawnSystem
// 读：`DespawningComponent`、`EffectInfoComponent`、`LifetimeComponent`、`TransformLinkComponent`、`IdentityComponent`、`ActionTimelineComponent`、`AbilityListComponent`
// 写：`DespawningComponent`、`AbilityListComponent`（经 buff::detail）；取消尚未交付的能力根
// 消费：`DespawnRequest`
// 产生：`DespawnEvent`、`SpawnRequest`(后继特效)、`DisplacementEvent`(Ended)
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
// 系统 DespawnSystem：9.3 行，见 DESIGN.md §3.2。回收特效并只在允许时派生后继。
void runDespawn(World& world)
{
    auto& ecs = world.ecs();
    size_t expanded = 0;
    size_t processed = 0;
    // 先扩展现有变身组，保留原请求顺序；释放和退出回调追加的回收工作也在本次处理。
    while (processed < ecs.singleton<EventQueue<DespawnRequest>>().items.size())
    {
        while (expanded < ecs.singleton<EventQueue<DespawnRequest>>().items.size())
        {
            const DespawnRequest request = ecs.singleton<EventQueue<DespawnRequest>>().items[expanded++];
            const Entity entity = request.entity;
            if (!ecs.alive(entity) || !ecs.has<TransformLinkComponent>(entity))
                continue;
            const auto members = ecs.get<TransformLinkComponent>(entity).members;
            for (const Entity member : members)
            {
                if (member == entity || !ecs.alive(member) || ecs.has<DespawningComponent>(member))
                    continue;
                life::rules::despawn(world, member, request.reason);
            }
        }
        const DespawnRequest request = ecs.singleton<EventQueue<DespawnRequest>>().items[processed++];
        const Entity entity = request.entity;
        if (!ecs.alive(entity))
            continue;
        if (const auto* info = ecs.tryGet<EffectInfoComponent>(entity))
        {
            const auto* row = conf::Config::instance().find<conf::battle::EffectDef>(info->configId);
            const bool blocked = ecs.has<DisplacementComponent>(entity) && ecs.get<DisplacementComponent>(entity).wall &&
                                 ecs.get<DisplacementComponent>(entity).wallPolicy ==
                                     static_cast<int32_t>(conf::battle::ClipWallPolicy::EndClip);
            // 只有仍允许后继（autoRelease=3 或片段正常结束）且未撞墙结束时派生。
            if (info->next && !blocked && row && row->nextEffectId > 0 && ecs.alive(info->owner))
                effect::rules::spawnChild(world, entity, row->nextEffectId);
        }
        std::vector<uint32_t> abilitySerials;
        if (const auto* list = ecs.tryGet<AbilityListComponent>(entity))
        {
            for (const auto& ability : list->instances)
                abilitySerials.push_back(ability.serial);
        }
        for (const uint32_t serial : abilitySerials)
            buff::detail::finishAbility(world, entity, serial, buff::detail::AbilityEnd::Dispose);
        if (ecs.has<BuffListComponent>(entity))
        {
            std::vector<int32_t> ids;
            for (const auto& inst : ecs.get<BuffListComponent>(entity).instances)
                if (!inst.removing)
                    ids.push_back(inst.id);
            for (const int32_t id : ids)
                buff::rules::remove(world, entity, id);
        }
        if (ecs.has<DisplacementComponent>(entity))
            displacement::rules::reset(world, entity);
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
        ecs.destroy(entity);
    }
}
}  // namespace mugen::sim
