#include "InputTestSupport.h"
#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/net/NetCodec.h"
#include "mugen/sim/replay/Replay.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/avatar/data/AvatarAssetCache.h"

#include <algorithm>
#include <vector>
#include <limits>

using namespace mugen;
using namespace mugen::sim;

// 完整归档用于同时检查状态、事件队列与输入历史，不以哈希代替原始事实。
namespace
{
template <typename T>
std::vector<uint8_t> networkRecord(const T& value)
{
    ByteBuffer buffer;
    BinaryWriter writer(buffer);
    writer.write(value);
    writer.finish();
    return {buffer.data(), buffer.data() + buffer.len()};
}
std::vector<uint8_t> networkWorldRecord(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    return {buffer.data(), buffer.data() + buffer.len()};
}
}

TEST_CASE("Frame input rejects reserved commands atomically")
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.roomId = 30002;
    setup.aiEnabled = false;
    setup.players.push_back(loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman)));
    World initial;
    REQUIRE_FALSE(bootstrapBattle(initial, setup).empty());
    REQUIRE(initial.tick(FrameInput{1, {}, {}, {}}));
    const Entity entity = initial.ecs().singleton<PlayerSlots>().entities.at(0);
    const std::vector<SystemCommand> reserved{PauseCommand{true}, PauseCommand{false},
        SlowMotionCommand{Fixed::fromInt(-1), 0},
        SlowMotionCommand{Fixed::fromInt(2), std::numeric_limits<uint32_t>::max()}};
    for (const auto& command : reserved)
        for (size_t position = 0; position < 4; ++position)
        {
            World world = initial.clone();
            world.appendTrace("trace sentinel");
            world.appendDebug("debug sentinel");
            FrameInput valid{2, {inputtest::dirInput(0, InputDirection::Right)},
                {RemoveParticipantCommand{0}, StoryBeginCommand{1}, StoryResumeCommand{}},
                {PuppetUpdate{entity, {Fixed::fromInt(123), {}, {}}, -1, EntityRoleStatus::None, "idle"}}};
            FrameInput invalid = valid;
            invalid.systemCommands.insert(invalid.systemCommands.begin() + position, command);
            const auto bytes = networkWorldRecord(world);
            const auto hash = world.hash();
            const auto events = networkRecord(world.ecs().singleton<PresentationEvents>().events);
            CHECK_FALSE(world.tick(invalid));
            CHECK(networkWorldRecord(world) == bytes);
            CHECK(world.hash() == hash);
            CHECK(world.frame() == 1);
            CHECK(networkRecord(world.ecs().singleton<PresentationEvents>().events) == events);
            CHECK(world.traceLines() == std::vector<std::string>{"trace sentinel"});
            CHECK(world.debugLines() == std::vector<std::string>{"debug sentinel"});
            World reference = initial.clone();
            REQUIRE(reference.tick(valid));
            REQUIRE(world.tick(valid));
            CHECK(networkWorldRecord(world) == networkWorldRecord(reference));
        }
}

TEST_CASE("Reserved commands fail codec and replay validation without replacing outputs")
{
    const std::vector<SystemCommand> commands{ReviveCommand{9}, ReturnToTownCommand{9}, StoryBeginCommand{1},
        StoryResumeCommand{}, RemoveParticipantCommand{std::numeric_limits<uint32_t>::max()}};
    FrameInput supported{1, {}, commands, {}};
    FrameInput decoded;
    const auto bytes = net::encodeFrameInput(supported);
    REQUIRE(net::decodeFrameInput(bytes, decoded));
    CHECK(net::encodeFrameInput(decoded) == bytes);
    CHECK(commands[0].index() == 0);
    CHECK(commands[1].index() == 3);
    CHECK(commands[2].index() == 4);
    CHECK(commands[3].index() == 5);
    CHECK(commands[4].index() == 6);
    Replay replay;
    replay.configSchemaHash = 123;
    replay.frames = {supported};
    ByteBuffer good;
    replay.serialize(good);
    Replay loaded;
    std::string error;
    REQUIRE(loaded.deserialize(good, 123, error));
    for (const SystemCommand& command : std::vector<SystemCommand>{PauseCommand{}, SlowMotionCommand{}})
    {
        FrameInput invalid = supported;
        invalid.systemCommands.insert(invalid.systemCommands.begin() + 1, command);
        FrameInput sentinel{77, {}, {StoryBeginCommand{456}}, {}};
        const auto sentinelBytes = net::encodeFrameInput(sentinel);
        CHECK_FALSE(net::decodeFrameInput(net::encodeFrameInput(invalid), sentinel));
        CHECK(net::encodeFrameInput(sentinel) == sentinelBytes);
        replay.frames = {invalid};
        ByteBuffer bad;
        replay.serialize(bad);
        loaded.finalWorldHash = 987;
        ByteBuffer before;
        loaded.serialize(before);
        CHECK_FALSE(loaded.deserialize(bad, 123, error));
        CHECK_FALSE(error.empty());
        ByteBuffer after;
        loaded.serialize(after);
        CHECK(std::vector<uint8_t>(after.data(), after.data() + after.len()) ==
              std::vector<uint8_t>(before.data(), before.data() + before.len()));
    }
    CHECK(kWorldSnapshotVersion == 30);
    CHECK(kReplayVersion == 26);
    CHECK(net::kWorldSetupCodecVersion == 3);
    replay.frames = {supported};
    ByteBuffer oldVersion;
    replay.serialize(oldVersion);
    oldVersion.data()[7] = 25;
    const auto oldSentinel = loaded.finalWorldHash;
    CHECK_FALSE(loaded.deserialize(oldVersion, 123, error));
    CHECK(loaded.finalWorldHash == oldSentinel);
}

namespace
{
void loadAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
}

World makeWorld(bool pvp = false, ClickRunMode clickMode = ClickRunMode::Run)
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed       = 31;
    setup.mode       = WorldMode::Battle;
    setup.roomId     = 2071501;
    const auto* room = conf::Config::instance().find<conf::RoomConfig>(2071501);
    REQUIRE(room != nullptr);
    PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level       = 1;
    player.camp        = 2;
    player.slot        = 0;
    player.isAi        = false;
    player.clickRunMode = clickMode;
    setup.players.push_back(player);
    setup.aiEnabled = false;
    setup.pvp       = pvp;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

Entity hero(World& world)
{
    return world.ecs().singleton<PlayerSlots>().entities.at(0);
}

// 让英雄进入长顿帧，以检查单槽预输入。
void freeze(World& world)
{
    world.ecs().get<PauseComponent>(hero(world)).freezeMs = Fixed::fromInt(1000000);
}

FrameInput emptyFrame(World& world)
{
    FrameInput input;
    input.frame = world.frame() + 1;
    return input;
}

