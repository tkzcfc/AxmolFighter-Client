#include "InputTestSupport.h"
#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "command/CommandCompiler.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/InputTables.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/input/InputTypes.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <algorithm>
#include <array>
#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 确保 headless 场景使用实际配置和骨骼资源。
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

// 创建含一个实际玩家角色的战斗世界。
World makeWorld()
{
    loadAssets();
    WorldSetup setup;
    setup.seed = 31;
    setup.mode = WorldMode::Battle;
    setup.roomId = 2071501;
    setup.aiEnabled = false;
    auto player = mugen::loadout::defaultSetup(
        *mugen::character_class::defaultRoleId(mugen::CharacterClass::kSwordman));
    player.slot = 0;
    player.camp = 2;
    player.isAi = false;
    setup.players.push_back(player);
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

// 读取玩家槽位对应的实际角色。
Entity hero(World& world)
{
    return world.ecs().singleton<PlayerSlots>().entities.at(0);
}

// 在当前帧记录 P10 写入的阻塞期限。
void armWarning(World& world, uint64_t durationFrames)
{
    auto& warning = world.ecs().singleton<mugen::sim::RoomState>().warning;
    warning.phase = BossWarningPhase::BossBlocking;
    warning.startFrame = world.frame();
    warning.durationFrames = durationFrames;
}

// 为单槽玩家构造一帧真实世界输入。
FrameInput frameWithPlayer(uint64_t frame, const PlayerInput& player)
{
    return inputtest::frameWith(frame, player);
}

// 访问配置表供本用例临时替换命令行。
template <typename T>
std::vector<T>& configRows()
{
    return const_cast<std::vector<T>&>(conf::Config::instance().table<T>());
}

// 临时安装单步技能指令，并在用例退出时恢复配置表。
class ScopedSkillCommand
{
public:
    // 保存当前表并安装测试用命令。
    ScopedSkillCommand()
    {
        loadAssets();
        m_original = configRows<conf::battle::CommandDef>();
        auto& rows = configRows<conf::battle::CommandDef>();
        const auto leafId = conf::SkillLeafId{10050};
        std::erase_if(rows, [leafId](const auto& row) { return row.id == leafId; });
        conf::battle::CommandDef command;
        command.id = leafId;
        command.skillId = conf::Config::instance().getById<conf::SkillLeafConfig>(leafId).skillId;
        std::string error;
        REQUIRE(tools::command::compile("<Skill>", command.steps, error));
        rows.push_back(std::move(command));
        std::sort(rows.begin(), rows.end(), [](const auto& left, const auto& right) { return left.id < right.id; });
    }

    // 恢复测试前的命令表。
    ~ScopedSkillCommand() { configRows<conf::battle::CommandDef>() = std::move(m_original); }
    ScopedSkillCommand(const ScopedSkillCommand&) = delete;
    ScopedSkillCommand& operator=(const ScopedSkillCommand&) = delete;

private:
    // 安装测试命令前的配置表。
    std::vector<conf::battle::CommandDef> m_original;
};

// 返回当前施法的技能叶标识；无施法时返回零。
int32_t castLeaf(World& world)
{
    const Entity entity = hero(world);
    const auto& cast = world.ecs().get<SkillCastComponent>(entity);
    if (cast.skill == kNoSkill)
        return 0;
    return static_cast<int32_t>(world.ecs().get<SkillBookComponent>(entity).skills[cast.skill].leafId);
}
}  // namespace

