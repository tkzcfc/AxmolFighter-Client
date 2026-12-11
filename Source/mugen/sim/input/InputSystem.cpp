// [1.1] InputSystem
// 读：`FrameInput`、`PlayerSlots`、`TransformComponent`(towardX)、`input_rule`、房间 Boss 警告
// 写：`PlayerInputStateComponent`、`PlayerControlComponent.requests`、木偶请求位；退场规则拥有的活动槽位与回收标签
// 消费：—
// 产生：`RoomRequest`、`DespawnRequest`（权威成员退场）
#include "mugen/sim/Systems.h"
#include "mugen/sim/room/ParticipantRules.h"
#include "mugen/sim/World.h"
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
constexpr Fixed kMoveIntervalMs = Fixed::fromInt(400);

// 走跑连点计时器每个世界帧只递减一次，输入迟到步骤不重复消耗时间。
void tickMoveInterval(PlayerInputStateComponent& state, Fixed dtMs)
{
    if (state.moveIntervalMs > Fixed{})
        state.moveIntervalMs = state.moveIntervalMs > dtMs ? state.moveIntervalMs - dtMs : Fixed{};
}

// 只把可由最终方向电平表达的 Neutral -> 方向视为一次新的点按。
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

// 把一帧木偶同步写成变换、动作和 FSM 请求。RoleStateComponent 本身只由 RoleFsmSystem 改。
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
    auto& state             = ecs.get<RoleStateComponent>(update.entity);
    state.puppetState     = role::stateFromStatus(update.status);
    state.puppetRequested = true;
}

// 同帧请求保留既定动作与装配栏优先级；Awaken 不生成请求。
constexpr std::array<InputKey, 19> kRequestKeyOrder = {
    InputKey::Attack,  InputKey::Hotbar1, InputKey::Hotbar2,  InputKey::Hotbar3,  InputKey::Crazy,    InputKey::Dodge,
    InputKey::Hotbar4, InputKey::Hotbar5, InputKey::Hotbar6,  InputKey::Hotbar7,  InputKey::Hotbar8,  InputKey::Hotbar9,
    InputKey::Hotbar10, InputKey::Hotbar11, InputKey::Hotbar12, InputKey::Jump, InputKey::Skill,
    InputKey::Artifact1, InputKey::Artifact2,
};
// 历史记录的键顺序：全部合法单键。
constexpr std::array<InputKey, 20> kHistoryKeyOrder = {
    InputKey::Attack,  InputKey::Jump,    InputKey::Skill,    InputKey::Dodge,    InputKey::Crazy,    InputKey::Awaken,
    InputKey::Artifact1, InputKey::Artifact2,
    InputKey::Hotbar1, InputKey::Hotbar2, InputKey::Hotbar3,  InputKey::Hotbar4,  InputKey::Hotbar5,  InputKey::Hotbar6,
    InputKey::Hotbar7, InputKey::Hotbar8, InputKey::Hotbar9,  InputKey::Hotbar10, InputKey::Hotbar11, InputKey::Hotbar12,
};

// 追加一条历史；满了覆盖最旧的。
void pushHistory(PlayerInputStateComponent& state, const InputHistoryEntry& entry)
{
    ++state.nextHistorySerial;
    state.history[state.historyHead] = entry;
    state.historyHead                = (state.historyHead + 1) % kInputHistoryCapacity;
    if (state.historyCount < kInputHistoryCapacity)
        ++state.historyCount;
}

// 把一帧输入写入按键状态：方向变化生成方向请求（施法中改向的依据；移动本身由 PlayerIntentSystem 按当前方向电平决定），
// 方向变化与按下边沿记入历史；警告只更新协议电平，不生成玩法请求或历史。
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
        pushHistory(state, {world.frame(), input.direction, InputKey::None, facing});
    }
    for (const InputKey key : kHistoryKeyOrder)
        if (hasAny(input.pressed, key))
            pushHistory(state, {world.frame(), state.direction, key, facing});
    state.held = input.held;
}

