// [1.1] InputSystem
// 读：帧输入、玩家槽位、世界时长、角色朝向、普攻间隔、Boss 警告与非 PvP 剧情阻塞
// 写：玩家输入状态与请求、木偶位置与动作及状态请求、退场槽位与回收标签
// 消费：—
// 产生：`RoomRequest`、`DespawnRequest`（权威成员退场）
#include "mugen/sim/Systems.h"
#include "mugen/sim/input/InputHistory.h"
#include "mugen/sim/room/ParticipantRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/view/WorldFacts.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/InputTables.h"
#include "mugen/sim/room/RoomWarning.h"
#include <array>
#include <map>
#include <variant>

namespace mugen::sim
{
namespace
{
// 两次同侧点按的间隔上限，剩余时间归零后重新起算。
constexpr Fixed kMoveIntervalMs = Fixed::fromInt(400);

// 走跑连点计时器每个世界帧只递减一次，输入迟到步骤不重复消耗时间。
void tickMoveInterval(PlayerInputStateComponent& state, Fixed dtMs)
{
    if (state.moveIntervalMs > Fixed{})
        state.moveIntervalMs = state.moveIntervalMs > dtMs ? state.moveIntervalMs - dtMs : Fixed{};
}

// 每步从静止切到有方向才算点按，普攻按下会取消跑步。
void updateMoveTap(PlayerInputStateComponent& state, const PlayerInput& input)
{
    if (input.direction == InputDirection::Neutral)
        state.inRunning = false;
    else if (state.direction == InputDirection::Neutral)
    {
        const int32_t side = vectorX(aimOf(input.direction).quadrant);
        if (state.moveIntervalMs > Fixed{} && side == state.lastMoveSide)
            state.inRunning = true;
        state.moveIntervalMs = kMoveIntervalMs;
        state.lastMoveSide   = static_cast<int8_t>(side);
    }
    if (hasAny(input.pressed, InputKey::Attack))
        state.inRunning = false;
}

// 木偶立即同步位置和动作，状态切换留给角色状态机。
void applyPuppet(World& world, const PuppetUpdate& update)
{
    auto& ecs = world.ecs();
    if (!ecs.alive(update.entity) || !ecs.has<RoleStateComponent>(update.entity))
        return;
    if (auto* transform = ecs.tryGet<TransformComponent>(update.entity))
    {
        transform->position = update.position;
        transform->towardX  = update.towardX < 0 ? -1 : 1;
    }
    if (auto* motion = ecs.tryGet<MotionStateComponent>(update.entity))
    {
        if (motion->motionName != update.motionName)
        {
            motion->motionName = update.motionName;
            motion->timeMs     = {};
        }
        motion->loop    = true;
        motion->playing = true;
    }
    auto& state           = ecs.get<RoleStateComponent>(update.entity);
    state.puppetState     = role::stateFromStatus(update.status);
    state.puppetRequested = true;
}

// 同帧请求保留既定动作与装配栏优先级；Awaken 不生成请求。
constexpr std::array<InputKey, kHotbarKeyCount + 7> kRequestKeyOrder = {
    InputKey::Attack,  InputKey::Hotbar1, InputKey::Hotbar2,  InputKey::Hotbar3,  InputKey::Crazy,    InputKey::Dodge,
    InputKey::Hotbar4, InputKey::Hotbar5, InputKey::Hotbar6,  InputKey::Hotbar7,  InputKey::Hotbar8,  InputKey::Hotbar9,
    InputKey::Hotbar10, InputKey::Hotbar11, InputKey::Hotbar12,
    InputKey::Hotbar13, InputKey::Hotbar14, InputKey::Hotbar15, InputKey::Hotbar16,
    InputKey::Jump, InputKey::Skill,
    InputKey::Artifact1, InputKey::Artifact2,
};
// 每步先记方向再记按下。角色受阻时仍同步电平，不发方向请求，也不记录指令历史。
void applyPlayerInput(World& world, Entity entity, const PlayerInput& input, PlayerInputStateComponent& state,
                      PlayerControlComponent& control, bool gameplayEnabled)
{
    if (!gameplayEnabled)
    {
        if (hasAny(input.pressed, InputKey::Attack))
            state.inRunning = false;
        state.direction = input.direction;
        state.held = input.held;
        return;
    }
    updateMoveTap(state, input);
    const auto* transform = world.ecs().tryGet<TransformComponent>(entity);
    const int32_t facing  = transform && transform->towardX < 0 ? -1 : 1;
    if (input.direction != state.direction)
    {
        state.direction = input.direction;
        control.requests.push_back({input.direction, InputKey::None, KeyEdge::Pressed});
        input::history::appendEntry(state, {world.frame(), input.direction, InputKey::None, facing});
    }
    input::history::appendPressed(state, input.pressed, world.frame(), facing, state.direction);
    state.held = input.held;
}

// 输入来源决定本次是否推进按住连发。
enum class InputPhase
{
    LateStep,  // 迟到步只处理边沿。
    FrameBody  // 主体按最终电平处理连发。
};

// 迟到步可重置连发相位。角色受阻时帧主体仍推进一次，迟到按下不重复触发普攻。
bool advanceAttackRepeat(PlayerInputStateComponent& state, InputKeyMask pressed, InputKeyMask latePressed,
                         uint32_t attackRepeatFrames, InputPhase phase)
{
    const bool frameBody = phase == InputPhase::FrameBody;
    const bool attackDown = hasAny(pressed, InputKey::Attack);
    const bool attackHeld = hasAny(state.held, InputKey::Attack);
    if (attackDown)
        state.attackHeldFrames = 0;
    const bool repeatAttack = frameBody && attackHeld && !hasAny(latePressed, InputKey::Attack) &&
                              state.attackHeldFrames == 0;
    if (!attackHeld)
        state.attackHeldFrames = 0;
    else if (frameBody)
        state.attackHeldFrames = (state.attackHeldFrames + 1) % attackRepeatFrames;
    return repeatAttack;
}

// 同帧可能多次按下同键，每次请求绑定此刻最近的按下序号。
uint64_t latestPressSerial(const PlayerInputStateComponent& state, InputKey key)
{
    for (uint32_t age = 0; age < state.historyCount; ++age)
    {
        const auto index = (state.historyHead + kInputHistoryCapacity - 1 - age) % kInputHistoryCapacity;
        if (state.history[index].key == key)
            return state.nextHistorySerial - 1 - age;
    }
    return 0;
}

// 迟到步只发边沿。帧主体按住时，普攻按间隔连发，指令键不连发。
void emitKeyRequests(const PlayerInputStateComponent& state, PlayerControlComponent& control, InputKeyMask pressed,
                     InputKeyMask released, InputPhase phase, bool repeatAttack)
{
    for (const InputKey key : kRequestKeyOrder)
    {
        const bool down = hasAny(pressed, key);
        const bool held = hasAny(state.held, key);
        // 松开后又按下且帧末仍按住：松开必须先结束上一轮蓄力，再解释新的按下。
        if (hasAny(released, key) && held)
            control.requests.push_back({InputDirection::Neutral, key, KeyEdge::Released});
        const bool repeat = key == InputKey::Attack ? repeatAttack
                                                    : key != InputKey::Skill && phase == InputPhase::FrameBody && held;
        if (down)
            control.requests.push_back({InputDirection::Neutral, key, KeyEdge::Pressed, latestPressSerial(state, key)});
        else if (repeat)
            control.requests.push_back({InputDirection::Neutral, key, KeyEdge::Held});
        if (hasAny(released, key) && !held)
            control.requests.push_back({InputDirection::Neutral, key, KeyEdge::Released});
    }
}

// 一个槽位留到帧主体处理的边沿。
struct FrameEdges
{
    InputKeyMask pressed = InputKey::None;      // 主体按下。
    InputKeyMask released = InputKey::None;     // 主体松开。
    InputKeyMask latePressed = InputKey::None;  // 已在迟到步处理的按下。
};

// 一帧内按输入顺序回放迟到步，再按角色创建顺序发出主体请求。
class PlayerInputPass
{
public:
    // 普攻间隔对本帧所有玩家相同。
    PlayerInputPass(World& world, uint32_t attackRepeatFrames)
        : m_world(world), m_attackRepeatFrames(attackRepeatFrames)
    {}