TEST_CASE("Boss warning input: raw state advances while late steps and body edges stay out of gameplay history")
{
    auto world = makeWorld();
    const Entity entity = hero(world);
    auto& state = world.ecs().get<PlayerInputStateComponent>(entity);
    state.held = InputKey::Attack;
    state.attackHeldFrames = 4;
    armWarning(world, 3);

    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    World cloned = world.clone();
    REQUIRE(restored.hash() == world.hash());
    REQUIRE(cloned.hash() == world.hash());

    PlayerInput first = inputtest::dirInput(0, InputDirection::Up);
    first.held = InputKey::Attack;
    first.lateSteps = {{InputDirection::Down, InputKey::Skill, InputKey::None},
                       {InputDirection::Right, InputKey::None, InputKey::Skill},
                       {InputDirection::Up, InputKey::Attack, InputKey::Attack}};
    PlayerInput second = inputtest::dirInput(0, InputDirection::DownLeft);
    second.held = InputKey::Attack;
    second.pressed = InputKey::Dodge;
    second.released = InputKey::Dodge;
    PlayerInput third = inputtest::dirInput(0, InputDirection::Left);
    third.released = InputKey::Attack;

    const std::array<PlayerInput, 3> inputs{first, second, third};
    for (const auto& player : inputs)
    {
        const uint64_t frame = world.frame() + 1;
        const auto input = frameWithPlayer(frame, player);
        world.tick(input);
        restored.tick(input);
        cloned.tick(input);
        CHECK(restored.hash() == world.hash());
        CHECK(cloned.hash() == world.hash());
        CHECK(world.ecs().get<PlayerControlComponent>(entity).requests.empty());
        CHECK(world.ecs().get<IntentComponent>(entity).buttons.empty());
        CHECK(world.ecs().get<PlayerInputStateComponent>(entity).historyCount == 0);
        CHECK(world.ecs().get<PlayerInputStateComponent>(entity).nextHistorySerial == 1);
        if (frame == 1)
            CHECK(world.ecs().get<PlayerInputStateComponent>(entity).attackHeldFrames == 1);
    }

    CHECK(state.direction == InputDirection::Left);
    CHECK(state.held == InputKey::None);
    CHECK(state.attackHeldFrames == 0);
}

TEST_CASE("Boss warning input: attack repeat phase advances and a held key resumes without a new press")
{
    // 默认规则周期为 6；从相位 4 开始，先递增到 5、0，下一帧才发 Held 并递增到 1。
    // 0 帧警告验证普通连发；2/8 帧警告在连发点解锁，3 帧警告应丢弃期间的连发、等到下一周期。
    const std::array<uint32_t, 15> expectedPhases{5, 0, 1, 2, 3, 4, 5, 0, 1, 2, 3, 4, 5, 0, 1};
    for (const uint64_t blockedFrames : {0u, 2u, 3u, 8u})
    {
        CAPTURE(blockedFrames);
        auto world = makeWorld();
        const auto repeatFrames =
            conf::Config::instance().getById<conf::InputRuleConfig>(conf::kInputRuleId).attackRepeatFrames;
        REQUIRE(repeatFrames == 6);
        const Entity entity = hero(world);
        auto& state = world.ecs().get<PlayerInputStateComponent>(entity);
        state.direction = InputDirection::Right;
        state.held = InputKey::Attack | InputKey::Hotbar1;
        state.attackHeldFrames = 4;
        if (blockedFrames != 0)
            armWarning(world, blockedFrames);

        size_t attackRequests = 0;
        size_t hotbarRequests = 0;
        for (uint64_t frame = 1; frame <= expectedPhases.size(); ++frame)
        {
            CAPTURE(frame);
            world.tick(FrameInput{frame, {}, {}, {}});
            const bool blocked = frame <= blockedFrames;
            // 相位在 3、9、15 帧主体之前为零；警告只丢弃请求，不暂停或重置这个周期。
            const size_t expectedAttack = !blocked && (frame == 3 || frame == 9 || frame == 15) ? 1u : 0u;
            const size_t expectedHotbar = blocked ? 0u : 1u;
            const auto& buttons = world.ecs().get<IntentComponent>(entity).buttons;
            const size_t attacks = static_cast<size_t>(
                std::count_if(buttons.begin(), buttons.end(), [](const ButtonIntent& button) {
                    return button.key == InputKey::Attack && button.edge == KeyEdge::Held;
                }));
            const size_t hotbars = static_cast<size_t>(
                std::count_if(buttons.begin(), buttons.end(), [](const ButtonIntent& button) {
                    return button.key == InputKey::Hotbar1 && button.edge == KeyEdge::Held;
                }));
            CHECK(attacks == expectedAttack);
            CHECK(hotbars == expectedHotbar);
            CHECK(buttons.size() == expectedAttack + expectedHotbar);
            for (const auto& button : buttons)
            {
                CHECK(button.edge == KeyEdge::Held);
                CHECK(button.historySerial == 0);
            }
            attackRequests += attacks;
            hotbarRequests += hotbars;
            CHECK(state.attackHeldFrames == expectedPhases[frame - 1]);
            CHECK(state.direction == InputDirection::Right);
            CHECK(state.held == (InputKey::Attack | InputKey::Hotbar1));
            CHECK(state.historyHead == 0);
            CHECK(state.historyCount == 0);
            CHECK(state.nextHistorySerial == 1);
            const auto& control = world.ecs().get<PlayerControlComponent>(entity);
            CHECK(control.requests.empty());
            CHECK(control.pending.key == InputKey::None);
            CHECK(control.pendingReleases == InputKey::None);
            CHECK_FALSE(control.pendingDirection);
            if (frame == blockedFrames + 1)
                CHECK(world.ecs().get<IntentComponent>(entity).move.mode == MoveMode::Run);
        }
        CHECK(attackRequests == (blockedFrames < 3 ? 3u : 2u));
        CHECK(hotbarRequests == expectedPhases.size() - blockedFrames);
    }
}