size_t countKey(const std::vector<ButtonIntent>& pending, InputKey key)
{
    return static_cast<size_t>(
        std::count_if(pending.begin(), pending.end(), [key](const ButtonIntent& r) { return r.key == key; }));
}
}  // namespace

TEST_CASE("Input codec round-trips PlayerInput and rejects invalid edges")
{
    PlayerInput in;
    in.slot      = 2;
    in.direction = InputDirection::DownLeft;
    in.held      = InputKey::Hotbar16 | InputKey::Dodge;
    in.pressed   = InputKey::Dodge | InputKey::Attack;
    in.released  = InputKey::Attack;
    PlayerInput out;
    REQUIRE(net::decodePlayerInput(net::encodePlayerInput(in), out));
    CHECK(out.slot == 2);
    CHECK(out.direction == InputDirection::DownLeft);
    CHECK(out.held == in.held);
    CHECK(out.pressed == in.pressed);
    CHECK(out.released == in.released);

    // 按下后未按住，且没有松开。
    PlayerInput pressedNotHeld;
    pressedNotHeld.pressed = InputKey::Attack;
    CHECK_FALSE(net::decodePlayerInput(net::encodePlayerInput(pressedNotHeld), out));
    // 松开后仍按住，且没有重新按下。
    PlayerInput releasedHeld;
    releasedHeld.held     = InputKey::Jump;
    releasedHeld.released = InputKey::Jump;
    CHECK_FALSE(net::decodePlayerInput(net::encodePlayerInput(releasedHeld), out));
    // 未知键位（位 24 及以上不在合法键集内）。
    PlayerInput unknown;
    unknown.held = static_cast<InputKey>(1u << 24);
    CHECK_FALSE(net::decodePlayerInput(net::encodePlayerInput(unknown), out));
    // 非法方向。
    PlayerInput badDirection;
    badDirection.direction = static_cast<InputDirection>(9);
    CHECK_FALSE(net::decodePlayerInput(net::encodePlayerInput(badDirection), out));
    // 帧输入里的非法玩家输入同样被拒绝。
    FrameInput frame;
    frame.frame = 1;
    frame.players.push_back(pressedNotHeld);
    FrameInput frameOut;
    CHECK_FALSE(net::decodeFrameInput(net::encodeFrameInput(frame), frameOut));
}

TEST_CASE("Hotbar13 through Hotbar16 preserve independent sampler and codec edges")
{
    InputSampler sampler;
    const InputKey keys[] = {InputKey::Hotbar13, InputKey::Hotbar14, InputKey::Hotbar15, InputKey::Hotbar16};
    InputKeyMask held = InputKey::None;
    for (const auto key : keys)
    {
        sampler.setKey(key, true);
        held |= key;
        PlayerInput decoded;
        REQUIRE(net::decodePlayerInput(net::encodePlayerInput(sampler.sample(0)), decoded));
        CHECK(decoded.held == held);
        CHECK(decoded.pressed == key);
        CHECK(decoded.released == InputKey::None);
        CHECK(hasAny(InputKey::HotbarAll, key));
    }
    sampler.releaseAll();
    FrameInput decoded;
    REQUIRE(net::decodeFrameInput(net::encodeFrameInput(inputtest::frameWith(1, sampler.sample(0))), decoded));
    CHECK(decoded.players.front().held == InputKey::None);
    CHECK(decoded.players.front().pressed == InputKey::None);
    CHECK(decoded.players.front().released == held);
}

TEST_CASE("InputSampler reports press/release edges and same-frame taps")
{
    InputSampler sampler;
    CHECK_FALSE(sampler.hasChange());
    sampler.setKey(InputKey::Attack, true);
    REQUIRE(sampler.hasChange());
    auto input = sampler.sample(0);
    CHECK(input.held == InputKey::Attack);
    CHECK(input.pressed == InputKey::Attack);
    CHECK(input.released == InputKey::None);
    // 按住不变：无变化不发送。
    CHECK_FALSE(sampler.hasChange());
    sampler.setKey(InputKey::Attack, false);
    input = sampler.sample(0);
    CHECK(input.held == InputKey::None);
    CHECK(input.released == InputKey::Attack);
    // 同帧点按：按下并松开，不置按住。
    sampler.setKey(InputKey::Hotbar3, true);
    sampler.setKey(InputKey::Hotbar3, false);
    REQUIRE(sampler.hasChange());
    input = sampler.sample(0);
    CHECK(input.held == InputKey::None);
    CHECK(input.pressed == InputKey::Hotbar3);
    CHECK(input.released == InputKey::Hotbar3);
    CHECK(isValidPlayerInput(input));
    CHECK_FALSE(sampler.hasChange());
}

TEST_CASE("InputSampler combines direction keys into 8 directions, later key wins on an axis")
{
    InputSampler sampler;
    sampler.setDirectionKey(DirectionKey::Right, true);
    CHECK(sampler.direction() == InputDirection::Right);
    sampler.setDirectionKey(DirectionKey::Up, true);
    CHECK(sampler.direction() == InputDirection::UpRight);
    sampler.setDirectionKey(DirectionKey::Left, true);  // 同轴后按覆盖。
    CHECK(sampler.direction() == InputDirection::UpLeft);
    sampler.setDirectionKey(DirectionKey::Down, true);
    CHECK(sampler.direction() == InputDirection::DownLeft);
    sampler.setDirectionKey(DirectionKey::Left, false);
    CHECK(sampler.direction() == InputDirection::DownRight);
    sampler.setDirectionKey(DirectionKey::Up, false);
    sampler.setDirectionKey(DirectionKey::Right, false);
    CHECK(sampler.direction() == InputDirection::Down);
    REQUIRE(sampler.hasChange());
    CHECK(sampler.sample(0).direction == InputDirection::Down);
    CHECK_FALSE(sampler.hasChange());
    sampler.setDirectionKey(DirectionKey::Down, false);
    CHECK(sampler.direction() == InputDirection::Neutral);
}

TEST_CASE("Direction aim matches the legacy quadrant/angle encoding")
{
    CHECK(aimOf(InputDirection::Right).quadrant == ControlQuadrant::UpRight);
    CHECK(aimOf(InputDirection::Right).angle == 0);
    CHECK(aimOf(InputDirection::Left).quadrant == ControlQuadrant::DownLeft);
    CHECK(aimOf(InputDirection::Left).angle == 0);
    CHECK(aimOf(InputDirection::Up).quadrant == ControlQuadrant::UpLeft);
    CHECK(aimOf(InputDirection::Up).angle == 90000);
    CHECK(aimOf(InputDirection::Down).quadrant == ControlQuadrant::DownRight);
    CHECK(aimOf(InputDirection::Down).angle == 90000);
    CHECK(aimOf(InputDirection::DownLeft).quadrant == ControlQuadrant::DownLeft);
    CHECK(aimOf(InputDirection::DownLeft).angle == 45000);
    CHECK(aimOf(InputDirection::Neutral).quadrant == ControlQuadrant::None);
    CHECK(hotbarKey(0) == InputKey::Hotbar1);
    CHECK(hotbarKey(11) == InputKey::Hotbar12);
    CHECK(hotbarKey(12) == InputKey::Hotbar13);
    CHECK(hotbarKey(13) == InputKey::Hotbar14);
    CHECK(hotbarKey(14) == InputKey::Hotbar15);
    CHECK(hotbarKey(15) == InputKey::Hotbar16);
    CHECK(hotbarIndex(InputKey::Hotbar16) == 15u);
    CHECK(hotbarIndex(InputKey::Hotbar7) == 6u);
    CHECK_FALSE(hotbarIndex(InputKey::Attack).has_value());
}

