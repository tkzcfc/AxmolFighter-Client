#include "doctest.h"
#include "mugen/sim/town/TownCommands.h"
#include "../support/ContentVfs.h"
#include "ui/town/TownNpcApproach.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/sim/World.h"
#include "mugen/sim/view/WorldView.h"

#include <array>
#include <cstring>

using namespace gameui;
using namespace mugen;
using namespace mugen::sim;

namespace
{
constexpr TownNpcIdentity kNpc{7, 0, 21};
constexpr TownNpcIdentity kOtherNpc{7, 1, 22};
constexpr TownGroundPoint kOrigin{};
constexpr TownGroundPoint kTarget{"100"_fx, {}};
constexpr TownGroundPoint kStep{"10"_fx, "5"_fx};

TownNpcApproachStart request(TownGroundPoint hero = kOrigin, TownGroundPoint target = kTarget, uint64_t frame = 0,
                            TownNpcIdentity identity = kNpc)
{
    return {identity, hero, target, {}, frame};
}

TownNpcApproachStep facts(uint64_t frame, TownGroundPoint hero = kOrigin, TownGroundPoint maxStep = kStep,
                         std::optional<TownNpcIdentity> resolved = kNpc,
                         std::optional<TownNpcIdentity> contact = std::nullopt)
{
    return {frame, hero, maxStep, resolved, contact};
}

InputDirection updateDirection(TownNpcApproach& approach, const TownNpcApproachStep& step)
{
    approach.update(step);
    const auto direction = approach.takeMoveIntent();
    REQUIRE(direction.has_value());
    return *direction;
}

// 构造每种生命周期出口；只向界面类提供值，不移动模拟实体。
uint64_t preparePhase(TownNpcApproach& approach, TownNpcApproachPhase phase)
{
    if (phase == TownNpcApproachPhase::Idle)
        return 100;

    REQUIRE(approach.start(request(kOrigin, kTarget, 100)));
    REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
    switch (phase)
    {
    case TownNpcApproachPhase::Idle:
    case TownNpcApproachPhase::RestartDelay:
        return 100;
    case TownNpcApproachPhase::Approaching:
        approach.update(facts(103));
        return 103;
    case TownNpcApproachPhase::Settling:
        approach.update(facts(103, kOrigin, kStep, kNpc, kNpc));
        return 103;
    case TownNpcApproachPhase::Ready:
        approach.update(facts(103, kOrigin, kStep, kNpc, kNpc));
        approach.update(facts(118));
        return 118;
    case TownNpcApproachPhase::Unreached:
        approach.update(facts(103, kTarget));
        return 103;
    }
    return 100;
}

constexpr std::array kPhases{TownNpcApproachPhase::Idle,        TownNpcApproachPhase::RestartDelay,
                            TownNpcApproachPhase::Approaching, TownNpcApproachPhase::Settling,
                            TownNpcApproachPhase::Ready,       TownNpcApproachPhase::Unreached};

Fixed absFixed(Fixed value)
{
    return value < Fixed{} ? -value : value;
}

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

TownGroundPoint positionOf(const World& world, Entity hero)
{
    const auto movement = view::readTownMovement(world, hero);
    REQUIRE(movement.valid);
    return {movement.position.x, movement.position.z};
}

// 两个轴对齐四边形是有效的投影轮廓；交叠还须通过独立的纵深区间。
bool polygonAndDepthContact(TownGroundPoint hero, TownGroundPoint npc)
{
    const bool polygon = hero.x - "20"_fx < npc.x + "30"_fx && npc.x - "30"_fx < hero.x + "20"_fx &&
                         hero.z < npc.z + "100"_fx && npc.z < hero.z + "80"_fx;
    const bool depth = hero.z - "10"_fx < npc.z + "14"_fx && npc.z - "14"_fx < hero.z + "10"_fx;
    return polygon && depth;
}

// 测试仅经普通 PlayerInput 推进已生成的角色，不写坐标、速度或模拟随机数。
void tickDirection(World& world, InputDirection direction)
{
    FrameInput frame;
    frame.frame = world.frame() + 1;
    PlayerInput player;
    player.direction = direction;
    frame.players.push_back(player);
    world.tick(frame);
}

void checkWorldApproach(TownGroundPoint begin, TownGroundPoint target, int logicStepsPerRender)
{
    World world;
    WorldSetup setup;
    setup.seed   = 831;
    setup.mode   = WorldMode::Town;
    setup.roomId = 41;
    const int32_t roleId = *character_class::defaultRoleId(CharacterClass::kSwordman);
    PlayerSetup player;
    player.slot         = 0;
    player.roleId       = roleId;
    player.level        = 1;
    player.clickRunMode = ClickRunMode::Run;
    setup.players.push_back(player);
    REQUIRE(world.init(setup));
    const Entity hero   = town::spawnTownRole(world, roleId, 1, {begin.x, {}, begin.z}, 1, 0);
    REQUIRE(hero.value != 0);
    const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(roleId);
    const Fixed xStep = (role.velocity * conf::kRunRate) * view::logicDtMs();
    const TownGroundPoint maxStep{xStep, xStep * conf::kZRate};
    REQUIRE(maxStep.x > Fixed{});
    REQUIRE(maxStep.z > Fixed{});

    TownNpcApproach approach;
    auto start = request(begin, target, world.frame());
    start.offset = {"5"_fx, "-5"_fx};
    REQUIRE(approach.start(start));
    REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
    InputDirection composed = InputDirection::Neutral;
    std::optional<uint64_t> contactFrame;
    bool sawCorridor = false;
    bool sawDiagonal = false;
    for (int render = 0; render < 600 && approach.phase() != TownNpcApproachPhase::Ready; ++render)
    {
        for (int logic = 0; logic < logicStepsPerRender && approach.phase() != TownNpcApproachPhase::Ready; ++logic)
        {
            REQUIRE(approach.active());
            const TownGroundPoint before = positionOf(world, hero);
            const auto contact = polygonAndDepthContact(before, target) ? std::optional{kNpc} : std::nullopt;
            approach.update(facts(world.frame(), before, maxStep, kNpc, contact));
            if (const auto move = approach.takeMoveIntent())
                composed = *move;
            if (composed == InputDirection::UpRight || composed == InputDirection::UpLeft ||
                composed == InputDirection::DownRight || composed == InputDirection::DownLeft)
                sawDiagonal = true;
            if (approach.inputLocked())
                CHECK(composed == InputDirection::Neutral);
            tickDirection(world, composed);

            const TownGroundPoint after = positionOf(world, hero);
            // 负数定点乘法可能多出一个最低位，仍只允许一次真实逻辑步。
            CHECK(absFixed(after.x - before.x) <= maxStep.x + Fixed::fromRaw(2));
            CHECK(absFixed(after.z - before.z) <= maxStep.z + Fixed::fromRaw(2));
            if (absFixed(after.z - "150"_fx) <= maxStep.z && absFixed(after.x - begin.x) > "300"_fx &&
                absFixed(after.x - target.x) > "600"_fx)
                sawCorridor = true;

            const auto afterContact = polygonAndDepthContact(after, target) ? std::optional{kNpc} : std::nullopt;
            if (afterContact && !contactFrame)
                contactFrame = world.frame();
            // 逻辑位移后立即处理接触，不能等下一次慢绘制才停止输入。
            approach.update(facts(world.frame(), after, maxStep, kNpc, afterContact));
            if (const auto move = approach.takeMoveIntent())
                composed = *move;
            if (approach.phase() == TownNpcApproachPhase::Settling)
            {
                REQUIRE(contactFrame.has_value());
                CHECK(world.frame() - *contactFrame < 15);
                CHECK(composed == InputDirection::Neutral);
                CHECK_FALSE(approach.takeReady().has_value());
            }
        }
    }
    REQUIRE(approach.phase() == TownNpcApproachPhase::Ready);
    REQUIRE(contactFrame.has_value());
    CHECK(world.frame() == *contactFrame + 15);
    CHECK(approach.takeReady() == kNpc);
    CHECK_FALSE(approach.takeReady().has_value());
    CHECK(composed == InputDirection::Neutral);
    CHECK(sawDiagonal);
    CHECK(sawCorridor == (absFixed(target.x - begin.x) > "600"_fx));
    const TownGroundPoint stopped = positionOf(world, hero);
    for (int frame = 0; frame < 5; ++frame)
        tickDirection(world, InputDirection::Neutral);
    CHECK(positionOf(world, hero) == stopped);
    CHECK_FALSE(view::readTownMovement(world, hero).moving);
}
}  // namespace

