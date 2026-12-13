#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/sim/World.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/life/EntityFactory.h"
#include <array>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 零标识行不能参与生命周期；保留两个可按真实标识查回的独立配置行。
template <class Row>
std::array<int32_t, 2> positiveRowIds(const conf::Config& config)
{
    std::array<int32_t, 2> ids{};
    size_t count = 0;
    for (const auto& row : config.table<Row>())
    {
        if (row.id <= 0 || row.id == ids[0])
            continue;
        REQUIRE(config.find<Row>(row.id) == &row);
        ids[count++] = row.id;
        if (count == ids.size())
            break;
    }
    REQUIRE(count == ids.size());
    return ids;
}

// 四条路径共用同一组受作用域保护的配置和真实生命周期入口。
struct WallObservation
{
    bool wall = false;
    int32_t policy = 0;
    bool boundary = false;
    bool initialNext = false;
    bool intermediateNext = false;
    int32_t intermediateIndex = 0;
    size_t intermediateRequests = 0;
    bool next = false;
    bool finished = false;
    int32_t index = 0;
    int32_t clipId = 0;
    int32_t exitPolicy = 0;
    size_t despawnRequests = 0;
    bool clipEnd = false;
    size_t successorRequests = 0;
    size_t successors = 0;
    bool parentAlive = false;
};

// 不注入 wall 位：由实际位移积分越过矩形右边界生成。
WallObservation observeWall(bool contact, bool nonfinal, conf::battle::ClipWallPolicy policy)
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    const auto& effects = config.table<conf::battle::EffectDef>();
    const auto& clips = config.table<conf::battle::EffectClipDef>();
    REQUIRE(effects.size() >= 2);
    REQUIRE(clips.size() >= 2);
    const auto effectIds = positiveRowIds<conf::battle::EffectDef>(config);
    const auto clipIds = positiveRowIds<conf::battle::EffectClipDef>(config);
    test::ScopedConfigOverride parentOverride(config.get<conf::battle::EffectDef>(effectIds[0]));
    test::ScopedConfigOverride childOverride(config.get<conf::battle::EffectDef>(effectIds[1]));
    test::ScopedConfigOverride firstOverride(config.get<conf::battle::EffectClipDef>(clipIds[0]));
    test::ScopedConfigOverride secondOverride(config.get<conf::battle::EffectClipDef>(clipIds[1]));
    auto& parent = parentOverride.value();
    auto& child = childOverride.value();
    auto& first = firstOverride.value();
    auto& second = secondOverride.value();
    const int32_t parentId = parent.id;
    const int32_t childId = child.id;
    const int32_t firstId = first.id;
    const int32_t secondId = second.id;
    REQUIRE(parentId > 0);
    REQUIRE(childId > 0);
    REQUIRE(parentId != childId);
    REQUIRE(firstId > 0);
    REQUIRE(secondId > 0);
    REQUIRE(firstId != secondId);
    parent = {};
    parent.id = parentId;
    parent.clips = nonfinal ? std::vector<int32_t>{firstId, secondId} : std::vector<int32_t>{firstId};
    parent.nextEffectId = childId;
    parent.autoRelease = 1;
    parent.control = 1;
    parent.radius = 1;
    child = {};
    child.id = childId;
    child.clips = {secondId};
    child.autoRelease = 1;
    first = {};
    first.id = firstId;
    first.rate = "1"_fx;
    first.loops = "1"_fx;
    first.displacementId = -1;
    first.displacementPolicy.wall = policy;
    second = first;
    second.id = secondId;
    second.displacementPolicy.wall = conf::battle::ClipWallPolicy::Default;

    World world;
    auto& ecs = world.ecs();
    // 隔离系统夹具只装配主人身份；没有施法、AI 或房间侧回调。
    const Entity owner = ecs.create();
    ecs.add(owner, IdentityComponent{});
    ecs.add(owner, TransformComponent{});
    ecs.singleton<MapRegion>().moveRanges = {{"0"_fx, "0"_fx, "100"_fx, "100"_fx}};
    ecs.singleton<WorldClock>().dtMs = "1"_fx;
    SpawnRequest spawn;
    spawn.kind = SpawnKind::Effect;
    spawn.configId = parentId;
    spawn.owner = owner;
    spawn.position = {contact ? "99"_fx : "50"_fx, {}, "50"_fx};
    spawn.vectorX = "1"_fx;
    const Entity effect = life::rules::materialize(world, spawn, SpawnStage::RoleTimeline);
    REQUIRE(ecs.alive(effect));
    REQUIRE(ecs.get<ActionTimelineComponent>(effect).clipId == firstId);
    REQUIRE(ecs.singleton<EventQueue<SpawnRequest>>().empty());
    REQUIRE(ecs.singleton<EventQueue<DespawnRequest>>().empty());
    WallObservation result;
    result.initialNext = ecs.get<EffectInfoComponent>(effect).next;
    ecs.get<DisplacementComponent>(effect).velocity.x = "2"_fx;
    runDisplacement(world);
    result.wall = ecs.get<DisplacementComponent>(effect).wall;
    result.policy = ecs.get<DisplacementComponent>(effect).wallPolicy;
    result.boundary = ecs.get<TransformComponent>(effect).position.x == "99"_fx;

    if (nonfinal)
    {
        runTimelineEffects(world);
        result.intermediateNext = ecs.get<EffectInfoComponent>(effect).next;
        result.intermediateIndex = ecs.get<ActionTimelineComponent>(effect).index;
        result.intermediateRequests = ecs.singleton<EventQueue<DespawnRequest>>().items.size();
        REQUIRE(ecs.get<ActionTimelineComponent>(effect).clipId == secondId);
        REQUIRE_FALSE(ecs.get<DisplacementComponent>(effect).wall);
        REQUIRE_FALSE(ecs.has<DespawningComponent>(effect));
    }
    // 非 EndClip 策略先证明墙本身不会结束片段，再显式完成动画。
    if (policy != conf::battle::ClipWallPolicy::EndClip)
    {
        runTimelineEffects(world);
        REQUIRE_FALSE(ecs.has<DespawningComponent>(effect));
        REQUIRE(ecs.get<ActionTimelineComponent>(effect).clipId == firstId);
    }
    if (!contact || nonfinal || policy != conf::battle::ClipWallPolicy::EndClip)
        ecs.get<MotionStateComponent>(effect).completedLoops = 1;
    runTimelineEffects(world);
    const auto& timeline = ecs.get<ActionTimelineComponent>(effect);
    result.next = ecs.get<EffectInfoComponent>(effect).next;
    result.finished = timeline.finished;
    result.index = timeline.index;
    result.clipId = timeline.clipId;
    result.exitPolicy = ecs.get<DisplacementComponent>(effect).wallPolicy;
    const auto& requests = ecs.singleton<EventQueue<DespawnRequest>>().items;
    result.despawnRequests = requests.size();
    result.clipEnd = requests.size() == 1 && requests[0].entity == effect &&
                     requests[0].reason == DespawnReason::ClipEnd;
    runDespawn(world);
    const auto& successors = ecs.singleton<EventQueue<SpawnRequest>>().items;
    result.successorRequests = successors.size();
    for (const auto& request : successors)
    {
        REQUIRE(request.kind == SpawnKind::Effect);
        REQUIRE(request.configId == childId);
        REQUIRE(request.owner == owner);
    }
    const auto& retired = ecs.singleton<EventQueue<DespawnEvent>>().items;
    REQUIRE(retired.size() == 1);
    REQUIRE(retired[0].entity == effect);
    REQUIRE(retired[0].reason == DespawnReason::ClipEnd);
    life::rules::spawnFlush(world, SpawnStage::Lifecycle);
    REQUIRE(ecs.singleton<EventQueue<SpawnRequest>>().empty());
    ecs.each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.kind == SpawnKind::Effect && identity.configId == childId)
        {
            ++result.successors;
            REQUIRE(identity.owner == owner);
            REQUIRE(identity.born.stage == SpawnStage::Lifecycle);
            REQUIRE(ecs.get<ActionTimelineComponent>(entity).clipId == secondId);
        }
    });
    ecs.flushDestroyed();
    result.parentAlive = ecs.alive(effect);
    return result;
}