TEST_CASE("PlayerInputState: missing input keeps held keys, held hotbar requests every frame")
{
    World world = makeWorld();
    PlayerInput press = inputtest::dirInput(0, InputDirection::Neutral);
    press.held        = InputKey::Hotbar1;
    press.pressed     = InputKey::Hotbar1;
    world.tick(inputtest::frameWith(1, press));
    CHECK(countKey(world.ecs().get<IntentComponent>(hero(world)).buttons, InputKey::Hotbar1) == 1);
    world.tick(emptyFrame(world));
    CHECK(countKey(world.ecs().get<IntentComponent>(hero(world)).buttons, InputKey::Hotbar1) == 1);
    world.tick(emptyFrame(world));
    const auto& state = world.ecs().get<PlayerInputStateComponent>(hero(world));
    CHECK(state.held == InputKey::Hotbar1);
    CHECK(countKey(world.ecs().get<IntentComponent>(hero(world)).buttons, InputKey::Hotbar1) == 1);
    // 只有按下帧写一条历史。
    CHECK(state.historyCount == 1);
    CHECK(state.history[0].key == InputKey::Hotbar1);
}

TEST_CASE("PlayerInputState: held attack repeats every attackRepeatFrames starting on press")
{
    World world = makeWorld();
    const auto repeat = conf::Config::instance().getById<conf::InputRuleConfig>(conf::kInputRuleId).attackRepeatFrames;
    REQUIRE(repeat == 6);
    PlayerInput press = inputtest::dirInput(0, InputDirection::Neutral);
    press.held        = InputKey::Attack;
    press.pressed     = InputKey::Attack;
    world.tick(inputtest::frameWith(1, press));
    size_t requests = countKey(world.ecs().get<IntentComponent>(hero(world)).buttons, InputKey::Attack);
    for (int i = 0; i < 12; ++i)
    {
        world.tick(emptyFrame(world));
        requests += countKey(world.ecs().get<IntentComponent>(hero(world)).buttons, InputKey::Attack);
    }
    // 帧 1、7、13 各一次。
    CHECK(requests == 3);
}

TEST_CASE("Paused player input keeps only the latest skill request and snapshots it")
{
    auto world = makeWorld();
    const auto h = hero(world);
    SUBCASE("hitstop") { freeze(world); }
    SUBCASE("room pause") { world.ecs().singleton<mugen::sim::RoomState>().paused = true; }
    for (const auto key : {InputKey::Hotbar1, InputKey::Hotbar2, InputKey::Hotbar3})
    {
        world.tick(inputtest::frameWith(world.frame() + 1, inputtest::tapInput(0, key)));
        const auto& control = world.ecs().get<PlayerControlComponent>(h);
        CHECK(control.pending.key == key);
        CHECK(control.pending.edge == KeyEdge::Pressed);
        CHECK(control.requests.empty());
        CHECK(world.ecs().get<SkillCastComponent>(h).skill == kNoSkill);
    }
    // 长暂停不会扩大请求缓冲；没有新请求时保留最后一次点按。
    for (int frame = 0; frame < 100; ++frame)
        world.tick(emptyFrame(world));
    CHECK(world.ecs().get<PlayerControlComponent>(h).pending.key == InputKey::Hotbar3);
    auto different = world.clone();
    different.ecs().get<PlayerControlComponent>(h).pending.key = InputKey::Hotbar1;
    CHECK(different.hash() != world.hash());
    ByteBuffer bytes;
    world.serialize(bytes);
    bytes.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(bytes));
    CHECK(restored.hash() == world.hash());
    REQUIRE(restored.ecs().get<PlayerControlComponent>(h).pending.key == InputKey::Hotbar3);
    for (auto* current : {&world, &restored})
    {
        current->ecs().singleton<mugen::sim::RoomState>().paused = false;
        current->ecs().get<PauseComponent>(h).freezeMs = {};
        current->tick(emptyFrame(*current));
        const auto& buttons = current->ecs().get<IntentComponent>(h).buttons;
        size_t presses = 0;
        for (const auto& button : buttons)
            if (button.edge != KeyEdge::Released)
            {
                ++presses;
                CHECK(button.key == InputKey::Hotbar3);
            }
        CHECK(presses == 1);
        const auto& book = current->ecs().get<SkillBookComponent>(h);
        const auto& cast = current->ecs().get<SkillCastComponent>(h);
        REQUIRE(cast.skill != kNoSkill);
        CHECK(book.skills[static_cast<size_t>(cast.skill)].slot == book.hotbar[2]);
        CHECK(cast.nextSkill == kNoSkill);
        CHECK(current->ecs().get<PlayerControlComponent>(h).pending.key == InputKey::None);
        current->tick(emptyFrame(*current));
        CHECK(current->ecs().get<IntentComponent>(h).buttons.empty());
    }
    CHECK(restored.hash() == world.hash());
}

TEST_CASE("Hitstop preserves the latest press serial across held repeats and consumes it once")
{
    auto world = makeWorld();
    freeze(world);
    auto press = inputtest::dirInput(0, InputDirection::Right);
    press.held = InputKey::Hotbar1;
    press.pressed = InputKey::Hotbar1;
    world.tick(inputtest::frameWith(1, press));
    const auto h = hero(world);
    const auto serial = world.ecs().get<PlayerControlComponent>(h).pending.historySerial;
    REQUIRE(serial > 0);
    for (int frame = 0; frame < 40; ++frame)
        world.tick(emptyFrame(world));
    const auto& control = world.ecs().get<PlayerControlComponent>(h);
    CHECK(control.pending.edge == KeyEdge::Pressed);
    CHECK(control.pending.historySerial == serial);
    CHECK(control.requests.empty());
    world.ecs().get<PauseComponent>(h).freezeMs = {};
    world.tick(emptyFrame(world));
    const auto& buttons = world.ecs().get<IntentComponent>(h).buttons;
    REQUIRE(buttons.size() == 1);
    CHECK(buttons[0].key == InputKey::Hotbar1);
    CHECK(buttons[0].edge == KeyEdge::Pressed);
    CHECK(buttons[0].historySerial == serial);
}