TEST_CASE("TownNpcApproach restart is exactly three 30Hz frames despite repeated render samples")
{
    TownNpcApproach approach;
    CHECK(approach.phase() == TownNpcApproachPhase::Idle);
    CHECK_FALSE(approach.active());
    CHECK_FALSE(approach.selected().has_value());
    CHECK_FALSE(approach.takeMoveIntent().has_value());
    REQUIRE(approach.start(request()));
    CHECK(approach.selected() == kNpc);
    CHECK(approach.takeMoveIntent() == InputDirection::Neutral);
    for (uint64_t frame = 0; frame < 3; ++frame)
    {
        for (int render = 0; render < 30; ++render)
        {
            approach.update(facts(frame));
            CHECK(approach.phase() == TownNpcApproachPhase::RestartDelay);
            CHECK_FALSE(approach.takeMoveIntent().has_value());
        }
    }
    CHECK(updateDirection(approach, facts(3)) == InputDirection::Right);
    CHECK(approach.phase() == TownNpcApproachPhase::Approaching);
    CHECK_FALSE(approach.inputLocked());
    approach.update(facts(3));
    CHECK_FALSE(approach.takeMoveIntent().has_value());
}

TEST_CASE("TownNpcApproach never overwrites an unconsumed explicit stop with movement")
{
    TownNpcApproach approach;
    REQUIRE(approach.start(request()));
    approach.update(facts(3));
    CHECK(approach.phase() == TownNpcApproachPhase::Approaching);
    CHECK(approach.takeMoveIntent() == InputDirection::Neutral);
    CHECK(updateDirection(approach, facts(4)) == InputDirection::Right);
    approach.cancel();
    CHECK_FALSE(approach.active());
    CHECK(approach.takeMoveIntent() == InputDirection::Neutral);
    CHECK_FALSE(approach.takeMoveIntent().has_value());
}

