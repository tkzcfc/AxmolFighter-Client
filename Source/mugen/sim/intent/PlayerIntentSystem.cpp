// [3.2] PlayerIntentSystem
// 读：玩家输入与控制状态、角色状态、房间暂停、顿帧、Boss 警告与非 PvP 剧情阻塞
// 写：移动和按键意图、单槽预输入、待交付的松开与方向标记
// 消费：每帧排空 PlayerControlComponent.requests，解除暂停后消费预输入
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/room/RoomWarning.h"
#include <algorithm>

namespace mugen::sim
{
namespace
{
// 单个玩家的一次输入交付，跨帧缓存只留在控制组件中。
class PlayerIntentPass
{
public:
    // 只借用本次遍历的请求、最终电平与输出意图。
    PlayerIntentPass(PlayerControlComponent& control, const PlayerInputStateComponent& input, IntentComponent& intent)
        : m_control(control), m_input(input), m_intent(intent)
    {}

    // 角色受阻时丢弃当帧请求，保留已有预输入。暂停期间只更新缓存。
    void consume(World& world, Entity entity, bool roomPaused, const PauseComponent& pause,
                 const StatusFlagsComponent& flags, const RoleStateComponent& state)
    {
        m_intent.buttons.clear();
        if (room::rules::roleUpdatesBlocked(world, entity))
        {
            m_control.requests.clear();
            return;
        }
        if (roomPaused || pause.paused)
        {
            bufferPausedRequests();
            m_control.requests.clear();
            return;
        }

        deliverPendingReleases();
        if (!flags.canControl())
            deliverCurrentReleases();
        else
            mergeResumedInput(state.state);
        m_control.requests.clear();
        m_control.pending = {};
        m_control.pendingDirection = false;
    }

private:
    // 新按下可覆盖单槽，按住只填空槽，保留原按下的历史序号。
    void bufferPausedRequests()
    {
        for (const auto& request : m_control.requests)
        {
            if (request.key == InputKey::None)
                m_control.pendingDirection = true;
            else if (request.edge == KeyEdge::Released)
                m_control.pendingReleases |= request.key;
            else if (request.edge != KeyEdge::Held || m_control.pending.key == InputKey::None)
                m_control.pending = request;
        }
    }

    // 暂停期间同键松开合并一次，按位序先结束已开始的蓄力。
    void deliverPendingReleases()
    {
        for (uint32_t bit = 0; bit < 32; ++bit)
        {
            const auto key = static_cast<InputKey>(1u << bit);
            if (hasAny(m_control.pendingReleases, key))
                m_intent.buttons.push_back({key, KeyEdge::Released});
        }
        m_control.pendingReleases = InputKey::None;
    }

    // 失控时仍交付本帧松开，随后才丢弃预输入。
    void deliverCurrentReleases()
    {
        for (const auto& request : m_control.requests)
            if (request.key != InputKey::None && request.edge == KeyEdge::Released)
                m_intent.buttons.push_back({request.key, request.edge, request.historySerial});
    }

    // 新按下取代预输入。同键按住不重复交付，其他请求仍按原顺序消费。
    void mergeResumedInput(RoleStateId state)
    {
        const auto& pending = m_control.pending;
        const auto& requests = m_control.requests;
        const bool hasNewPress = std::any_of(requests.begin(), requests.end(), [](const InputRequest& request) {
            return request.key != InputKey::None && request.edge == KeyEdge::Pressed;
        });
        const bool usePending = pending.key != InputKey::None && !hasNewPress;
        if (usePending)
        {
            m_intent.buttons.push_back({pending.key, pending.edge, pending.historySerial});
            if (!hasAny(m_input.held, pending.key))
                m_intent.buttons.push_back({pending.key, KeyEdge::Released});
        }
        for (const auto& request : requests)
        {
            if (request.key == InputKey::None)
                continue;
            const bool sameKeyHeld = request.key == pending.key && request.edge == KeyEdge::Held;
            if (!(usePending && sameKeyHeld))
                m_intent.buttons.push_back({request.key, request.edge, request.historySerial});
        }
        updateDirection(state);
    }

    // 攻击中只有方向变化才改向，否则保留象限与角度供自由移动片段使用。
    void updateDirection(RoleStateId state)
    {
        bool changed = m_control.pendingDirection;
        if (changed)
            applyDirection(m_input.direction);
        for (const auto& request : m_control.requests)
            if (request.key == InputKey::None)
            {
                applyDirection(request.direction);
                changed = true;
            }
        if (state != RoleStateId::Attack)
            applyDirection(m_input.direction);
        else if (!changed)
            m_intent.move.mode = MoveMode::None;
    }

    // 无方向时停止，有方向时由走跑选项和连点状态决定速度。
    void applyDirection(InputDirection direction)
    {
        auto& move = m_intent.move;
        const DirectionAim aim = aimOf(direction);
        const bool walk = m_control.clickMode == ClickRunMode::WalkThenRun && !m_input.inRunning;
        move.mode = direction == InputDirection::Neutral ? MoveMode::Stop : walk ? MoveMode::Walk : MoveMode::Run;
        move.quadrant = aim.quadrant;
        move.angle = aim.angle;
    }

    PlayerControlComponent& m_control;         // 帧内请求与暂停缓存。
    const PlayerInputStateComponent& m_input;  // 主体结束时的按住状态和方向。
    IntentComponent& m_intent;                 // 本帧交给施法与移动的意图。
};
}  // namespace

// 房间暂停对所有玩家生效，顿帧与控制权限逐人判断。
void runPlayerIntent(World& world)
{
    const bool paused = world.ecs().singleton<RoomState>().paused;
    world.ecs().each<PlayerControlComponent, PlayerInputStateComponent, IntentComponent, StatusFlagsComponent, PauseComponent,
                     RoleStateComponent>(
        [&](Entity entity, PlayerControlComponent& control, const PlayerInputStateComponent& input, IntentComponent& intent,
            const StatusFlagsComponent& flags, const PauseComponent& pause, const RoleStateComponent& state) {
            PlayerIntentPass(control, input, intent).consume(world, entity, paused, pause, flags, state);
        });
}
}  // namespace mugen::sim