TEST_CASE("Hitstop Held of another key does not overwrite a newer Pressed")
{
    auto world = makeWorld();
    freeze(world);
    auto hold1 = inputtest::dirInput(0, InputDirection::Neutral);
    hold1.held = InputKey::Hotbar1;
    hold1.pressed = InputKey::Hotbar1;
    world.tick(inputtest::frameWith(1, hold1));
    const auto h = hero(world);
    CHECK(world.ecs().get<PlayerControlComponent>(h).pending.key == InputKey::Hotbar1);
    CHECK(world.ecs().get<PlayerControlComponent>(h).pending.edge == KeyEdge::Pressed);

    world.tick(inputtest::frameWith(2, unchangedInput(hold1)));
    CHECK(world.ecs().get<PlayerControlComponent>(h).pending.key == InputKey::Hotbar1);
    CHECK(world.ecs().get<PlayerControlComponent>(h).pending.edge == KeyEdge::Pressed);

    auto press3 = unchangedInput(hold1);
    press3.held |= InputKey::Hotbar3;
    press3.pressed = InputKey::Hotbar3;
    world.tick(inputtest::frameWith(3, press3));
    const auto serial = world.ecs().get<PlayerControlComponent>(h).pending.historySerial;
    CHECK(world.ecs().get<PlayerControlComponent>(h).pending.key == InputKey::Hotbar3);
    CHECK(world.ecs().get<PlayerControlComponent>(h).pending.edge == KeyEdge::Pressed);
    REQUIRE(serial > 0);

    world.tick(inputtest::frameWith(4, unchangedInput(press3)));
    const auto& frozen = world.ecs().get<PlayerControlComponent>(h);
    CHECK(frozen.pending.key == InputKey::Hotbar3);
    CHECK(frozen.pending.edge == KeyEdge::Pressed);
    CHECK(frozen.pending.historySerial == serial);

    world.ecs().get<PauseComponent>(h).freezeMs = {};
    world.tick(inputtest::frameWith(5, unchangedInput(press3)));
    const auto& buttons = world.ecs().get<IntentComponent>(h).buttons;
    bool pressed3 = false;
    for (const auto& button : buttons)
        if (button.key == InputKey::Hotbar3 && button.edge == KeyEdge::Pressed)
            pressed3 = true;
    CHECK(pressed3);
    const auto& book = world.ecs().get<SkillBookComponent>(h);
    const auto& cast = world.ecs().get<SkillCastComponent>(h);
    REQUIRE(cast.skill != kNoSkill);
    CHECK(book.skills[static_cast<size_t>(cast.skill)].slot == book.hotbar[2]);
    CHECK(world.ecs().get<PlayerControlComponent>(h).pending.key == InputKey::None);

    auto release3 = unchangedInput(press3);
    release3.held &= ~InputKey::Hotbar3;
    release3.released = InputKey::Hotbar3;
    world.tick(inputtest::frameWith(6, release3));
    const auto& afterRelease = world.ecs().get<IntentComponent>(h).buttons;
    bool released3 = false;
    for (const auto& button : afterRelease)
        if (button.key == InputKey::Hotbar3 && button.edge == KeyEdge::Released)
            released3 = true;
    CHECK(released3);
}

TEST_CASE("Losing control on thaw forwards buffered releases before live releases and drops the press")
{
    auto world = makeWorld();
    const auto h = hero(world);
    freeze(world);
    auto input = inputtest::tapInput(0, InputKey::Hotbar3, InputDirection::Right);
    input.pressed |= InputKey::Hotbar1;
    input.held = InputKey::Hotbar1;
    REQUIRE(world.tick(inputtest::frameWith(1, input)));
    const auto& control = world.ecs().get<PlayerControlComponent>(h);
    REQUIRE(control.pending.key == InputKey::Hotbar3);
    REQUIRE(control.pending.edge == KeyEdge::Pressed);
    REQUIRE(control.pendingReleases == InputKey::Hotbar3);
    REQUIRE(control.pendingDirection);

    world.ecs().get<PauseComponent>(h).freezeMs = {};
    auto& flags = world.ecs().get<StatusFlagsComponent>(h);
    flags.add(ExtraState::Stun);
    auto release = inputtest::dirInput(0, InputDirection::Neutral);
    release.released = InputKey::Hotbar1;
    REQUIRE(world.tick(inputtest::frameWith(2, release)));
    const auto& buttons = world.ecs().get<IntentComponent>(h).buttons;
    REQUIRE(buttons.size() == 2);
    CHECK(buttons[0].key == InputKey::Hotbar3);
    CHECK(buttons[0].edge == KeyEdge::Released);
    CHECK(buttons[1].key == InputKey::Hotbar1);
    CHECK(buttons[1].edge == KeyEdge::Released);
    CHECK(control.requests.empty());
    CHECK(control.pending.key == InputKey::None);
    CHECK(control.pendingReleases == InputKey::None);
    CHECK_FALSE(control.pendingDirection);

    flags.remove(ExtraState::Stun);
    REQUIRE(world.tick(emptyFrame(world)));
    CHECK(buttons.empty());
    CHECK(world.ecs().get<SkillCastComponent>(h).skill == kNoSkill);
}

TEST_CASE("PlayerInputState: late direction steps do not repeat held keys or advance attack time")
{
    auto world = makeWorld();
    auto held = inputtest::dirInput(0, InputDirection::Neutral);
    held.held = InputKey::Attack | InputKey::Hotbar1;
    held.pressed = held.held;
    world.tick(inputtest::frameWith(1, held));
    auto& state = world.ecs().get<PlayerInputStateComponent>(hero(world));
    state.attackHeldFrames = 5;
    auto input = unchangedInput(held);
    for (uint32_t i = 0; i < kMaxLateCarryFrames; ++i)
        input.lateSteps.push_back({i % 2 == 0 ? InputDirection::Down : InputDirection::Right,
                                   InputKey::None, InputKey::None});
    input.direction = InputDirection::Right;
    world.tick(inputtest::frameWith(2, input));
    const auto& buttons = world.ecs().get<IntentComponent>(hero(world)).buttons;
    CHECK(countKey(buttons, InputKey::Hotbar1) == 1);
    CHECK(countKey(buttons, InputKey::Attack) == 0);
    CHECK(state.attackHeldFrames == 0);
    world.tick(emptyFrame(world));
    CHECK(countKey(buttons, InputKey::Hotbar1) == 1);
    CHECK(countKey(buttons, InputKey::Attack) == 1);
    CHECK(state.attackHeldFrames == 1);
}

