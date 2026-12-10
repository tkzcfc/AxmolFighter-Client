// [3.2] PlayerIntentSystem
// 读：`PlayerControlComponent`、`PlayerInputStateComponent`(direction)、`StatusFlagsComponent`(canControl)、`PauseComponent`、`RoleStateComponent`、房间 Boss 警告
// 写：`IntentComponent`、`PlayerControlComponent`（单槽预输入及松开/方向状态）
// 消费：`PlayerControlComponent.requests`（每帧排空），恢复时消费 pending
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/room/RoomWarning.h"

namespace mugen::sim
{
namespace
{
// 把一个方向写成移动意图：Neutral 为停止，点按走跑由玩家输入状态决定。
void applyDirection(MoveIntent& move, InputDirection direction, ClickRunMode clickMode, bool inRunning)
{
    const DirectionAim aim = aimOf(direction);
    move.mode = direction == InputDirection::Neutral
                    ? MoveMode::Stop
                    : clickMode == ClickRunMode::WalkThenRun && !inRunning ? MoveMode::Walk : MoveMode::Run;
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
        [&](Entity entity, PlayerControlComponent& control, const PlayerInputStateComponent& input, IntentComponent& intent,
            const StatusFlagsComponent& flags, const PauseComponent& pause, const RoleStateComponent& state) {
            intent.buttons.clear();
            // 警告不接收预输入，也不消费入口之前已有的完整缓冲；帧内请求仍由本系统排空。
            if (room::rules::roleUpdatesBlocked(world, entity))
            {
                control.requests.clear();
                return;
            }
            // 暂停只保留一个施法预输入。新的按下覆盖旧请求；同键 Held 保留原 Pressed 序号；Held 不得覆盖其他键的 Pressed。
            if (paused || pause.paused)
            {
                for (const auto& request : control.requests)
                    if (request.key == InputKey::None)
                        control.pendingDirection = true;
                    else if (request.edge == KeyEdge::Released)
                        control.pendingReleases |= request.key;
                    else if (request.edge == KeyEdge::Held)
                    {
                        if (control.pending.key == InputKey::None)
                            control.pending = request;
                    }
                    else
                        control.pending = request;
                control.requests.clear();
                return;
            }
            // 已开始的蓄力先处理暂停期间的松开；键掩码有固定上限，不存储暂停帧队列。
            for (uint32_t bit = 0; bit < 32; ++bit)
            {
                const auto key = static_cast<InputKey>(1u << bit);
                if (hasAny(control.pendingReleases, key))
                    intent.buttons.push_back({key, KeyEdge::Released});
            }
            control.pendingReleases = InputKey::None;
            if (!flags.canControl())
            {
                for (const auto& request : control.requests)
                    if (request.key != InputKey::None && request.edge == KeyEdge::Released)
                        intent.buttons.push_back({request.key, request.edge, request.historySerial});
                control.requests.clear();
                control.pending = {};
                control.pendingDirection = false;
                return;
            }
            bool hasMove = control.pendingDirection;
            if (hasMove)
                applyDirection(intent.move, input.direction, control.clickMode, input.inRunning);
            // 恢复帧的新按下取代预输入；同键按住只消费已有预输入一次。其他键的 Held 不得挤掉预输入。
            bool usePending = control.pending.key != InputKey::None;
            for (const auto& request : control.requests)
                if (request.key != InputKey::None && request.edge == KeyEdge::Pressed)
                    usePending = false;
            if (usePending)
            {
                const auto& request = control.pending;
                intent.buttons.push_back({request.key, request.edge, request.historySerial});
                if (!hasAny(input.held, request.key))
                    intent.buttons.push_back({request.key, KeyEdge::Released});
            }
            for (const auto& request : control.requests)
            {
                if (request.key == InputKey::None)
                {
                    applyDirection(intent.move, request.direction, control.clickMode, input.inRunning);
                    hasMove = true;
                    continue;
                }
                if (!(usePending && request.key == control.pending.key && request.edge == KeyEdge::Held))
                    intent.buttons.push_back({request.key, request.edge, request.historySerial});
            }
            // 移动是电平语义：可控制且不在施法中时，移动意图每帧等于当前按住的方向，硬直结束后仍按着方向键会继续跑动。
            // Attack 中只在方向变化时改写，否则只清掉移动模式、保留象限：施法结束不会被拉回 Run，片段 FreeMove 仍能读到粘滞摇杆。
            if (state.state != RoleStateId::Attack)
                applyDirection(intent.move, input.direction, control.clickMode, input.inRunning);
            else if (!hasMove)
                intent.move.mode = MoveMode::None;
            control.requests.clear();
            control.pending = {};
            control.pendingDirection = false;
        });
}
}  // namespace mugen::sim
