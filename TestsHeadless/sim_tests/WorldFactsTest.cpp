#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/view/HudView.h"
#include "mugen/sim/view/WorldFacts.h"

#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 旧公开入口以及私有指针均不能由普通消费者访问。
template <class T>
concept HasPublicInput = requires(T& world) { world.input(); };
template <class T>
concept HasPublicInputPointer = requires(T& world) { world.m_input; };
template <class T>
concept CanMutateTickFacts = requires(T& world) { view::readTickInput(world).players.clear(); };

static_assert(!HasPublicInput<World> && !HasPublicInput<const World>);
static_assert(!HasPublicInputPointer<World> && !HasPublicInputPointer<const World>);
static_assert(!CanMutateTickFacts<World> && !CanMutateTickFacts<const World>);
static_assert(std::is_same_v<decltype(&view::readTickInput), const FrameInput& (*)(const World&)>);
static_assert(std::is_same_v<decltype(view::readTickInput(std::declval<World&>())), const FrameInput&>);
static_assert(std::is_same_v<decltype(view::readTickInput(std::declval<const World&>())), const FrameInput&>);

// 真实出生入口确保输入消费者读取已安装的帧，而不是直接运行系统。
World makeWorld()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.seed = 719;
    setup.roomId = 2071501;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.slot = 0;
    player.level = 1;
    player.camp = 2;
    player.isAi = false;
    setup.players.push_back(player);
    World world;
    REQUIRE(bootstrapBattle(world, setup).size() == 1);
    return world;
}

// 比较完整规范字节，避免哈希碰撞掩盖状态差异。
std::vector<uint8_t> bytes(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    return {buffer.data(), buffer.data() + buffer.len()};
}

// 在随机数副本上观察下一次抽样，不推进被查询世界的随机流。
uint64_t nextRandom(const World& world)
{
    auto random = world.ecs().singleton<RngState>().random;
    return random.next();
}

// 将已有待切换队列交给真实故事命令，非首项命令索引也必须保留。
FrameInput storyFrame(World& world)
{
    auto& room = world.ecs().singleton<mugen::sim::RoomState>();
    room.state = mugen::RoomState::Check;
    room.pending = {mugen::RoomState::Process};
    room.paused = false;
    room.returnToTown = false;
    FrameInput input;
    input.frame = world.frame() + 1;
    input.systemCommands = {RemoveParticipantCommand{std::numeric_limits<uint32_t>::max()},
                            StoryBeginCommand{INT64_C(4294967317)}, StoryResumeCommand{}};
    return input;
}
}  // namespace

TEST_CASE("WorldFacts real tick consumes ordered late input and preserves missing-slot state")
{
    auto world = makeWorld();
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    world.ecs().get<PauseComponent>(hero).freezeMs = Fixed::fromInt(1000000);
    const auto before = bytes(world);
    PlayerInput player;
    player.slot = 0;
    player.direction = InputDirection::Right;
    player.held = InputKey::Attack;
    player.pressed = InputKey::Attack;
    player.lateSteps = {{InputDirection::Left, InputKey::Attack, InputKey::None},
                        {InputDirection::Down, InputKey::None, InputKey::Attack}};
    REQUIRE(isValidPlayerInput(player, InputKey::None));
    FrameInput input;
    input.frame = world.frame() + 1;
    input.players.push_back(player);
    world.tick(input);
    const auto& state = world.ecs().get<PlayerInputStateComponent>(hero);
    CHECK(state.direction == InputDirection::Right);
    CHECK(state.held == InputKey::Attack);
    CHECK(state.historyCount >= 3);
    CHECK(state.nextHistorySerial > 1);
    CHECK(bytes(world) != before);
    const auto historyCount = state.historyCount;
    const auto serial = state.nextHistorySerial;
    // 修改上一帧对象不应成为下一帧输入；缺席槽位不重放边沿。
    input.players.clear();
    input.systemCommands = {StoryBeginCommand{17}};
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
    CHECK(state.direction == InputDirection::Right);
    CHECK(state.held == InputKey::Attack);
    CHECK(state.historyCount == historyCount);
    CHECK(state.nextHistorySerial == serial);
}