TEST_CASE("Input history wrap preserves ordered late-step serials across restore")
{
    auto world = makeWorld();
    freeze(world);
    const InputKey orderedKeys[] = {
        InputKey::Attack, InputKey::Jump, InputKey::Skill, InputKey::Dodge, InputKey::Crazy, InputKey::Awaken,
        InputKey::Artifact1, InputKey::Artifact2,
        InputKey::Hotbar1, InputKey::Hotbar2, InputKey::Hotbar3, InputKey::Hotbar4, InputKey::Hotbar5, InputKey::Hotbar6,
        InputKey::Hotbar7, InputKey::Hotbar8, InputKey::Hotbar9, InputKey::Hotbar10, InputKey::Hotbar11, InputKey::Hotbar12,
        InputKey::Hotbar13, InputKey::Hotbar14, InputKey::Hotbar15, InputKey::Hotbar16,
    };
    InputKeyMask allKeys = InputKey::None;
    for (const auto key : orderedKeys)
        allKeys |= key;
    auto input = inputtest::tapInput(0, InputKey::Attack | InputKey::Hotbar16, InputDirection::Right);
    input.lateSteps = {{InputDirection::Down, allKeys, allKeys},
                       {InputDirection::Up, InputKey::Skill, InputKey::Skill}};

    // 独立的完整时间线保留跨帧事实，断言只读取真实世界产生的环形历史。
    std::vector<InputHistoryEntry> expected;
    const auto recordFrame = [&](uint64_t frame, int32_t facing) {
        expected.push_back({frame, InputDirection::Down, InputKey::None, facing});
        for (const auto key : orderedKeys)
            expected.push_back({frame, InputDirection::Down, key, facing});
        expected.push_back({frame, InputDirection::Up, InputKey::None, facing});
        expected.push_back({frame, InputDirection::Up, InputKey::Skill, facing});
        expected.push_back({frame, InputDirection::Right, InputKey::None, facing});
        expected.push_back({frame, InputDirection::Right, InputKey::Attack, facing});
        expected.push_back({frame, InputDirection::Right, InputKey::Hotbar16, facing});
    };
    const auto checkHistory = [&](World& current) {
        const auto h = hero(current);
        const auto& state = current.ecs().get<PlayerInputStateComponent>(h);
        REQUIRE(state.historyCount == kInputHistoryCapacity);
        CHECK(state.nextHistorySerial == expected.size() + 1);
        CHECK(state.historyHead == expected.size() % kInputHistoryCapacity);
        CHECK(state.direction == InputDirection::Right);
        CHECK(state.held == InputKey::None);
        const size_t first = expected.size() - kInputHistoryCapacity;
        for (uint32_t offset = 0; offset < kInputHistoryCapacity; ++offset)
        {
            const auto& actual = state.history[(state.historyHead + offset) % kInputHistoryCapacity];
            const auto& entry = expected[first + offset];
            CHECK(actual.frame == entry.frame);
            CHECK(actual.direction == entry.direction);
            CHECK(actual.key == entry.key);
            CHECK(actual.facing == entry.facing);
            CHECK(state.nextHistorySerial - state.historyCount + offset == first + offset + 1);
        }
        // 主体的最后一个按下请求必须指向绕回后仍单调递增的历史序号。
        const auto& pending = current.ecs().get<PlayerControlComponent>(h).pending;
        CHECK(pending.key == InputKey::Hotbar16);
        CHECK(pending.edge == KeyEdge::Pressed);
        CHECK(pending.historySerial == expected.size());
    };

    for (uint64_t frame = 1; frame <= 2; ++frame)
    {
        const int32_t facing = frame == 1 ? -1 : 1;
        world.ecs().get<TransformComponent>(hero(world)).towardX = facing;
        world.tick(inputtest::frameWith(frame, input));
        recordFrame(frame, facing);
    }
    REQUIRE(expected.size() == 60);
    checkHistory(world);
    ByteBuffer bytes;
    world.serialize(bytes);
    bytes.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(bytes));
    CHECK(restored.hash() == world.hash());
    checkHistory(restored);
    for (uint64_t frame = 3; frame <= 4; ++frame)
    {
        const int32_t facing = frame == 3 ? -1 : 1;
        const auto next = inputtest::frameWith(frame, input);
        for (auto* current : {&world, &restored})
        {
            current->ecs().get<TransformComponent>(hero(*current)).towardX = facing;
            current->tick(next);
        }
        recordFrame(frame, facing);
        checkHistory(world);
        checkHistory(restored);
        CHECK(restored.hash() == world.hash());
    }
}

TEST_CASE("PlayerInputState: tap requests once plus a release edge, direction requests only on change")
{
    World world = makeWorld();
    world.tick(inputtest::frameWith(1, inputtest::tapInput(0, InputKey::Dodge, InputDirection::Right)));
    const auto& intent = world.ecs().get<IntentComponent>(hero(world));
    REQUIRE(intent.buttons.size() == 2);
    CHECK(intent.buttons[0].key == InputKey::Dodge);
    CHECK(intent.buttons[0].edge == KeyEdge::Pressed);
    CHECK(intent.buttons[1].key == InputKey::Dodge);
    CHECK(intent.buttons[1].edge == KeyEdge::Released);
    CHECK(intent.move.quadrant == aimOf(InputDirection::Right).quadrant);
    world.tick(inputtest::frameWith(2, inputtest::dirInput(0, InputDirection::Right)));
    CHECK(intent.buttons.empty());
    world.tick(emptyFrame(world));
    world.tick(inputtest::frameWith(4, inputtest::dirInput(0, InputDirection::Neutral)));
    CHECK(intent.buttons.empty());
    CHECK(intent.move.mode == MoveMode::Stop);
}

TEST_CASE("Level movement: a direction held through control loss resumes running")
{
    World world  = makeWorld();
    const auto h = hero(world);
    world.ecs().get<StatusFlagsComponent>(h).add(ExtraState::Stun);
    world.tick(inputtest::frameWith(1, inputtest::dirInput(0, InputDirection::Right)));
    world.ecs().get<StatusFlagsComponent>(h).remove(ExtraState::Stun);
    world.tick(emptyFrame(world));
    // 电平语义：硬直中按下的方向不需要重按，恢复控制后移动意图即为当前按住的方向。
    CHECK(world.ecs().get<IntentComponent>(h).move.mode == MoveMode::Run);
    for (int i = 0; i < 10; ++i)
        world.tick(emptyFrame(world));
    CHECK(world.ecs().get<RoleStateComponent>(h).state == RoleStateId::Run);
    CHECK(world.ecs().get<PlayerInputStateComponent>(h).direction == InputDirection::Right);
}

TEST_CASE("Default click run mode keeps held movement running")
{
    World world = makeWorld();
    const auto h = hero(world);
    world.tick(inputtest::frameWith(1, inputtest::dirInput(0, InputDirection::Right)));
    CHECK(world.ecs().get<PlayerControlComponent>(h).clickMode == ClickRunMode::Run);
    CHECK(world.ecs().get<IntentComponent>(h).move.mode == MoveMode::Run);
}