TEST_CASE("TownNpcApproach direct threshold includes 600 and uses the caller offset in both directions")
{
    for (int sign : {-1, 1})
    {
        CAPTURE(sign);
        TownNpcApproach approach;
        auto start = request(kOrigin, {Fixed::fromInt(sign * 601), {}});
        start.offset.x = Fixed::fromInt(-sign);
        REQUIRE(approach.start(start));
        REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
        CHECK(updateDirection(approach, facts(3)) == (sign > 0 ? InputDirection::Right : InputDirection::Left));

        start.authoredPosition.x = Fixed::fromInt(sign * 600);
        start.offset.x           = Fixed::fromInt(sign);
        REQUIRE(approach.start(start));
        REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
        CHECK(updateDirection(approach, facts(3)) == InputDirection::Up);
    }
}

TEST_CASE("TownNpcApproach long route follows signed one-pixel entrance corridor and final offset")
{
    for (int sign : {-1, 1})
    {
        CAPTURE(sign);
        TownNpcApproach approach;
        auto start = request({{}, "20"_fx}, {Fixed::fromInt(sign * 1500), "80"_fx});
        start.offset = {Fixed::fromInt(sign * 5), "-5"_fx};
        REQUIRE(approach.start(start));
        REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
        CHECK(updateDirection(approach, facts(3, start.heroPosition, {"0.25"_fx, "1"_fx})) ==
              (sign > 0 ? InputDirection::UpRight : InputDirection::UpLeft));
        CHECK(updateDirection(approach, facts(4, {Fixed::fromInt(sign), "150"_fx})) ==
              (sign > 0 ? InputDirection::Right : InputDirection::Left));
        CHECK(updateDirection(approach, facts(5, {Fixed::fromInt(sign * 905), "150"_fx})) ==
              (sign > 0 ? InputDirection::DownRight : InputDirection::DownLeft));
        CHECK(updateDirection(approach, facts(6, {Fixed::fromInt(sign * 1505), "75"_fx})) ==
              InputDirection::Neutral);
        CHECK(approach.phase() == TownNpcApproachPhase::Unreached);
        CHECK_FALSE(approach.takeReady().has_value());
    }
}

