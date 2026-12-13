#include "doctest.h"
#include "mugen/sim/Schedule.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"

#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <variant>
#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 构造一个空世界配置。
WorldSetup emptySetup()
{
    WorldSetup setup;
    setup.seed = 7;
    return setup;
}
// 推进一帧空输入。
void tickEmpty(World& world)
{
    FrameInput input;
    input.frame = world.frame() + 1;
    world.tick(input);
}
// 跑 frames 帧并记录每帧哈希。
std::vector<uint64_t> runHashes(uint32_t frames)
{
    World world;
    REQUIRE(world.init(emptySetup()));
    std::vector<uint64_t> hashes;
    for (uint32_t i = 0; i < frames; ++i)
    {
        tickEmpty(world);
        hashes.push_back(world.hash());
    }
    return hashes;
}

template <class T>
constexpr bool isEventQueue = false;
template <class T>
constexpr bool isEventQueue<EventQueue<T>> = true;

// 从单例登记表取得队列类型，避免测试和帧末清理同时漏掉新队列。
void forEachEventQueue(World& world, const auto& visit)
{
    const auto visitSingleton = [&]<class T>(const T&) {
        if constexpr (isEventQueue<T>)
        {
            INFO("Singleton id: " << WorldECS::singletonId<T>);
            visit(world.ecs().singleton<T>());
        }
    };
    std::apply([&](const auto&... entries) { (visitSingleton(entries), ...); }, Singletons{});
}
}  // namespace

TEST_CASE("sim empty world is deterministic over 1000 frames")
{
    const auto a = runHashes(1000);
    const auto b = runHashes(1000);
    CHECK(a == b);
    CHECK(a.front() != a.back());
}

TEST_CASE("sim clock advances frame and milliseconds")
{
    World world;
    REQUIRE(world.init(emptySetup()));
    for (int i = 0; i < 30; ++i)
        tickEmpty(world);
    CHECK(world.frame() == 30);
    CHECK(world.ecs().singleton<WorldClock>().elapsedMs == kLogicDtMs * Fixed::fromInt(30));
}

TEST_CASE("sim snapshot round trip and clone stay equal")
{
    World world;
    REQUIRE(world.init(emptySetup()));
    for (int i = 0; i < 50; ++i)
        tickEmpty(world);
    ByteBuffer buffer;
    world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    World cloned = world.clone();
    CHECK(restored.hash() == world.hash());
    CHECK(cloned.hash() == world.hash());
    for (int i = 0; i < 100; ++i)
    {
        tickEmpty(world);
        tickEmpty(restored);
        tickEmpty(cloned);
        CHECK(restored.hash() == world.hash());
        CHECK(cloned.hash() == world.hash());
    }
}

TEST_CASE("sim snapshot rejects truncated data and keeps the world")
{
    World world;
    REQUIRE(world.init(emptySetup()));
    tickEmpty(world);
    ByteBuffer buffer;
    world.serialize(buffer);
    ByteBuffer truncated;
    for (uint32_t i = 0; i + 1 < buffer.len(); ++i)
        truncated.writeByte(buffer.data()[i]);
    truncated.writeFinish();
    const uint64_t before = world.hash();
    CHECK_FALSE(world.deserialize(truncated));
    CHECK(world.hash() == before);
}