TEST_CASE("WalkThenRun latches a same-side Neutral re-press within 400ms")
{
    World world = makeWorld(false, ClickRunMode::WalkThenRun);
    const auto h = hero(world);
    world.tick(inputtest::frameWith(1, inputtest::dirInput(0, InputDirection::Right)));
    auto& state = world.ecs().get<PlayerInputStateComponent>(h);
    CHECK_FALSE(state.inRunning);
    CHECK(world.ecs().get<IntentComponent>(h).move.mode == MoveMode::Walk);
    world.tick(inputtest::frameWith(2, inputtest::dirInput(0, InputDirection::Neutral)));
    CHECK_FALSE(state.inRunning);
    CHECK(state.moveIntervalMs > Fixed{});
    world.tick(inputtest::frameWith(3, inputtest::dirInput(0, InputDirection::Right)));
    CHECK(state.inRunning);
    CHECK(world.ecs().get<IntentComponent>(h).move.mode == MoveMode::Run);
}

TEST_CASE("WalkThenRun opposite-side Neutral re-press within the interval stays walking")
{
    World world = makeWorld(false, ClickRunMode::WalkThenRun);
    const auto h = hero(world);
    world.tick(inputtest::frameWith(1, inputtest::dirInput(0, InputDirection::Right)));
    const auto& state = world.ecs().get<PlayerInputStateComponent>(h);
    REQUIRE_FALSE(state.inRunning);
    CHECK(world.ecs().get<IntentComponent>(h).move.mode == MoveMode::Walk);
    world.tick(inputtest::frameWith(2, inputtest::dirInput(0, InputDirection::Neutral)));
    REQUIRE_FALSE(state.inRunning);
    REQUIRE(state.moveIntervalMs > world.ecs().singleton<WorldClock>().dtMs);
    REQUIRE(state.lastMoveSide == 1);
    world.tick(inputtest::frameWith(3, inputtest::dirInput(0, InputDirection::Left)));
    CHECK(state.direction == InputDirection::Left);
    CHECK_FALSE(state.inRunning);
    CHECK(world.ecs().get<IntentComponent>(h).move.mode == MoveMode::Walk);
}

TEST_CASE("WalkThenRun preserves the latch on an opposite-side direction change")
{
    World world = makeWorld(false, ClickRunMode::WalkThenRun);
    const auto h = hero(world);
    auto& state = world.ecs().get<PlayerInputStateComponent>(h);
    state.inRunning = true;
    state.moveIntervalMs = Fixed::fromInt(300);
    state.lastMoveSide = 1;
    world.tick(inputtest::frameWith(1, inputtest::dirInput(0, InputDirection::Left)));
    CHECK(state.inRunning);
    CHECK(world.ecs().get<IntentComponent>(h).move.mode == MoveMode::Run);
}

TEST_CASE("WalkThenRun Neutral clears the latch but keeps the interval")
{
    World world = makeWorld(false, ClickRunMode::WalkThenRun);
    const auto h = hero(world);
    auto& state = world.ecs().get<PlayerInputStateComponent>(h);
    state.inRunning = true;
    state.moveIntervalMs = Fixed::fromInt(300);
    world.tick(inputtest::frameWith(1, inputtest::dirInput(0, InputDirection::Neutral)));
    CHECK_FALSE(state.inRunning);
    CHECK(state.moveIntervalMs < Fixed::fromInt(300));
    CHECK(state.moveIntervalMs > Fixed{});
}

TEST_CASE("WalkThenRun partial 8-way direction change does not reset the timer")
{
    World world = makeWorld(false, ClickRunMode::WalkThenRun);
    const auto h = hero(world);
    world.tick(inputtest::frameWith(1, inputtest::dirInput(0, InputDirection::Right)));
    const auto interval = world.ecs().get<PlayerInputStateComponent>(h).moveIntervalMs;
    world.tick(inputtest::frameWith(2, inputtest::dirInput(0, InputDirection::UpRight)));
    auto& state = world.ecs().get<PlayerInputStateComponent>(h);
    CHECK(state.moveIntervalMs < interval);
    CHECK(state.lastMoveSide == 1);
    CHECK_FALSE(state.inRunning);
}

TEST_CASE("WalkThenRun exact timer expiry leaves the next start walking")
{
    World world = makeWorld(false, ClickRunMode::WalkThenRun);
    const auto h = hero(world);
    auto& state = world.ecs().get<PlayerInputStateComponent>(h);
    state.lastMoveSide = 1;
    state.moveIntervalMs = Fixed::fromInt(400);
    for (uint64_t frame = 1; frame <= 12; ++frame)
        world.tick(FrameInput{frame, {}, {}, {}});
    CHECK(state.moveIntervalMs > Fixed{});
    world.tick(FrameInput{13, {}, {}, {}});
    REQUIRE(state.moveIntervalMs == Fixed{});
    world.tick(inputtest::frameWith(14, inputtest::dirInput(0, InputDirection::Right)));
    CHECK_FALSE(state.inRunning);
    CHECK(world.ecs().get<IntentComponent>(h).move.mode == MoveMode::Walk);
}

TEST_CASE("WalkThenRun attack press clears the latch without resetting the interval")
{
    World world = makeWorld(false, ClickRunMode::WalkThenRun);
    const auto h = hero(world);
    auto& state = world.ecs().get<PlayerInputStateComponent>(h);
    state.inRunning = true;
    state.moveIntervalMs = Fixed::fromInt(300);
    state.direction = InputDirection::Right;
    auto attack = inputtest::dirInput(0, InputDirection::Right);
    attack.pressed = InputKey::Attack;
    attack.released = InputKey::Attack;
    world.tick(inputtest::frameWith(1, attack));
    CHECK_FALSE(state.inRunning);
    CHECK(state.moveIntervalMs < Fixed::fromInt(300));
    CHECK(state.moveIntervalMs > Fixed{});
}

TEST_CASE("Input movement interval decrements once for a world tick with late steps")
{
    World world = makeWorld();
    const auto h = hero(world);
    auto& state = world.ecs().get<PlayerInputStateComponent>(h);
    state.moveIntervalMs = Fixed::fromInt(400);
    state.direction = InputDirection::Right;
    PlayerInput input = inputtest::dirInput(0, InputDirection::Right);
    input.lateSteps = {{InputDirection::Down, InputKey::None, InputKey::None},
                       {InputDirection::Up, InputKey::None, InputKey::None}};
    world.tick(inputtest::frameWith(1, input));
    CHECK(state.moveIntervalMs == Fixed::fromRaw(Fixed::fromInt(400).raw - kLogicDtMs.raw));
}