TEST_CASE("TownNpcApproach selected contact stops on the same frame and settles for exactly fifteen frames")
{
    TownNpcApproach approach;
    REQUIRE(approach.start(request()));
    REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
    REQUIRE(updateDirection(approach, facts(3)) == InputDirection::Right);
    approach.update(facts(3, kOrigin, kStep, kNpc, kOtherNpc));
    CHECK(approach.phase() == TownNpcApproachPhase::Approaching);
    CHECK_FALSE(approach.takeMoveIntent().has_value());
    CHECK(updateDirection(approach, facts(3, kOrigin, kStep, kNpc, kNpc)) == InputDirection::Neutral);
    CHECK(approach.phase() == TownNpcApproachPhase::Settling);
    CHECK(approach.inputLocked());
    for (uint64_t frame = 3; frame < 18; ++frame)
    {
        approach.update(facts(frame, kOrigin, kStep, kNpc, kNpc));
        CHECK(approach.phase() == TownNpcApproachPhase::Settling);
        CHECK_FALSE(approach.takeReady().has_value());
        CHECK_FALSE(approach.takeMoveIntent().has_value());
    }
    CHECK(updateDirection(approach, facts(18)) == InputDirection::Neutral);
    CHECK(approach.phase() == TownNpcApproachPhase::Ready);
    CHECK(approach.inputLocked());
    CHECK(approach.active());
    CHECK(approach.takeReady() == kNpc);
    CHECK_FALSE(approach.takeReady().has_value());
    approach.update(facts(40, kOrigin, kStep, kNpc, kNpc));
    CHECK_FALSE(approach.takeReady().has_value());
    CHECK_FALSE(approach.takeMoveIntent().has_value());
}

TEST_CASE("TownNpcApproach existing contact during restart starts its own settle deadline")
{
    TownNpcApproach approach;
    REQUIRE(approach.start(request(kTarget, kTarget, 50)));
    REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
    CHECK(updateDirection(approach, facts(50, kTarget, kStep, kNpc, kNpc)) == InputDirection::Neutral);
    approach.update(facts(64, kTarget));
    CHECK(approach.phase() == TownNpcApproachPhase::Settling);
    CHECK_FALSE(approach.takeReady().has_value());
    approach.update(facts(65, kTarget));
    CHECK(approach.takeReady() == kNpc);
}

TEST_CASE("TownNpcApproach close without polygon and depth contact ends unreached instead of opening")
{
    TownNpcApproach approach;
    const TownGroundPoint close{"95"_fx, "2"_fx};
    REQUIRE(approach.start(request(close)));
    REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
    CHECK(updateDirection(approach, facts(3, close)) == InputDirection::Neutral);
    CHECK(approach.phase() == TownNpcApproachPhase::Unreached);
    CHECK_FALSE(approach.active());
    CHECK_FALSE(approach.inputLocked());
    CHECK_FALSE(approach.takeReady().has_value());
    approach.update(facts(100, close, kStep, kNpc, kNpc));
    CHECK_FALSE(approach.takeReady().has_value());
    CHECK(approach.phase() == TownNpcApproachPhase::Unreached);
}