TEST_CASE("WorldFacts story command reads original index and begin precedes resume")
{
    auto world = makeWorld();
    const auto input = storyFrame(world);
    world.tick(input);
    const auto& room = world.ecs().singleton<mugen::sim::RoomState>();
    CHECK(room.state == mugen::RoomState::StoryDoing);
    REQUIRE(room.pending.size() == 1);
    CHECK(room.pending.front() == mugen::RoomState::Process);
    const auto before = bytes(world);
    const auto random = nextRandom(world);
    for (int i = 0; i < 3; ++i)
        CHECK_FALSE(view::readBattleRoom(std::as_const(world), {}).reviving);
    CHECK(bytes(world) == before);
    CHECK(nextRandom(world) == random);
    world.tick(FrameInput{world.frame() + 1, {}, {StoryResumeCommand{}}, {}});
    CHECK(room.state == mugen::RoomState::Check);
    REQUIRE(room.pending.size() == 1);
    CHECK(room.pending.front() == mugen::RoomState::Process);
}

TEST_CASE("WorldFacts nondefault clone snapshot and continuation preserve bytes and RNG")
{
    auto world = makeWorld();
    world.ecs().singleton<RngState>().random.next();
    world.ecs().singleton<CopyRunState>().portalKeys = 7;
    world.ecs().singleton<CopyRunState>().usedRevives = 2;
    const Entity hero = world.ecs().singleton<PlayerSlots>().entities.at(0);
    world.ecs().get<PauseComponent>(hero).freezeMs = Fixed::fromInt(1000000);
    auto input = storyFrame(world);
    PlayerInput player;
    player.direction = InputDirection::DownLeft;
    player.held = InputKey::Attack;
    player.pressed = InputKey::Attack;
    input.players.push_back(player);
    world.tick(input);
    world.ecs().singleton<mugen::sim::RoomState>().reviving = true;
    world.appendTrace("transient trace");
    world.appendDebug("transient diagnostic");
    world.buffChain().depth = 2;
    world.buffChain().seen = {17, 31};
    const auto saved = bytes(world);
    const auto random = nextRandom(world);
    auto cloned = world.clone();
    ByteBuffer snapshot(saved.data(), static_cast<uint32_t>(saved.size()));
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    CHECK(bytes(cloned) == saved);
    CHECK(bytes(restored) == saved);
    CHECK(nextRandom(cloned) == random);
    CHECK(nextRandom(restored) == random);
    CHECK(view::readBattleRoom(cloned, {}).reviving);
    CHECK(view::readBattleRoom(restored, {}).reviving);
    CHECK(cloned.ecs().get<PlayerInputStateComponent>(hero).direction == InputDirection::DownLeft);
    CHECK(restored.ecs().get<PlayerInputStateComponent>(hero).held == InputKey::Attack);
    CHECK(cloned.traceLines().empty());
    CHECK(cloned.debugLines().empty());
    CHECK(cloned.buffChain().depth == 0);
    CHECK(cloned.buffChain().seen.empty());
    CHECK(restored.traceLines().empty());
    CHECK(restored.debugLines().empty());
    // 非默认持久事实与随机流都必须实际改变快照字节。
    auto changed = world.clone();
    changed.ecs().singleton<CopyRunState>().portalKeys += 1;
    CHECK(bytes(changed) != saved);
    changed = world.clone();
    changed.ecs().singleton<RngState>().random.next();
    CHECK(bytes(changed) != saved);
    CHECK(nextRandom(changed) != random);
    // 三个独立世界继续使用各自新输入，验证旧输入指针不参与恢复。
    input.systemCommands.clear();
    for (int step = 0; step < 4; ++step)
    {
        FrameInput continuation;
        continuation.frame = world.frame() + 1;
        if (step == 0)
            continuation.systemCommands = {StoryResumeCommand{}};
        world.tick(continuation);
        cloned.tick(continuation);
        restored.tick(continuation);
        CHECK(bytes(cloned) == bytes(world));
        CHECK(bytes(restored) == bytes(world));
        CHECK(nextRandom(cloned) == nextRandom(world));
        CHECK(nextRandom(restored) == nextRandom(world));
        CHECK(cloned.hash() == world.hash());
        CHECK(restored.hash() == world.hash());
    }
}
