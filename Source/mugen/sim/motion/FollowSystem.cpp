// [5.2] FollowSystem
// 读：跟随模式、目标变换与存活状态、特效配置、地图范围、出生时点、暂停与激活状态
// 写：`TransformComponent`
// 消费：—
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/effect/EffectRules.h"

namespace mugen::sim
{
// 目标完成位移修正后再放置跟随特效，模式 2 额外将高度归零。
void runFollow(World& world)
{
    const uint64_t frame = world.frame();
    world.ecs().each<FollowComponent, TransformComponent, EffectInfoComponent>(
        [&](Entity entity, const FollowComponent& follow, TransformComponent&, const EffectInfoComponent&) {
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            if (const PauseComponent* pause = world.ecs().tryGet<PauseComponent>(entity))
                if (pause->paused)
                    return;
            const auto& identity = world.ecs().get<IdentityComponent>(entity);
            if (identity.born.frame == frame && identity.born.stage > SpawnStage::RoleTimeline)
                return;
            if (follow.mode != 1 && follow.mode != 2)
                return;
            if (!world.ecs().alive(follow.target) || world.ecs().has<DespawningComponent>(follow.target) ||
                !world.ecs().has<TransformComponent>(follow.target))
                return;
            effect::rules::placeFrom(world, entity, follow.target, follow.mode == 2);
        });
}
}  // namespace mugen::sim
