// [1.1] InputSystem
// 读：`FrameInput`、`PlayerSlots`、`TransformComponent`(towardX)、`input_rule`
// 写：`PlayerInputStateComponent`（方向、按住、连发相位、历史）、`PlayerControlComponent.pending`；木偶的 `TransformComponent`/`MotionStateComponent`/`RoleStateComponent` 请求位
// 消费：—
// 产生：`RoomRequest`（把系统命令转成房间请求入队）
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/InputTables.h"
#include <array>
#include <map>
#include <variant>

namespace mugen::sim
{
namespace
{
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

// 生成请求的键顺序，与旧事件码顺序一致（A、B、C、D、E、F、G..O），Jump 排最后；Skill/Awaken 本身不生成请求。
constexpr std::array<InputKey, 16> kRequestKeyOrder = {
    InputKey::Attack,  InputKey::Hotbar1, InputKey::Hotbar2,  InputKey::Hotbar3,  InputKey::Crazy,    InputKey::Dodge,
    InputKey::Hotbar4, InputKey::Hotbar5, InputKey::Hotbar6,  InputKey::Hotbar7,  InputKey::Hotbar8,  InputKey::Hotbar9,
    InputKey::Hotbar10, InputKey::Hotbar11, InputKey::Hotbar12, InputKey::Jump,
};
// 历史记录的键顺序：全部合法单键。
constexpr std::array<InputKey, 18> kHistoryKeyOrder = {
    InputKey::Attack,  InputKey::Jump,    InputKey::Skill,    InputKey::Dodge,    InputKey::Crazy,    InputKey::Awaken,
    InputKey::Hotbar1, InputKey::Hotbar2, InputKey::Hotbar3,  InputKey::Hotbar4,  InputKey::Hotbar5,  InputKey::Hotbar6,
    InputKey::Hotbar7, InputKey::Hotbar8, InputKey::Hotbar9,  InputKey::Hotbar10, InputKey::Hotbar11, InputKey::Hotbar12,
};

// 追加一条历史；满了覆盖最旧的。
void pushHistory(PlayerInputStateComponent& state, const InputHistoryEntry& entry)
{
    state.history[state.historyHead] = entry;
    state.historyHead                = (state.historyHead + 1) % kInputHistoryCapacity;
    if (state.historyCount < kInputHistoryCapacity)
        ++state.historyCount;
}

// 把一帧输入写入按键状态：方向变化生成方向请求，按下边沿记入历史。
void applyPlayerInput(World& world, Entity entity, const PlayerInput& input, PlayerInputStateComponent& state,
                      PlayerControlComponent& control)
{
    const auto* transform = world.ecs().tryGet<TransformComponent>(entity);
    const int32_t facing  = transform && transform->towardX < 0 ? -1 : 1;
    if (input.direction != state.direction)
    {
        state.direction = input.direction;
        control.pending.push_back({input.direction, InputKey::None});
        pushHistory(state, {world.frame(), input.direction, InputKey::None, facing});
    }
    for (const InputKey key : kHistoryKeyOrder)
        if (hasAny(input.pressed, key))
            pushHistory(state, {world.frame(), state.direction, key, facing});
    state.held = input.held;
}

// 按当前按住状态与本帧按下边沿生成按键请求：普攻按住每 attackRepeatFrames 帧一次（按下当帧第一次），
// 其他键按住每帧一次；同帧点按（按下且已松开）请求一次。
void emitKeyRequests(PlayerInputStateComponent& state, PlayerControlComponent& control, InputKeyMask pressed,
                     uint32_t attackRepeatFrames)
{
    for (const InputKey key : kRequestKeyOrder)
    {
        const bool down = hasAny(pressed, key);
        const bool held = hasAny(state.held, key);
        if (key == InputKey::Attack)
        {
            if (down)
                state.attackHeldFrames = 0;
            if ((down || held) && state.attackHeldFrames == 0)
                control.pending.push_back({InputDirection::Neutral, key});
            state.attackHeldFrames = held ? (state.attackHeldFrames + 1) % attackRepeatFrames : 0;
            continue;
        }
        if (down || held)
            control.pending.push_back({InputDirection::Neutral, key});
    }
}
}  // namespace

// 系统 InputSystem：1.1 行，见 DESIGN.md §3.2。把帧输入写入按键状态，并按状态生成移动/按键请求。
void runInput(World& world)
{
    const auto& input = world.input();
    auto& slots       = world.ecs().singleton<PlayerSlots>().entities;
    for (const auto& update : input.puppetUpdates)
        applyPuppet(world, update);
    const uint32_t attackRepeatFrames = static_cast<uint32_t>(
        conf::Config::instance().getById<conf::InputRuleConfig>(conf::kInputRuleId).attackRepeatFrames);
    // 本帧各实体的按下边沿；缺输入的槽位没有边沿，状态保持。
    std::map<uint32_t, InputKeyMask> pressedBySlot;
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
        applyPlayerInput(world, entity, player, *state, *control);
        pressedBySlot[player.slot] |= player.pressed;
    }
    world.ecs().each<PlayerControlComponent, PlayerInputStateComponent>(
        [&](Entity, PlayerControlComponent& control, PlayerInputStateComponent& state) {
            const auto found = pressedBySlot.find(control.slot);
            emitKeyRequests(state, control, found == pressedBySlot.end() ? InputKey::None : found->second,
                            attackRepeatFrames);
        });
    // 房间级系统命令转成 RoomRequest，由 RoomDirectorSystem 统一消费（移植旧实现 World::tick 的分发）。
    auto& requests = world.ecs().singleton<EventQueue<RoomRequest>>();
    for (const auto& command : input.systemCommands)
    {
        if (const auto* revive = std::get_if<ReviveCommand>(&command))
            requests.push({RoomRequestKind::Revive, static_cast<int32_t>(revive->slot)});
        else if (const auto* back = std::get_if<ReturnToTownCommand>(&command))
            requests.push({RoomRequestKind::ReturnToTown, static_cast<int32_t>(back->slot)});
        else if (const auto* done = std::get_if<RoomWarningDone>(&command))
            requests.push({RoomRequestKind::WarningDone, done->roomId});
    }
}
}  // namespace mugen::sim