// 退出清理及回收事实在四条路径中保持一致。
void checkExit(const WallObservation& value, int32_t index)
{
    CHECK(value.initialNext);
    CHECK(value.finished);
    CHECK(value.index == index);
    CHECK(value.clipId == 0);
    CHECK(value.exitPolicy == 0);
    CHECK(value.despawnRequests == 1);
    CHECK(value.clipEnd);
    CHECK_FALSE(value.parentAlive);
}
}  // namespace

TEST_CASE("TimelineWallEndClip final wall suppresses actual successor")
{
    const auto value = observeWall(true, false, conf::battle::ClipWallPolicy::EndClip);
    checkExit(value, 1);
    CHECK(value.wall);
    CHECK(value.boundary);
    CHECK(value.policy == static_cast<int32_t>(conf::battle::ClipWallPolicy::EndClip));
    CHECK_FALSE(value.next);
    CHECK(value.successorRequests == 0);
    CHECK(value.successors == 0);
}

TEST_CASE("TimelineWallEndClip normal final completion delivers successor")
{
    const auto value = observeWall(false, false, conf::battle::ClipWallPolicy::EndClip);
    checkExit(value, 1);
    CHECK_FALSE(value.wall);
    CHECK_FALSE(value.boundary);
    CHECK(value.next);
    CHECK(value.successorRequests == 1);
    CHECK(value.successors == 1);
}

TEST_CASE("TimelineWallEndClip nonfinal wall preserves eventual successor")
{
    const auto value = observeWall(true, true, conf::battle::ClipWallPolicy::EndClip);
    checkExit(value, 2);
    CHECK(value.wall);
    CHECK(value.boundary);
    CHECK(value.intermediateNext);
    CHECK(value.intermediateIndex == 1);
    CHECK(value.intermediateRequests == 0);
    CHECK(value.next);
    CHECK(value.successorRequests == 1);
    CHECK(value.successors == 1);
}

TEST_CASE("TimelineWallEndClip default wall policy preserves successor")
{
    const auto value = observeWall(true, false, conf::battle::ClipWallPolicy::Default);
    checkExit(value, 1);
    CHECK(value.wall);
    CHECK(value.boundary);
    CHECK(value.policy == static_cast<int32_t>(conf::battle::ClipWallPolicy::Default));
    CHECK(value.next);
    CHECK(value.successorRequests == 1);
    CHECK(value.successors == 1);
}
