#include "doctest.h"
#include "mugen/sim/town/TownCommands.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/sim/World.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/sim/view/WorldView.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/ReflectedConfig.h"

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::sim::view;

namespace
{
// 城镇 41 的三块可移动范围（r1 包裹 r2/r3 的横轴区间）。
void loadTown41Ranges(MapRegion& region)
{
    region.moveRanges = {
        {"132"_fx, "14"_fx, "2629"_fx, "198"_fx},   // r1 x[132,2761] z[14,212]
        {"355"_fx, "195"_fx, "836"_fx, "55"_fx},    // r2 x[355,1191] z[195,250]
        {"1883"_fx, "195"_fx, "875"_fx, "44"_fx},   // r3 x[1883,2758] z[195,239]
    };
}

// 一毫秒无重力步长让初速度直接决定偏移，保留定点末位差异。
Entity movingEffect(World& world)
{
    REQUIRE(world.init(WorldSetup{}));
    auto& ecs = world.ecs();
    ecs.singleton<WorldClock>().frame = 1;
    ecs.singleton<WorldClock>().dtMs = "1"_fx;
    const Entity entity = ecs.create();
    IdentityComponent identity;
    identity.kind = SpawnKind::Effect;
    ecs.add(entity, identity);
    ecs.add(entity, TransformComponent{});
    ecs.add(entity, HitboxesComponent{});
    ecs.add(entity, DisplacementComponent{});
    ecs.get<DisplacementComponent>(entity).gravity = {};
    return entity;
}
}  // namespace

TEST_CASE("displacement: equal absolute offsets skip both walls and one raw unit decides the first axis")
{
    // L 形区域右下缺口。先钳制的轴会让另一轴重新落入可走范围。
    for (const int delta : {-1, 0, 1})
    {
        CAPTURE(delta);
        World world;
        const Entity entity = movingEffect(world);
        world.ecs().singleton<MapRegion>().moveRanges = {
            {{}, "1"_fx, "10"_fx, "9"_fx}, {{}, {}, "9"_fx, "10"_fx}};
        auto& position = world.ecs().get<TransformComponent>(entity).position;
        auto& disp = world.ecs().get<DisplacementComponent>(entity);
        position = {"8.75"_fx, {}, "1.25"_fx};
        const Fixed dx = conf::kZRate + Fixed::fromRaw(delta);
        disp.velocity = {dx, {}, "-1"_fx};
        runDisplacement(world);
        const Fixed expectedX = delta > 0 ? "0.25"_fx : dx;
        const Fixed expectedZ = delta < 0 ? "-0.25"_fx : -conf::kZRate;
        CHECK(disp.wall == (delta != 0));
        CHECK(disp.offset.x == expectedX);
        CHECK(disp.offset.z == expectedZ);
        CHECK(position.x == "8.75"_fx + expectedX);
        CHECK(position.z == "1.25"_fx + expectedZ);
    }
}

TEST_CASE("displacement: floor penetration and bounce thresholds feed the next effect timeline pass")
{
    using namespace mugen::conf::battle;
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    const auto& clips = config.table<EffectClipDef>();
    REQUIRE_FALSE(clips.empty());
    test::ScopedConfigOverride clip(clips.front());
    auto& row = clip.value();
    row.displacementId = -1;
    row.displacementPolicy = {};
    row.control.mode = ClipControlMode::None;
    row.loops = "-1"_fx;
    row.rate = "1"_fx;
    row.cues.clear();
    const Fixed unit = Fixed::fromRaw(1);
    const Fixed threshold = conf::kBounces;
    const Fixed fast = threshold + unit;
    Fixed height = threshold;
    Fixed speed = fast;
    Fixed expectedVelocity{};
    bool floor = false;
    bool lie = false;
    bool ends = false;
    SUBCASE("exact landing retains downward velocity")
    {
        row.displacementPolicy.floor = ClipFloorPolicy::EndClip;
        height = fast;
        expectedVelocity = -fast;
    }
    SUBCASE("penetration ends the clip and suppresses bounce")
    {
        row.displacementPolicy.floor = ClipFloorPolicy::EndClip;
        floor = true;
        ends = true;
    }
    SUBCASE("speed at threshold settles without bouncing")
    {
        height = threshold - unit;
        speed = threshold;
        lie = true;
    }
    SUBCASE("speed beyond threshold bounces under the default policy")
    {
        expectedVelocity = fast;
        floor = true;
    }
    World world;
    const Entity entity = movingEffect(world);
    auto& ecs = world.ecs();
    ecs.add(entity, EffectInfoComponent{});
    ecs.add(entity, MotionStateComponent{});
    ecs.add(entity, ActionTimelineComponent{});
    auto& action = ecs.get<ActionTimelineComponent>(entity);
    action.clips = {row.id};
    REQUIRE(timeline::rules::enterClip(world, entity, row.id, true, false));
    auto& position = ecs.get<TransformComponent>(entity).position;
    auto& disp = ecs.get<DisplacementComponent>(entity);
    position.y = height;
    disp.velocity.y = -speed;
    disp.bounces = "1"_fx;
    runDisplacement(world);
    CHECK(position.y == Fixed{});
    CHECK(disp.offset.y == -height);
    CHECK(disp.floor == floor);
    CHECK(disp.lie == lie);
    CHECK(disp.velocity.y == expectedVelocity);
    CHECK_FALSE(action.finished);
    ++ecs.singleton<WorldClock>().frame;
    runTimelineEffects(world);
    CHECK(action.finished == ends);
    CHECK(action.index == (ends ? 1 : 0));
    CHECK(ecs.has<DespawningComponent>(entity) == ends);
}