TEST_CASE("Boss warning input: prewarning hitstop tap and terminal serial survive warning exactly once")
{
    ScopedSkillCommand command;
    auto world = makeWorld();
    const Entity entity = hero(world);
    auto& pause = world.ecs().get<PauseComponent>(entity);
    pause.freezeMs = Fixed::fromInt(100000);
    world.tick(frameWithPlayer(1, inputtest::tapInput(0, InputKey::Skill, InputDirection::Right)));

    auto& control = world.ecs().get<PlayerControlComponent>(entity);
    REQUIRE(control.pending.key == InputKey::Skill);
    REQUIRE(control.pending.edge == KeyEdge::Pressed);
    REQUIRE(control.pending.historySerial == 2);
    REQUIRE(hasAny(control.pendingReleases, InputKey::Skill));
    REQUIRE(control.pendingDirection);
    const auto beforeWarningPending = control.pending;
    const auto beforeWarningReleases = control.pendingReleases;
    const auto beforeWarningDirection = control.pendingDirection;
    pause.freezeMs = {};
    pause.paused = false;
    armWarning(world, 2);

    PlayerInput duringWarning = inputtest::tapInput(0, InputKey::Hotbar3, InputDirection::Left);
    world.tick(frameWithPlayer(2, duringWarning));
    world.tick(FrameInput{3, {}, {}, {}});
    CHECK(control.pending.key == beforeWarningPending.key);
    CHECK(control.pending.edge == beforeWarningPending.edge);
    CHECK(control.pending.historySerial == beforeWarningPending.historySerial);
    CHECK(control.pendingReleases == beforeWarningReleases);
    CHECK(control.pendingDirection == beforeWarningDirection);
    CHECK(world.ecs().get<PlayerInputStateComponent>(entity).nextHistorySerial == 3);
    CHECK(world.ecs().get<PlayerControlComponent>(entity).requests.empty());

    world.tick(FrameInput{4, {}, {}, {}});
    const auto& buttons = world.ecs().get<IntentComponent>(entity).buttons;
    CHECK(std::count_if(buttons.begin(), buttons.end(), [](const ButtonIntent& button) {
              return button.key == InputKey::Skill && button.edge == KeyEdge::Pressed && button.historySerial == 2;
          }) == 1);
    CHECK(std::none_of(buttons.begin(), buttons.end(), [](const ButtonIntent& button) {
        return button.key == InputKey::Hotbar3 && button.edge == KeyEdge::Released;
    }));
    CHECK(castLeaf(world) == 10050);
    CHECK(world.ecs().get<SkillBookComponent>(entity).commandHistoryFloor == 3);
    CHECK(control.pending.key == InputKey::None);
    CHECK(control.pendingReleases == InputKey::None);

    world.tick(FrameInput{5, {}, {}, {}});
    CHECK(std::none_of(world.ecs().get<IntentComponent>(entity).buttons.begin(),
                       world.ecs().get<IntentComponent>(entity).buttons.end(), [](const ButtonIntent& button) {
                           return button.key == InputKey::Skill && button.edge == KeyEdge::Pressed;
                       }));
    CHECK(world.ecs().get<SkillBookComponent>(entity).commandHistoryFloor == 3);
}

TEST_CASE("Boss warning input: ordinary hitstop still owns the bounded request buffer")
{
    auto world = makeWorld();
    const Entity entity = hero(world);
    world.ecs().get<PauseComponent>(entity).freezeMs = Fixed::fromInt(100000);
    world.tick(frameWithPlayer(1, inputtest::tapInput(0, InputKey::Hotbar2)));

    const auto& control = world.ecs().get<PlayerControlComponent>(entity);
    CHECK(control.pending.key == InputKey::Hotbar2);
    CHECK(control.pending.edge == KeyEdge::Pressed);
    CHECK(control.pending.historySerial == 1);
    CHECK(control.requests.empty());
    CHECK(world.ecs().get<PlayerInputStateComponent>(entity).historyCount == 1);
}
