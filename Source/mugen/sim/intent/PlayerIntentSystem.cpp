// [3.2] PlayerIntentSystem
// 读：`PlayerControlComponent`、`PlayerInputStateComponent`(direction)、`StatusFlagsComponent`(canControl)、`PauseComponent`、`RoleStateComponent`
// 写：`IntentComponent`；未暂停时排空 `PlayerControlComponent.pending`
// 消费：`PlayerControlComponent.pending`
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"

namespace mugen::sim
{
namespace
{
// 把一个方向写成移动意图：Neutral 为停止，其余为跑动。
void applyDirection(MoveIntent& move, InputDirection direction)
{
    const DirectionAim aim = aimOf(direction);
    move.mode              = direction == InputDirection::Neutral ? MoveMode::Stop : MoveMode::Run;
    move.quadrant          = aim.quadrant;
    move.angle             = aim.angle;
}
}  // namespace

// 系统 PlayerIntentSystem：3.2 行，见 DESIGN.md §3.2。
void runPlayerIntent(World& world)
{
    const bool paused = world.ecs().singleton<RoomState>().paused;
    world.ecs().each<PlayerControlComponent, PlayerInputStateComponent, IntentComponent, StatusFlagsComponent, PauseComponent,
                     RoleStateComponent>(
        [&](Entity, PlayerControlComponent& control, const PlayerInputStateComponent& input, IntentComponent& intent,
            const StatusFlagsComponent& flags, const PauseComponent& pause, const RoleStateComponent& state) {
            intent.buttons.clear();
            // 暂停期间请求保留（R9）。无法控制时只保留松开边沿，使蓄力技能仍可结束。
            if (paused || pause.paused)
                return;
            if (!flags.canControl())
            {
                for (const auto& request : control.pending)
                    if (request.key != InputKey::None && request.edge == KeyEdge::Released)
                        intent.buttons.push_back({request.key, request.edge, request.historySerial});
                control.pending.clear();
                return;
            }
            bool hasMove = false;
            for (const auto& request : control.pending)
            {
                if (request.key == InputKey::None)
                {
                    applyDirection(intent.move, request.direction);
                    hasMove = true;
                    continue;
                }
                intent.buttons.push_back({request.key, request.edge, request.historySerial});
            }
            // 移动是电平语义：可控制且不在施法中时，移动意图每帧等于当前按住的方向，硬直结束后仍按着方向键会继续跑动。
            // Attack 中只在方向变化时改写，否则只清掉移动模式、保留象限：施法结束不会被拉回 Run，片段 FreeMove 仍能读到粘滞摇杆。
            if (state.state != RoleStateId::Attack)
                applyDirection(intent.move, input.direction);
            else if (!hasMove)
                intent.move.mode = MoveMode::None;
            control.pending.clear();
        });
}
}  // namespace mugen::sim