TEST_CASE("MapRegion union semantics across nested town ranges")
{
    MapRegion region;
    loadTown41Ranges(region);

    // 向右走：点在 r1 内，r2 的右边界（1191）不是墙，右边界必须是 r1 的 2761。
    CHECK(region.getRightRegion({"850"_fx, "200"_fx}) == "850"_fx);     // r1 内，无墙
    CHECK(region.getRightRegion({"1195"_fx, "200"_fx}) == "1195"_fx);   // 已越过 r2 右边界，仍在 r1 内
    CHECK(region.getRightRegion({"2761"_fx, "200"_fx}) == "2761"_fx);   // 恰好落在 r1 右边界
    CHECK(region.getRightRegion({"2765"_fx, "200"_fx}) == "2761"_fx);   // 越过 r1 右边界，钳回 2761

    // 向左走：点从 850 向左，r3 的左边界（1883）不是墙，不得被拉回 >850。
    CHECK(region.getLeftRegion({"830"_fx, "200"_fx}) == "830"_fx);      // r1 内，无墙
    CHECK(region.getLeftRegion({"100"_fx, "200"_fx}) == "132"_fx);      // 越过 r1 左边界，钳回 132

    // 在 x=2142 向上走：点属于 r3，顶边界必须是 r3 的 239，而不是 r1 的 212。
    CHECK(region.getTopRegion({"2142"_fx, "232"_fx}) == "232"_fx);      // r3 内，无墙
    CHECK(region.getTopRegion({"2142"_fx, "240"_fx}) == "239"_fx);      // 越过 r3 顶边界，钳回 239
}

TEST_CASE("MapRegion failed load preserves old ranges key and entered frame")
{
    REQUIRE(test::ensureContentVfs());
    MapRegion region;
    loadTown41Ranges(region);
    region.mapKey = "old-map";
    region.enteredFrame = 71;
    ByteBuffer before;
    BinaryWriter beforeWriter(before);
    REQUIRE(beforeWriter.write(region));
    beforeWriter.finish();
    REQUIRE(before.len() > 0);
    REQUIRE_FALSE(region.load("/missing-map-region-transaction.layer"));
    ByteBuffer after;
    BinaryWriter afterWriter(after);
    REQUIRE(afterWriter.write(region));
    afterWriter.finish();
    REQUIRE(after.len() > 0);
    CHECK(before.len() == after.len());
    CHECK(std::vector<uint8_t>(before.data(), before.data() + before.len()) ==
          std::vector<uint8_t>(after.data(), after.data() + after.len()));
    CHECK(region.getRightRegion({"2765"_fx, "200"_fx}) == "2761"_fx);
    CHECK(region.mapKey == "old-map");
    CHECK(region.enteredFrame == 71);
}

TEST_CASE("Town walker passes nested range edges and never teleports")
{
    REQUIRE((mugen::test::ensureContentVfs() && conf::Config::instance().load("/mugen/config/config.bin")));
    World world;
    WorldSetup setup;
    setup.seed = 1;
    setup.mode = WorldMode::Town;
    PlayerSetup player;
    player.slot         = 0;
    player.roleId       = 261;
    player.level        = 100;
    player.clickRunMode = ClickRunMode::Run;
    setup.players.push_back(player);
    REQUIRE(world.init(setup));

    const Entity entity = town::spawnTownRole(world, 261, 100, {"850"_fx, {}, "200"_fx}, 1, 0);
    REQUIRE(world.ecs().alive(entity));

    loadTown41Ranges(world.ecs().singleton<MapRegion>());
    const Fixed radius = world.ecs().get<HitboxesComponent>(entity).radius;
    auto& t            = world.ecs().get<TransformComponent>(entity);
    auto& disp         = world.ecs().get<DisplacementComponent>(entity);

    // 从 (850,200) 向右走：应越过 r2 右边界 1171，并最终停在 r1 右边界减半径处。
    t.position = {"850"_fx, {}, "200"_fx};
    disp.velocity = {"2"_fx, {}, {}};
    for (int i = 0; i < 200; ++i)
        runDisplacement(world);
    CHECK(t.position.x > "1171"_fx);
    CHECK(t.position.x == "2761"_fx - radius);

    // 从 (850,200) 向左走：只能向左移动，不得被瞬移回 >850。
    disp = {};
    t.position    = {"850"_fx, {}, "200"_fx};
    disp.velocity = {"-2"_fx, {}, {}};
    for (int i = 0; i < 8; ++i)
        runDisplacement(world);
    CHECK(t.position.x < "850"_fx);
    CHECK(t.position.x > "132"_fx);

    // 在 x=2142 向上走：应能越过 r1 顶边界 212，抵达 r3 顶边界减半径处。
    disp = {};
    t.position    = {"2142"_fx, {}, "200"_fx};
    disp.velocity = {{}, {}, "2"_fx};
    for (int i = 0; i < 30; ++i)
        runDisplacement(world);
    CHECK(t.position.z == "239"_fx - radius);

    // 在 r1 顶边附近（x 位于 r2/r3 之间的缺口）向右上斜走：
    // 不得被 r2 的右边界 1191 拉回，只能沿 r1 顶边滑动。
    disp = {};
    t.position    = {"1500"_fx, {}, "190"_fx};
    disp.velocity = {"2"_fx, {}, "1"_fx};
    for (int i = 0; i < 4; ++i)
    {
        const Fixed lastX = t.position.x;
        runDisplacement(world);
        CHECK(t.position.x > lastX);
    }
    CHECK(t.position.x > "1500"_fx);
    CHECK(t.position.z <= "212"_fx - radius);
}