TEST_CASE("TownNpcApproach eight-way steering uses each actual axis step independently")
{
    const std::array<TownGroundPoint, 8> targets{{{"100"_fx, {}},
                                               {"100"_fx, "100"_fx},
                                               {{}, "100"_fx},
                                               {"-100"_fx, "100"_fx},
                                               {"-100"_fx, {}},
                                               {"-100"_fx, "-100"_fx},
                                               {{}, "-100"_fx},
                                               {"100"_fx, "-100"_fx}}};
    const std::array expected{InputDirection::Right,    InputDirection::UpRight, InputDirection::Up,
                             InputDirection::UpLeft,   InputDirection::Left,    InputDirection::DownLeft,
                             InputDirection::Down,     InputDirection::DownRight};
    for (size_t index = 0; index < targets.size(); ++index)
    {
        CAPTURE(index);
        TownNpcApproach approach;
        REQUIRE(approach.start(request(kOrigin, targets[index])));
        REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
        CHECK(updateDirection(approach, facts(3, kOrigin, {"13"_fx, "7"_fx})) == expected[index]);
    }

    TownNpcApproach approach;
    REQUIRE(approach.start(request(kOrigin, {"9"_fx, "8"_fx})));
    REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
    CHECK(updateDirection(approach, facts(3, kOrigin, {"10"_fx, "3"_fx})) == InputDirection::Up);
    CHECK(updateDirection(approach, facts(4, kOrigin, {"5"_fx, "10"_fx})) == InputDirection::Right);
    CHECK(updateDirection(approach, facts(5, kOrigin, {"5"_fx, "3"_fx})) == InputDirection::UpRight);
}

TEST_CASE("TownNpcApproach stalled movement and continuously displaced movement have bounded failure")
{
    TownNpcApproach approach;
    REQUIRE(approach.start(request()));
    REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
    for (uint64_t frame = 3; frame < 33; ++frame)
    {
        approach.update(facts(frame));
        REQUIRE(approach.phase() == TownNpcApproachPhase::Approaching);
    }
    CHECK(updateDirection(approach, facts(33)) == InputDirection::Neutral);
    CHECK(approach.phase() == TownNpcApproachPhase::Unreached);
    CHECK_FALSE(approach.takeReady().has_value());

    REQUIRE(approach.start(request()));
    REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
    for (uint64_t frame = 3; frame < 1803; ++frame)
    {
        approach.update(facts(frame, {Fixed::fromInt(frame % 2), {}}));
        REQUIRE(approach.phase() == TownNpcApproachPhase::Approaching);
    }
    CHECK(updateDirection(approach, facts(1803)) == InputDirection::Neutral);
    CHECK(approach.phase() == TownNpcApproachPhase::Unreached);
    CHECK_FALSE(approach.takeReady().has_value());
}

TEST_CASE("TownNpcApproach rejects invalid identity offset and step without retaining an old selection")
{
    TownNpcApproach approach;
    const std::array<TownNpcIdentity, 2> invalid{{{0, 0, 21}, {1, 0, 0}}};
    for (const auto identity : invalid)
    {
        REQUIRE(approach.start(request()));
        CHECK_FALSE(approach.start(request(kOrigin, kTarget, 1, identity)));
        CHECK_FALSE(approach.selected().has_value());
        CHECK(approach.takeMoveIntent() == InputDirection::Neutral);
    }
    const std::array<TownGroundPoint, 4> offsets{{{"5.01"_fx, {}}, {"-5.01"_fx, {}},
                                               {{}, "5.01"_fx}, {{}, "-5.01"_fx}}};
    for (const TownGroundPoint offset : offsets)
    {
        auto start = request();
        start.offset = offset;
        CHECK_FALSE(approach.start(start));
        CHECK(approach.takeMoveIntent() == InputDirection::Neutral);
    }
    const std::array<TownGroundPoint, 3> invalidSteps{{{{}, "5"_fx}, {"10"_fx, {}}, {"-1"_fx, "5"_fx}}};
    for (const TownGroundPoint maxStep : invalidSteps)
    {
        REQUIRE(approach.start(request()));
        REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
        CHECK(updateDirection(approach, facts(3, kOrigin, maxStep)) == InputDirection::Neutral);
        CHECK(approach.phase() == TownNpcApproachPhase::Unreached);
        CHECK_FALSE(approach.takeReady().has_value());
    }
}

