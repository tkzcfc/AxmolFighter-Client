// [4.5] LocomotionSystem
// 读：房间阻塞、世界模式、角色身份和配置、当前与前一状态、顿帧、移动意图、目标位置
// 写：DisplacementComponent 的控制速度、TransformComponent 的朝向与方向向量
// 消费：—
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/math/FixedMath.h"

namespace mugen::sim
{
// 按走跑意图驱动本地角色，城镇远端木偶由同步数据控制。
void runLocomotion(World& world)
{
    world.ecs().each<RoleStateComponent, IntentComponent, TransformComponent, DisplacementComponent, IdentityComponent>(
        [&](Entity entity, const RoleStateComponent& state, const IntentComponent& intent, TransformComponent& transform,
            DisplacementComponent& displacement, const IdentityComponent& identity) {
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            if (room::rules::roleUpdatesBlocked(world, entity))
                return;
            if (world.setup().mode == WorldMode::Town && !identity.playerSlot.has_value())
                return;
            if (const PauseComponent* pause = world.ecs().tryGet<PauseComponent>(entity))
                if (pause->paused)
                    return;
            // 状态转换帧保留进入动作设定的速度。
            if (state.state != state.prev)
                return;
            if (state.state == RoleStateId::Idle)
            {
                // 待机保留下落速度，重力仍可将角色带回地面。
                displacement.velocity.x = {};
                displacement.velocity.z = {};
                return;
            }
            if (!role::isMoveState(state.state))
                return;
            const auto& move = intent.move;
            if (move.quadrant == ControlQuadrant::None)
            {
                displacement.velocity.x = {};
                displacement.velocity.z = {};
                return;
            }
            const Fixed angle = Fixed::ratio(move.angle, 1000);
            // 先取移动方向再更新朝向，允许 AI 面朝目标后退。
            const Fixed moveSignX =
                hasHorizontal(move.angle) ? Fixed::fromInt(vectorX(move.quadrant)) : transform.vectorX;
            const Fixed moveSignZ =
                hasVertical(move.angle) ? Fixed::fromInt(vectorZ(move.quadrant)) : transform.vectorZ;
            const bool aiFacingTarget =
                !identity.playerSlot.has_value() && identity.roleType != EntityRoleType::kHero && intent.target.value != 0 &&
                intent.target != entity && world.ecs().tryGet<TransformComponent>(intent.target) != nullptr;
            if ((move.mode == MoveMode::Walk || move.mode == MoveMode::Run) && aiFacingTarget)
            {
                const auto& targetPos = world.ecs().get<TransformComponent>(intent.target).position;
                const Fixed dx        = targetPos.x - transform.position.x;
                const Fixed dz        = targetPos.z - transform.position.z;
                if (dx != Fixed{})
                {
                    transform.towardX = dx > Fixed{} ? 1 : -1;
                    transform.vectorX = Fixed::fromInt(transform.towardX);
                }
                if (dz != Fixed{})
                    transform.vectorZ = dz > Fixed{} ? Fixed::fromInt(1) : Fixed::fromInt(-1);
            }
            else
            {
                if (hasHorizontal(move.angle))
                {
                    transform.towardX = vectorX(move.quadrant);
                    transform.vectorX = Fixed::fromInt(transform.towardX);
                }
                if (hasVertical(move.angle))
                    transform.vectorZ = Fixed::fromInt(vectorZ(move.quadrant));
            }
            const auto* row = conf::Config::instance().find<conf::battle::RoleDef>(identity.configId);
            if (row)
            {
                const Fixed rate  = state.state == RoleStateId::Run ? conf::kRunRate : conf::kWalkRate;
                const Fixed speed = row->velocity * rate;
                // 位移积分时才应用移速倍率。
                displacement.velocity.x = FixedMath::cosDeg(angle) * speed * moveSignX;
                displacement.velocity.z = FixedMath::sinDeg(angle) * speed * moveSignZ;
                displacement.velocity.y = {};
            }
        });
}
}  // namespace mugen::sim