    // 缺输入的角色沿用电平，仍要参与主体连发。
    void consume(const FrameInput& input, const PlayerSlots& slots)
    {
        for (const auto& player : input.players)
            applyPlayer(player, slots);
        m_world.ecs().each<PlayerControlComponent, PlayerInputStateComponent>(
            [&](Entity entity, PlayerControlComponent& control, PlayerInputStateComponent& state) {
                const auto found = m_edges.find(control.slot);
                const FrameEdges edges = found == m_edges.end() ? FrameEdges{} : found->second;
                const bool enabled = !room::rules::roleUpdatesBlocked(m_world, entity);
                processEdges(state, control, edges, InputPhase::FrameBody, enabled);
            });
    }

private:
    // 角色受阻时跳过按键请求，仍更新普攻连发相位。
    void processEdges(PlayerInputStateComponent& state, PlayerControlComponent& control, const FrameEdges& edges,
                      InputPhase phase, bool enabled)
    {
        const bool repeat = advanceAttackRepeat(state, edges.pressed, edges.latePressed, m_attackRepeatFrames, phase);
        if (enabled)
            emitKeyRequests(state, control, edges.pressed, edges.released, phase, repeat);
    }

    // 双边沿的先后由上一步电平决定，不能直接套用帧末按住状态。
    void applyPlayer(const PlayerInput& player, const PlayerSlots& slots)
    {
        MG_ASSERT(isValidPlayerInput(player) && "PlayerInput must be validated at the boundary");
        const auto found = slots.entities.find(player.slot);
        if (found == slots.entities.end())
            return;
        const Entity entity = found->second;
        auto* state         = m_world.ecs().tryGet<PlayerInputStateComponent>(entity);
        auto* control       = m_world.ecs().tryGet<PlayerControlComponent>(entity);
        if (!state || !control)
            return;
        const bool enabled = !room::rules::roleUpdatesBlocked(m_world, entity);
        auto& edges = m_edges[player.slot];
        for (const auto& step : player.lateSteps)
        {
            MG_ASSERT(isValidInputStep(step, state->held) && "Late input step must match the previous held state");
            PlayerInput late;
            late.direction = step.direction;
            late.held = inputHeldAfter(state->held, step.pressed, step.released);
            late.pressed = step.pressed;
            late.released = step.released;
            applyPlayerInput(m_world, entity, late, *state, *control, enabled);
            processEdges(*state, *control, {late.pressed, late.released}, InputPhase::LateStep, enabled);
            edges.latePressed |= late.pressed;
        }
        applyPlayerInput(m_world, entity, player, *state, *control, enabled);
        edges.pressed |= player.pressed;
        edges.released |= player.released;
    }