TEST_CASE("TownNpcApproach replacement clears every phase and both pending and consumed readiness")
{
    for (const auto phase : kPhases)
    {
        for (const bool consumeReady : {false, true})
        {
            CAPTURE(static_cast<int>(phase));
            CAPTURE(consumeReady);
            TownNpcApproach approach;
            const uint64_t frame = preparePhase(approach, phase);
            REQUIRE(approach.phase() == phase);
            if (consumeReady && phase == TownNpcApproachPhase::Ready)
                REQUIRE(approach.takeReady() == kNpc);

            REQUIRE(approach.start(request(kOrigin, kTarget, frame + 1, kOtherNpc)));
            CHECK(approach.phase() == TownNpcApproachPhase::RestartDelay);
            CHECK(approach.selected() == kOtherNpc);
            CHECK_FALSE(approach.takeReady().has_value());
            CHECK(approach.takeMoveIntent() == InputDirection::Neutral);
            CHECK(updateDirection(approach, facts(frame + 4, kOrigin, kStep, kOtherNpc, kNpc)) ==
                  InputDirection::Right);
            CHECK(approach.phase() == TownNpcApproachPhase::Approaching);
            CHECK_FALSE(approach.takeReady().has_value());
            approach.update(facts(frame + 16, kOrigin, kStep, kOtherNpc, kNpc));
            CHECK(approach.phase() == TownNpcApproachPhase::Approaching);
            CHECK_FALSE(approach.takeReady().has_value());
            approach.update(facts(frame + 16, kOrigin, kStep, kOtherNpc, kOtherNpc));
            CHECK(approach.phase() == TownNpcApproachPhase::Settling);
            approach.update(facts(frame + 31, kOrigin, kStep, kOtherNpc));
            CHECK(approach.takeReady() == kOtherNpc);
            CHECK_FALSE(approach.takeReady().has_value());
        }
    }
}

TEST_CASE("TownNpcApproach manual input portal screen hide focus loss and correction cancel every phase")
{
    for (const auto phase : kPhases)
    {
        for (const char* reason : {"manual input", "portal", "screen hide", "focus loss", "correction"})
        {
            for (const bool consumeReady : {false, true})
            {
                CAPTURE(static_cast<int>(phase));
                CAPTURE(reason);
                CAPTURE(consumeReady);
                TownNpcApproach approach;
                const uint64_t frame = preparePhase(approach, phase);
                REQUIRE(approach.phase() == phase);
                if (consumeReady && phase == TownNpcApproachPhase::Ready)
                    REQUIRE(approach.takeReady() == kNpc);
                approach.cancel();
                CHECK(approach.phase() == TownNpcApproachPhase::Idle);
                CHECK_FALSE(approach.selected().has_value());
                CHECK_FALSE(approach.active());
                CHECK_FALSE(approach.inputLocked());
                CHECK_FALSE(approach.takeReady().has_value());
                CHECK(approach.takeMoveIntent() == InputDirection::Neutral);
                approach.update(facts(frame + 100, kOrigin, kStep, kNpc, kNpc));
                CHECK_FALSE(approach.takeReady().has_value());
                CHECK_FALSE(approach.takeMoveIntent().has_value());
            }
        }
    }
}

TEST_CASE("TownNpcApproach stale presenter placement or npc identity cannot finish or preserve a selection")
{
    const std::array<TownNpcIdentity, 3> stale{{{6, 0, 21}, {7, 1, 21}, {7, 0, 22}}};
    for (const auto identity : stale)
    {
        TownNpcApproach approach;
        REQUIRE(approach.start(request()));
        REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
        CHECK(updateDirection(approach, facts(3, kOrigin, kStep, kNpc, identity)) == InputDirection::Right);
        CHECK(approach.phase() == TownNpcApproachPhase::Approaching);
        CHECK_FALSE(approach.takeReady().has_value());
        approach.update(facts(3, kOrigin, kStep, kNpc, kNpc));
        REQUIRE(approach.phase() == TownNpcApproachPhase::Settling);
        approach.update(facts(4, kOrigin, kStep, identity, kNpc));
        CHECK(approach.phase() == TownNpcApproachPhase::Idle);
        CHECK(approach.takeMoveIntent() == InputDirection::Neutral);
        approach.update(facts(100, kOrigin, kStep, kNpc, kNpc));
        CHECK_FALSE(approach.takeReady().has_value());
    }
    for (const auto phase : kPhases)
    {
        TownNpcApproach approach;
        const uint64_t frame = preparePhase(approach, phase);
        if (!approach.active())
            continue;
        approach.update(facts(frame, kOrigin, kStep, std::nullopt));
        CHECK(approach.phase() == TownNpcApproachPhase::Idle);
        CHECK_FALSE(approach.selected().has_value());
        CHECK_FALSE(approach.takeReady().has_value());
        CHECK(approach.takeMoveIntent() == InputDirection::Neutral);
    }
}