// 按当前按住状态与本帧边沿生成按键请求：普攻按住每 attackRepeatFrames 帧一次（按下当帧第一次），
// 其他键按住每帧一次；同帧点按（按下且已松开）请求一次；Skill 只在按下边沿请求（单独按住无动作）。
// 迟到步骤只发边沿；连发相位每个世界帧只在主体推进一次，警告期间也照常推进。本帧松开的键另发 Released 请求。
void emitKeyRequests(PlayerInputStateComponent& state, PlayerControlComponent& control, InputKeyMask pressed,
                     InputKeyMask released, uint32_t attackRepeatFrames, bool frameBody, bool gameplayEnabled,
                     InputKeyMask earlierPressed = InputKey::None)
{
    const bool attackDown = hasAny(pressed, InputKey::Attack);
    const bool attackHeld = hasAny(state.held, InputKey::Attack);
    if (attackDown)
        state.attackHeldFrames = 0;
    const bool repeatAttack = frameBody && attackHeld && !hasAny(earlierPressed, InputKey::Attack) &&
                              state.attackHeldFrames == 0;
    if (!attackHeld)
        state.attackHeldFrames = 0;
    else if (frameBody)
        state.attackHeldFrames = (state.attackHeldFrames + 1) % attackRepeatFrames;
    if (!gameplayEnabled)
        return;

    for (const InputKey key : kRequestKeyOrder)
    {
        const bool down = hasAny(pressed, key);
        const bool held = hasAny(state.held, key);
        const KeyEdge edge = down ? KeyEdge::Pressed : KeyEdge::Held;
        // 松开后又按下且帧末仍按住：松开必须先结束上一轮蓄力，再解释新的按下。
        if (hasAny(released, key) && held)
            control.requests.push_back({InputDirection::Neutral, key, KeyEdge::Released});
        uint64_t serial = 0;
        if (down)
            for (uint32_t age = 0; age < state.historyCount; ++age)
            {
                const auto index = (state.historyHead + kInputHistoryCapacity - 1 - age) % kInputHistoryCapacity;
                if (state.history[index].key == key)
                {
                    serial = state.nextHistorySerial - 1 - age;
                    break;
                }
            }
        if (key == InputKey::Attack)
        {
            if (down || repeatAttack)
                control.requests.push_back({InputDirection::Neutral, key, edge, serial});
        }
        else if (key == InputKey::Skill)
        {
            if (down)
                control.requests.push_back({InputDirection::Neutral, key, edge, serial});
        }
        else if (down || (frameBody && held))
            control.requests.push_back({InputDirection::Neutral, key, edge, serial});
        if (hasAny(released, key) && !held)
            control.requests.push_back({InputDirection::Neutral, key, KeyEdge::Released});
    }
}
}  // namespace

// 系统 InputSystem：1.1 行，见 DESIGN.md §3.2。把帧输入写入按键状态，并按状态生成移动/按键请求。
void runInput(World& world)
{
    const auto& input = world.input();
    // 权威退场先于本帧输入及战斗，缺席槽位随后自然忽略迟到输入。
    for (const auto& command : input.systemCommands)
        if (const auto* removal = std::get_if<RemoveParticipantCommand>(&command))
            room::rules::removeParticipant(world, removal->slot);
    auto& slots       = world.ecs().singleton<PlayerSlots>().entities;
    const Fixed dtMs   = world.ecs().singleton<WorldClock>().dtMs;
    world.ecs().each<PlayerInputStateComponent>([&](Entity, PlayerInputStateComponent& state) {
        tickMoveInterval(state, dtMs);
    });
    for (const auto& update : input.puppetUpdates)
        applyPuppet(world, update);
    const uint32_t attackRepeatFrames = static_cast<uint32_t>(
        conf::Config::instance().getById<conf::InputRuleConfig>(conf::kInputRuleId).attackRepeatFrames);
    // 本帧各实体的按下边沿；缺输入的槽位没有边沿，状态保持。
    std::map<uint32_t, InputKeyMask> pressedBySlot;
    std::map<uint32_t, InputKeyMask> releasedBySlot;
    // 迟到按下已经生成请求；主体只推进一次连发相位，不在同帧再补一次普攻。
    std::map<uint32_t, InputKeyMask> latePressedBySlot;
    for (const auto& player : input.players)
    {
        MG_ASSERT(isValidPlayerInput(player) && "PlayerInput must be validated at the boundary");
        const auto found = slots.find(player.slot);
        if (found == slots.end())
            continue;
        const Entity entity = found->second;
        auto* state         = world.ecs().tryGet<PlayerInputStateComponent>(entity);
        auto* control       = world.ecs().tryGet<PlayerControlComponent>(entity);
        if (!state || !control)
            continue;
        const bool gameplayEnabled = !room::rules::roleUpdatesBlocked(world, entity);
        // 只从前一个已应用状态向前回放；双边沿按前态决定按放或松按。
        for (const auto& step : player.lateSteps)
        {
            MG_ASSERT(isValidInputStep(step, state->held) && "Late input step must match the previous held state");
            PlayerInput late;
            late.direction = step.direction;
            late.held = inputHeldAfter(state->held, step.pressed, step.released);
            late.pressed = step.pressed;
            late.released = step.released;
            applyPlayerInput(world, entity, late, *state, *control, gameplayEnabled);
            emitKeyRequests(*state, *control, late.pressed, late.released, attackRepeatFrames, false, gameplayEnabled);
            latePressedBySlot[player.slot] |= late.pressed;
        }
        applyPlayerInput(world, entity, player, *state, *control, gameplayEnabled);
        pressedBySlot[player.slot] |= player.pressed;
        releasedBySlot[player.slot] |= player.released;
    }
    world.ecs().each<PlayerControlComponent, PlayerInputStateComponent>(
        [&](Entity entity, PlayerControlComponent& control, PlayerInputStateComponent& state) {
            const auto pressed  = pressedBySlot.find(control.slot);
            const auto released = releasedBySlot.find(control.slot);
            const auto latePressed = latePressedBySlot.find(control.slot);
            emitKeyRequests(state, control, pressed == pressedBySlot.end() ? InputKey::None : pressed->second,
                             released == releasedBySlot.end() ? InputKey::None : released->second, attackRepeatFrames, true,
                             !room::rules::roleUpdatesBlocked(world, entity),
                             latePressed == latePressedBySlot.end() ? InputKey::None : latePressed->second);
        });
    // 房间级系统命令转成 RoomRequest，由 RoomDirectorSystem 统一消费（移植旧实现 World::tick 的分发）。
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
}  // namespace mugen::sim
