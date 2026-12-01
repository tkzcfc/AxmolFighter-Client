// [3.2] PlayerIntentSystem
// 读：`PlayerControlComponent`、`StatusFlagsComponent`(canControl)、`PauseComponent`、`RoleStateComponent`
// 写：`IntentComponent`；未暂停时排空 `PlayerControlComponent.pending`
// 消费：`PlayerControlComponent.pending`
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"

namespace mugen::sim
{
namespace
{
// PVP 中禁用的装配栏键（原奥义位 6/7/8），避免与普通攻击共用同一条施放路径。
constexpr InputKeyMask kPvpForbiddenKeys = InputKey::Hotbar6 | InputKey::Hotbar7 | InputKey::Hotbar8;
}  // namespace

// 系统 PlayerIntentSystem：3.2 行，见 DESIGN.md §3.2。
void runPlayerIntent(World& world)
{
    const bool paused = world.ecs().singleton<RoomState>().paused;
    world.ecs().each<PlayerControlComponent, IntentComponent, StatusFlagsComponent, PauseComponent, RoleStateComponent>(
        [&](Entity, PlayerControlComponent& control, IntentComponent& intent, const StatusFlagsComponent& flags, const PauseComponent& pause,
            const RoleStateComponent& state) {
            // 暂停期间请求保留（R9）。无法控制时请求直接丢弃，不留到解除后。
            if (paused || pause.paused)
                return;
            if (!flags.canControl())
            {
                control.pending.clear();
                return;
            }
            intent.buttons.clear();
            bool hasMove = false;
            for (const auto& request : control.pending)
            {
                if (request.key == InputKey::None)
                {
                    const DirectionAim aim = aimOf(request.direction);
                    intent.move.mode       = request.direction == InputDirection::Neutral ? MoveMode::Stop : MoveMode::Run;
                    intent.move.quadrant   = aim.quadrant;
                    intent.move.angle      = aim.angle;
                    hasMove                = true;
                    continue;
                }
                if (world.setup().pvp && hasAny(kPvpForbiddenKeys, request.key))
                    continue;
                intent.buttons.push_back({request.key});
            }
            // Attack 中只清掉移动模式，保留象限：施法结束不会被拉回 Run，片段 FreeMove 仍能读到粘滞摇杆。
            if (!hasMove && state.state == RoleStateId::Attack)
                intent.move.mode = MoveMode::None;
            control.pending.clear();
        });
}
}  // namespace mugen::sim