    World& m_world;                          // 当前战斗的输入状态与角色阻塞条件。
    uint32_t m_attackRepeatFrames;           // 普攻连发间隔帧数。
    std::map<uint32_t, FrameEdges> m_edges;  // 仅在两轮遍历间保留槽位边沿。
};

// 剧情开始请求保留原命令下标，房间推进时据此读取完整故事标识。
void queueRoomCommands(World& world, const FrameInput& input)
{
    auto& requests = world.ecs().singleton<EventQueue<RoomRequest>>();
    for (size_t index = 0; index < input.systemCommands.size(); ++index)
    {
        const auto& command = input.systemCommands[index];
        if (const auto* revive = std::get_if<ReviveCommand>(&command))
            requests.push({RoomRequestKind::Revive, static_cast<int32_t>(revive->slot)});
        else if (const auto* back = std::get_if<ReturnToTownCommand>(&command))
            requests.push({RoomRequestKind::ReturnToTown, static_cast<int32_t>(back->slot)});
        else if (std::get_if<StoryBeginCommand>(&command))
            requests.push({RoomRequestKind::StoryBegin, static_cast<int32_t>(index)});
        else if (std::get_if<StoryResumeCommand>(&command))
            requests.push({RoomRequestKind::StoryResume, 0});
    }
}
}  // namespace

// 权威退场先于玩家输入，移出的槽位连同迟到步一起忽略。
void runInput(World& world)
{
    const auto& input = view::readTickInput(world);
    for (const auto& command : input.systemCommands)
        if (const auto* removal = std::get_if<RemoveParticipantCommand>(&command))
            room::rules::removeParticipant(world, removal->slot);

    const auto& slots = world.ecs().singleton<PlayerSlots>();
    const Fixed dtMs = world.ecs().singleton<WorldClock>().dtMs;
    world.ecs().each<PlayerInputStateComponent>([&](Entity, PlayerInputStateComponent& state) {
        tickMoveInterval(state, dtMs);
    });
    for (const auto& update : input.puppetUpdates)
        applyPuppet(world, update);

    const uint32_t attackRepeatFrames = static_cast<uint32_t>(
        conf::Config::instance().getById<conf::InputRuleConfig>(conf::kInputRuleId).attackRepeatFrames);
    PlayerInputPass(world, attackRepeatFrames).consume(input, slots);
    queueRoomCommands(world, input);
}
}  // namespace mugen::sim
