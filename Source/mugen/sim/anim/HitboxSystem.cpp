// [6.2] HitboxSystem
// 读：动作状态与资源、实体变换、碰撞半径与纵深、出生时点、激活与暂停状态、房间阻断、当前帧
// 写：`HitboxesComponent`（攻击框、受击框、采样帧）
// 消费：—
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/anim/HitboxRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/avatar/MotionPlayer.h"

namespace mugen::sim
{

// 采框独立于动作推进。暂停、房间阻断或出生过晚时保留旧框及采样帧。
void runHitbox(World& world)
{
    world.ecs().each<MotionStateComponent, HitboxesComponent, TransformComponent>(
        [&](Entity entity, const MotionStateComponent& motion, HitboxesComponent& hitboxes, const TransformComponent& transform) {
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            if (room::rules::roleUpdatesBlocked(world, entity))
                return;
            const auto& identity = world.ecs().get<IdentityComponent>(entity);
            if (identity.born.frame == world.frame() && identity.born.stage > SpawnStage::RoleTimeline)
                return;
            if (const PauseComponent* pause = world.ecs().tryGet<PauseComponent>(entity))
                if (pause->paused)
                    return;
            // 停播动作仍可按当前时间采框，碰撞阶段另行排除本帧出生的实体。
            hitboxes.attack.clear();
            hitboxes.damage.clear();
            hitboxes.sampledFrame = world.frame();
            MotionPlayer player;
            if (!motion.motionFile.empty() && !motion.motionName.empty() && player.bind(motion.motionFile) &&
                player.play(motion.motionName, motion.entryId, motion.loop))
            {
                player.seek(static_cast<int32_t>(motion.timeMs.toInt()));
                std::vector<const DamageBox*> attack, damage;
                player.boxesAt(attack, damage);
                for (const auto* box : attack)
                    hitboxes.attack.push_back(placeCombatBox(*box, transform, hitboxes.depth));
                for (const auto* box : damage)
                    hitboxes.damage.push_back(placeCombatBox(*box, transform, hitboxes.depth));
            }
            // 传送门、物品和障碍未采到受击框时，以正半径补框，已有攻击框不受影响。
            if (hitboxes.damage.empty() && hitboxes.radius > Fixed{} &&
                (identity.kind == SpawnKind::Portal || identity.kind == SpawnKind::Goods ||
                 identity.kind == SpawnKind::Obstacle))
            {
                const Fixed radius = hitboxes.radius;
                const Fixed span   = radius * Fixed::fromInt(2);
                hitboxes.damage.push_back(
                    WorldBox{{transform.position.x - radius, transform.position.z - radius, transform.position.y},
                             {span, span, span}});
            }
        });
}
}  // namespace mugen::sim