TEST_CASE("TownNpcApproach stale frame samples cannot revive timers or contact a replacement generation")
{
    TownNpcApproach approach;
    REQUIRE(approach.start(request(kOrigin, kTarget, 100)));
    REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
    REQUIRE(updateDirection(approach, facts(103)) == InputDirection::Right);
    approach.update(facts(102, kOrigin, kStep, kOtherNpc, kNpc));
    CHECK(approach.phase() == TownNpcApproachPhase::Approaching);
    CHECK(approach.selected() == kNpc);
    CHECK_FALSE(approach.takeMoveIntent().has_value());
    const TownNpcIdentity replacement{8, kNpc.placementSlot, kNpc.npcId};
    REQUIRE(approach.start(request(kOrigin, kTarget, 103, replacement)));
    REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
    CHECK(updateDirection(approach, facts(106, kOrigin, kStep, replacement, kNpc)) == InputDirection::Right);
    CHECK(approach.phase() == TownNpcApproachPhase::Approaching);
    CHECK_FALSE(approach.takeReady().has_value());
}

TEST_CASE("TownNpcApproach real World 30Hz direct and long approaches contact in both directions")
{
    loadAssets();
    for (const int logicStepsPerRender : {1, 5})
    {
        CAPTURE(logicStepsPerRender);
        checkWorldApproach({"700"_fx, "80"_fx}, {"1100"_fx, "100"_fx}, logicStepsPerRender);
        checkWorldApproach({"1100"_fx, "100"_fx}, {"700"_fx, "80"_fx}, logicStepsPerRender);
        checkWorldApproach({"400"_fx, "80"_fx}, {"2400"_fx, "85"_fx}, logicStepsPerRender);
        checkWorldApproach({"2400"_fx, "85"_fx}, {"400"_fx, "80"_fx}, logicStepsPerRender);
    }
}

TEST_CASE("TownNpcApproach UI lifecycle never consumes sim RNG or mutates world snapshot and hash")
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed = 314159;
    setup.mode = WorldMode::Town;
    REQUIRE(world.init(setup));
    ByteBuffer before;
    world.serialize(before);
    const uint64_t hash = world.hash();
    auto expectedRandom = world.ecs().singleton<RngState>().random;

    TownNpcApproach approach;
    auto start = request();
    start.offset = {"-5"_fx, "5"_fx};
    REQUIRE(approach.start(start));
    REQUIRE(approach.takeMoveIntent() == InputDirection::Neutral);
    approach.update(facts(3));
    approach.update(facts(3, kOrigin, kStep, kNpc, kNpc));
    approach.update(facts(18));
    CHECK(approach.takeReady() == kNpc);
    approach.cancel();
    REQUIRE(approach.start(request(kOrigin, {"1500"_fx, "80"_fx}, 18)));
    approach.update(facts(21));
    approach.cancel();

    CHECK(world.hash() == hash);
    ByteBuffer after;
    world.serialize(after);
    REQUIRE(after.len() == before.len());
    CHECK(std::memcmp(after.data(), before.data(), before.len()) == 0);
    auto actualRandom = world.ecs().singleton<RngState>().random;
    for (int draw = 0; draw < 4; ++draw)
        CHECK(actualRandom.next() == expectedRandom.next());
}