TEST_CASE("Input movement interval decrements during warning and entity pause")
{
    World world = makeWorld();
    const auto h = hero(world);
    auto& state = world.ecs().get<PlayerInputStateComponent>(h);
    state.moveIntervalMs = Fixed::fromInt(400);
    auto& warning = world.ecs().singleton<mugen::sim::RoomState>().warning;
    warning.phase = BossWarningPhase::BossBlocking;
    warning.startFrame = world.frame();
    warning.durationFrames = 2;
    world.ecs().get<PauseComponent>(h).freezeMs = Fixed::fromInt(1000);
    world.tick(FrameInput{1, {}, {}, {}});
    CHECK(state.moveIntervalMs == Fixed::fromRaw(Fixed::fromInt(400).raw - kLogicDtMs.raw));
}

TEST_CASE("PlayerInputState: attack while running resolves to the sprint slot")
{
    World world  = makeWorld();
    const auto h = hero(world);
    for (uint64_t frame = 1; frame <= 10; ++frame)
        world.tick(inputtest::frameWith(frame, inputtest::dirInput(0, InputDirection::Right)));
    REQUIRE(world.ecs().get<RoleStateComponent>(h).state == RoleStateId::Run);
    world.tick(inputtest::frameWith(11, inputtest::tapInput(0, InputKey::Attack, InputDirection::Right)));
    const auto& cast = world.ecs().get<SkillCastComponent>(h);
    const auto& book = world.ecs().get<SkillBookComponent>(h);
    REQUIRE(cast.skill != kNoSkill);
    CHECK(book.entries[static_cast<size_t>(book.skills[static_cast<size_t>(cast.skill)].slot)] == basicActionKey(conf::EnumBasicAction::Sprint));
}

TEST_CASE("PlayerInputState: PVP rejects pvpForbidden leaves, allows others")
{
    World world = makeWorld(true);
    const auto h = hero(world);
    const auto& book = world.ecs().get<SkillBookComponent>(h);
    const mugen::conf::SkillLeafId leafId = book.skills[static_cast<size_t>(book.find(book.entries[static_cast<size_t>(book.hotbar[5])], 1))].leafId;
    REQUIRE(conf::Config::instance().getById<conf::SkillLeafConfig>(leafId).pvpForbidden);
    world.tick(inputtest::frameWith(1, inputtest::tapInput(0, InputKey::Hotbar6)));
    CHECK(world.ecs().get<SkillCastComponent>(h).skill == kNoSkill);
    world.tick(inputtest::frameWith(2, inputtest::tapInput(0, InputKey::Hotbar5)));
    CHECK(world.ecs().get<SkillCastComponent>(h).skill != kNoSkill);
}

TEST_CASE("PlayerInputState is part of the snapshot and hash")
{
    World world = makeWorld();
    freeze(world);
    auto& inputState = world.ecs().get<PlayerInputStateComponent>(hero(world));
    inputState.moveIntervalMs = Fixed::fromInt(275);
    inputState.lastMoveSide = -1;
    inputState.inRunning = true;
    world.tick(emptyFrame(world));
    World other = world.clone();
    PlayerInput hold = inputtest::dirInput(0, InputDirection::Neutral);
    hold.held        = InputKey::Jump;
    hold.pressed     = InputKey::Jump;
    world.tick(inputtest::frameWith(world.frame() + 1, hold));
    FrameInput empty;
    empty.frame = other.frame() + 1;
    other.tick(empty);
    CHECK(world.hash() != other.hash());

    ByteBuffer buffer;
    world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    CHECK(restored.hash() == world.hash());
    CHECK(restored.ecs().get<PlayerInputStateComponent>(hero(restored)).held == InputKey::Jump);
    CHECK(restored.ecs().get<PlayerInputStateComponent>(hero(restored)).moveIntervalMs ==
          world.ecs().get<PlayerInputStateComponent>(hero(world)).moveIntervalMs);
    CHECK(restored.ecs().get<PlayerInputStateComponent>(hero(restored)).lastMoveSide ==
          world.ecs().get<PlayerInputStateComponent>(hero(world)).lastMoveSide);
    CHECK(restored.ecs().get<PlayerInputStateComponent>(hero(restored)).inRunning ==
          world.ecs().get<PlayerInputStateComponent>(hero(world)).inRunning);
    for (int i = 0; i < 5; ++i)
    {
        world.tick(emptyFrame(world));
        restored.tick(emptyFrame(restored));
        CHECK(restored.hash() == world.hash());
    }
}

TEST_CASE("Replay version is 26")
{
    CHECK(kReplayVersion == 26);
}

TEST_CASE("InputSampler resetBaseline retains physical keys and discards disconnected edges")
{
    InputSampler sampler;
    sampler.setDirectionKey(DirectionKey::Right, true);
    sampler.setKey(InputKey::Attack, true);
    sampler.sample(0);
    sampler.setKey(InputKey::Skill, true);
    sampler.setKey(InputKey::Skill, false);
    sampler.resetBaseline(InputDirection::Neutral, InputKey::None);
    REQUIRE(sampler.hasChange());
    const auto input = sampler.sample(0);
    CHECK(input.direction == InputDirection::Right);
    CHECK(input.held == InputKey::Attack);
    CHECK(input.pressed == InputKey::Attack);
    CHECK(input.released == InputKey::None);
    CHECK_FALSE(sampler.hasChange());

    sampler.resetBaseline(InputDirection::Right, InputKey::Attack | InputKey::Jump);
    REQUIRE(sampler.hasChange());
    CHECK(sampler.sample(0).released == InputKey::Jump);
    sampler.resetBaseline(InputDirection::Right, InputKey::Attack);
    CHECK_FALSE(sampler.hasChange());
}

TEST_CASE("InputSampler releaseAll emits Neutral and released edges for previously held keys")
{
    InputSampler sampler;
    sampler.setDirectionKey(DirectionKey::Right, true);
    sampler.setKey(InputKey::Attack, true);
    sampler.setKey(InputKey::Jump, true);
    sampler.sample(0);
    sampler.releaseAll();
    REQUIRE(sampler.hasChange());
    const auto input = sampler.sample(0);
    CHECK(input.direction == InputDirection::Neutral);
    CHECK(input.held == InputKey::None);
    CHECK(input.released == (InputKey::Attack | InputKey::Jump));
    CHECK(input.pressed == InputKey::None);
    CHECK_FALSE(sampler.isDirectionKeyDown(DirectionKey::Right));
    CHECK_FALSE(sampler.hasChange());
}

TEST_CASE("InputSampler aggregates keyboard and touch sources")
{
    InputSampler sampler;
    sampler.setKey(InputKey::Attack, true, InputSource::Keyboard, 1);
    sampler.setKey(InputKey::Attack, true, InputSource::Touch);
    auto input = sampler.sample(0);
    CHECK(input.held == InputKey::Attack);
    CHECK(input.pressed == InputKey::Attack);
    CHECK(input.released == InputKey::None);
    sampler.setKey(InputKey::Attack, false, InputSource::Touch);
    CHECK_FALSE(sampler.hasChange());
    sampler.setKey(InputKey::Attack, false, InputSource::Keyboard, 1);
    input = sampler.sample(0);
    CHECK(input.held == InputKey::None);
    CHECK(input.released == InputKey::Attack);
}