TEST_CASE("sim schedule table is ordered unique and complete")
{
    std::set<std::string> names;
    uint8_t phase = 0;
    for (const sim::SystemEntry& entry : kSchedule)
    {
        CHECK(entry.phase >= phase);
        phase = entry.phase;
        CHECK(entry.run != nullptr);
        CHECK(names.insert(entry.name).second);
    }
    const std::vector<std::string> expected = {
        "ClockSystem",           "ScheduledActionSystem",  "InputSystem",           "CooldownSystem",
        "ArtifactSystem",        "BuffTickSystem",        "VitalsTickSystem",       "PauseTickSystem",
        "AiSystem",
        "PlayerIntentSystem",    "SkillRequestSystem",     "RoleFsmSystem",         "TimelineSystem(roles)",
        "SpawnFlushSystem(RoleTimeline)", "TimelineSystem(effects)", "SpawnFlushSystem(EffectTimeline)", "HitReactionSystem",
        "LocomotionSystem",      "DisplacementSystem",     "FollowSystem",          "AnimationSystem",
        "HitboxSystem",          "CollisionSystem",        "CombatSystem",          "ObstacleSystem",
        "InteractSystem",        "SpawnFlushSystem(Combat)",     "DeathSystem",           "TransformSystem",
        "DespawnSystem",         "SpawnFlushSystem(Lifecycle)",  "RoomDirectorSystem",    "SpawnFlushSystem(Room)",
        "PresentationSystem",    "DebugSinkSystem",              "RoomTransferSystem",    "FlushSystem"};
    REQUIRE(kSchedule.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i)
        CHECK(expected[i] == kSchedule[i].name);
    CHECK(kSchedule.front().phase == static_cast<uint8_t>(Phase::FrameBegin));
    CHECK(kSchedule.back().phase == static_cast<uint8_t>(Phase::FrameEnd));
}

TEST_CASE("sim event queue push clear and snapshot round trip")
{
    EventQueue<DeathEvent> queue;
    CHECK(queue.empty());
    Entity a;
    a.value = 5;
    queue.push(DeathEvent{a, a});
    queue.push(DeathEvent{});
    CHECK(queue.size() == 2);
    queue.clear();
    CHECK(queue.empty());

    World world;
    REQUIRE(world.init(emptySetup()));
    SpawnRequest request;
    request.configId = 9;
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(request);
    world.ecs().singleton<EventQueue<HitEvent>>().push(HitEvent{});
    const uint64_t withEvents = world.hash();
    ByteBuffer buffer;
    world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    CHECK(restored.hash() == withEvents);
    CHECK(restored.ecs().singleton<EventQueue<SpawnRequest>>().items.at(0).configId == 9);
}

TEST_CASE("sim frame end flushes destroyed entities and clears fact queues")
{
    World world;
    REQUIRE(world.init(emptySetup()));
    const Entity e = world.ecs().create();
    world.ecs().add(e, DespawningComponent{});
    world.ecs().destroy(e);
    world.ecs().singleton<EventQueue<HitEvent>>().push(HitEvent{});
    SpawnRequest spawn;
    spawn.configId = 101;
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(spawn);
    tickEmpty(world);
    CHECK_FALSE(world.ecs().alive(e));
    CHECK(world.ecs().singleton<EventQueue<HitEvent>>().empty());
    CHECK(world.ecs().singleton<EventQueue<SpawnRequest>>().empty());
}

TEST_CASE("sim frame end clears every registered event queue and retains presentation until the next clock")
{
    World world;
    REQUIRE(world.init(emptySetup()));
    forEachEventQueue(world, []<class T>(EventQueue<T>& queue) {
        // 出生请求在最后一次出生同步时已排空，其他队列可以保留已处理的记录。
        if constexpr (std::is_same_v<T, SpawnRequest>)
            REQUIRE(queue.empty());
        else
        {
            queue.push(T{});
            REQUIRE(queue.size() == 1);
        }
    });
    auto& presentation = world.ecs().singleton<PresentationEvents>();
    presentation.events.push_back({world.frame(), {}, 0, 7, HitImpact{true}});
    presentation.nextSeq = 8;

    runFlush(world);
    forEachEventQueue(world, [](const auto& queue) { CHECK(queue.empty()); });
    REQUIRE(presentation.events.size() == 1);
    const auto& event = presentation.events.front();
    CHECK(event.seq == 7);
    REQUIRE(std::holds_alternative<HitImpact>(event.payload));
    CHECK(std::get<HitImpact>(event.payload).critical);
    CHECK(presentation.nextSeq == 8);

    runClock(world);
    CHECK(presentation.events.empty());
    CHECK(presentation.nextSeq == 8);
}
