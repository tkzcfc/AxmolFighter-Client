#include "mugen/sim/room/ParticipantRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/life/EntityFactory.h"
#include <algorithm>

namespace mugen::sim::room::rules
{
// 先标记整条归属链，再交给既有生命周期阶段统一退出能力、Buff 和实体。
void removeParticipant(World& world, uint32_t slot)
{
    if (world.setup().mode != WorldMode::Battle || world.setup().pvp)
        return;
    auto& ecs = world.ecs();
    auto& slots = ecs.singleton<PlayerSlots>().entities;
    const auto found = slots.find(slot);
    if (found == slots.end())
        return;
    std::vector<Entity> removed{found->second};
    slots.erase(found);
    for (size_t index = 0; index < removed.size(); ++index)
    {
        const Entity owner = removed[index];
        if (const auto* link = ecs.tryGet<TransformLinkComponent>(owner))
            for (const Entity member : link->members)
                if (ecs.alive(member) && std::find(removed.begin(), removed.end(), member) == removed.end())
                    removed.push_back(member);
        ecs.each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
            if ((identity.owner == owner || identity.rootOwner == owner ||
                 (identity.playerSlot && *identity.playerSlot == slot)) &&
                std::find(removed.begin(), removed.end(), entity) == removed.end())
                removed.push_back(entity);
        });
    }
    for (const Entity entity : removed)
    {
        // 主动退场没有技能后继，避免生命周期清理时重新生成所属攻击。
        if (auto* effect = ecs.tryGet<EffectInfoComponent>(entity))
            effect->next = false;
        life::rules::despawn(world, entity, DespawnReason::OwnerGone);
    }
    auto& room = ecs.singleton<RoomState>();
    if (slots.empty())
        room.reviving = false;
    // 仅实际离场才重查既有死亡事实；重复或无效命令不会触发新的胜负变化。
    for (const auto& [remainingSlot, entity] : slots)
    {
        (void)remainingSlot;
        const auto& state = ecs.get<RoleStateComponent>(entity);
        if (state.deathCompleted &&
            std::find(room.roleDeaths.begin(), room.roleDeaths.end(), entity) == room.roleDeaths.end())
            room.roleDeaths.push_back(entity);
    }
}
}