TEST_CASE("InputSampler aggregates multiple keyboard physical keys for one logical key")
{
    InputSampler sampler;
    sampler.setKey(InputKey::Attack, true, InputSource::Keyboard, 10);
    sampler.setKey(InputKey::Attack, true, InputSource::Keyboard, 20);
    sampler.sample(0);
    sampler.setKey(InputKey::Attack, false, InputSource::Keyboard, 10);
    CHECK_FALSE(sampler.hasChange());
    sampler.setKey(InputKey::Attack, false, InputSource::Keyboard, 20);
    const auto input = sampler.sample(0);
    CHECK(input.held == InputKey::None);
    CHECK(input.released == InputKey::Attack);
}

TEST_CASE("InputSampler aggregates keyboard and touch direction keys")
{
    InputSampler sampler;
    sampler.setDirectionKey(DirectionKey::Right, true, InputSource::Keyboard, 1);
    sampler.setDirectionKey(DirectionKey::Right, true, InputSource::Touch);
    CHECK(sampler.direction() == InputDirection::Right);
    sampler.setDirectionKey(DirectionKey::Right, false, InputSource::Touch);
    CHECK(sampler.direction() == InputDirection::Right);
    sampler.setDirectionKey(DirectionKey::Right, false, InputSource::Keyboard, 1);
    CHECK(sampler.direction() == InputDirection::Neutral);
}

TEST_CASE("Input codec rejects invalid late steps without replacing the destination")
{
    PlayerInput input;
    input.direction = InputDirection::Right;
    input.lateSteps = {{InputDirection::Down, InputKey::None, InputKey::None},
                       {InputDirection::Right, InputKey::Skill, InputKey::Skill}};
    PlayerInput output;
    REQUIRE(net::decodePlayerInput(net::encodePlayerInput(input), output));
    CHECK(output.lateSteps == input.lateSteps);
    const auto valid = input;
    SUBCASE("too many") { input.lateSteps.resize(kMaxLateCarryFrames + 1); }
    SUBCASE("direction") { input.lateSteps[0].direction = static_cast<InputDirection>(9); }
    SUBCASE("unknown press") { input.lateSteps[0].pressed = static_cast<InputKey>(1u << 31); }
    SUBCASE("unknown release") { input.lateSteps[0].released = static_cast<InputKey>(1u << 24); }
    SUBCASE("press inconsistent with final held") { input.lateSteps[1].released = InputKey::None; }
    SUBCASE("release inconsistent with final held")
    {
        input.held = InputKey::Skill;
        input.lateSteps[1].pressed = InputKey::None;
    }
    SUBCASE("press on already held key")
    {
        input.held = InputKey::Skill;
        input.lateSteps = {{InputDirection::Down, InputKey::Skill, InputKey::None},
                           {InputDirection::Right, InputKey::Skill, InputKey::None}};
    }
    SUBCASE("release on already released key")
    {
        input.lateSteps = {{InputDirection::Down, InputKey::None, InputKey::Skill},
                           {InputDirection::Right, InputKey::None, InputKey::Skill}};
    }
    CHECK_FALSE(isValidPlayerInput(input));
    CHECK_FALSE(net::decodePlayerInput(net::encodePlayerInput(input), output));
    CHECK(output.lateSteps == valid.lateSteps);
    FrameInput frameOut;
    CHECK_FALSE(net::decodeFrameInput(net::encodeFrameInput(inputtest::frameWith(1, input)), frameOut));
}

TEST_CASE("Input steps validate and replay forward from the previous applied held state")
{
    InputStep press{InputDirection::Right, InputKey::Attack, InputKey::None};
    InputStep release{InputDirection::Right, InputKey::None, InputKey::Attack};
    CHECK(isValidInputStep(press, InputKey::None));
    CHECK_FALSE(isValidInputStep(press, InputKey::Attack));
    CHECK(isValidInputStep(release, InputKey::Attack));
    CHECK_FALSE(isValidInputStep(release, InputKey::None));
    auto world = makeWorld();
    auto hold = inputtest::dirInput(0, InputDirection::Right);
    hold.held = InputKey::Attack;
    hold.pressed = InputKey::Attack;
    world.tick(inputtest::frameWith(1, hold));
    auto repeat = unchangedInput(hold);
    repeat.lateSteps = {{InputDirection::Down, InputKey::Attack, InputKey::Attack},
                        {InputDirection::Right, InputKey::Attack, InputKey::Attack}};
    CHECK(isValidPlayerInput(repeat, InputKey::Attack));
    world.tick(inputtest::frameWith(2, repeat));
    const auto& state = world.ecs().get<PlayerInputStateComponent>(hero(world));
    CHECK(state.held == InputKey::Attack);
    size_t presses = 0;
    size_t releases = 0;
    for (const auto& request : world.ecs().get<IntentComponent>(hero(world)).buttons)
    {
        if (request.key == InputKey::Attack && request.edge == KeyEdge::Pressed)
            ++presses;
        if (request.key == InputKey::Attack && request.edge == KeyEdge::Released)
            ++releases;
    }
    CHECK(presses == 2);
    CHECK(releases == 2);
    // 同帧迟到按下不额外触发 Held，主体只把重置后的相位推进一次。
    CHECK(countKey(world.ecs().get<IntentComponent>(hero(world)).buttons, InputKey::Attack) == 4);
    CHECK(state.attackHeldFrames == 1);
}

TEST_CASE("Replay round-trips ordered late steps and reproduces the world hash")
{
    auto world = makeWorld();
    auto replayWorld = world.clone();
    PlayerInput input;
    input.direction = InputDirection::Right;
    input.held = InputKey::Attack;
    input.lateSteps = {{InputDirection::Down, InputKey::Attack, InputKey::None},
                       {InputDirection::Right, InputKey::None, InputKey::Attack},
                       {InputDirection::Right, InputKey::Attack, InputKey::None}};
    Replay replay;
    replay.configSchemaHash = 123;
    replay.frames = {inputtest::frameWith(1, input)};
    world.tick(replay.frames[0]);
    replay.finalWorldHash = world.hash();
    ByteBuffer bytes;
    replay.serialize(bytes);
    bytes.resetPosition();
    Replay decoded;
    std::string error;
    REQUIRE(decoded.deserialize(bytes, 123, error));
    REQUIRE(decoded.frames.size() == 1);
    CHECK(decoded.frames[0].players[0].lateSteps == input.lateSteps);
    replayWorld.tick(decoded.frames[0]);
    CHECK(replayWorld.hash() == replay.finalWorldHash);
}
