#include "doctest.h"
#include "BuffTestSupport.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 固定六个后续采样帧，足以覆盖本文件最长的预算与延迟。
constexpr int kFollowupFrames = 6;

// 完整帧末的直接读数；保留两个计时器，避免用 stop 摘要代替实际暂停。
struct TimingSample
{
    Fixed freezeMs;
    Fixed staticMs;
    bool paused = false;
    Fixed x;
    Fixed displacementMs;
    Fixed animationMs;

    bool operator==(const TimingSample&) const = default;
};

// 每个字符对应一次 World::tick；计数来自实际变化，不根据预算换算。
struct TimingTrace
{
    std::string paused;
    std::string moved;
    std::string animated;
    std::string remainingRaw;
};

// 无地图、无 AI、无慢放，保持真实 30 Hz 调度。
World makeTimingWorld()
{
    World world;
    WorldSetup setup;
    setup.seed = 31;
    setup.aiEnabled = false;
    REQUIRE(world.init(setup));
    return world;
}

// 匀速与无资源动作不受片段结束、地图钳制或动画循环影响。
void configureTimingProbe(World& world, Entity entity)
{
    auto& displacement = world.ecs().get<DisplacementComponent>(entity);
    displacement.gravity = {};
    displacement.velocity.x = Fixed::fromInt(1);
    auto& motion = world.ecs().get<MotionStateComponent>(entity);
    motion.motionName = "timing-probe";
    world.ecs().add(entity, HitboxesComponent{});
}

// 不挂意图、状态机或时间轴，单独测量 PauseTick 对 P5/P6 的实际影响。
Entity spawnTimingProbe(World& world, SpawnKind kind = SpawnKind::Role)
{
    const Entity entity = world.ecs().create();
    IdentityComponent identity;
    identity.kind = kind;
    world.ecs().add(entity, identity);
    world.ecs().add(entity, TransformComponent{});
    world.ecs().add(entity, DisplacementComponent{});
    world.ecs().add(entity, MotionStateComponent{});
    world.ecs().add(entity, PauseComponent{});
    configureTimingProbe(world, entity);
    return entity;
}

// 读取动作与位置的真实进度，同时保留未被 paused 立即反映的预算。
TimingSample sampleTiming(const World& world, Entity entity)
{
    const auto& pause = world.ecs().get<PauseComponent>(entity);
    return {pause.freezeMs, pause.staticMs, pause.paused,
            world.ecs().get<TransformComponent>(entity).position.x,
            world.ecs().get<DisplacementComponent>(entity).elapsedMs,
            world.ecs().get<MotionStateComponent>(entity).timeMs};
}

// 分别观测位置、位移计时与动作计时，不用 paused 推导推进结果。
void appendTiming(TimingTrace& trace, const TimingSample& before, const TimingSample& after)
{
    const Fixed dx = after.x - before.x;
    const Fixed displacementDt = after.displacementMs - before.displacementMs;
    const Fixed animationDt = after.animationMs - before.animationMs;
    CHECK((dx == Fixed{} || dx == kLogicDtMs));
    CHECK((displacementDt == Fixed{} || displacementDt == kLogicDtMs));
    CHECK((animationDt == Fixed{} || animationDt == kLogicDtMs));
    CHECK(dx == displacementDt);
    trace.paused += after.paused ? '1' : '0';
    trace.moved += dx > Fixed{} ? '1' : '0';
    trace.animated += animationDt > Fixed{} ? '1' : '0';
    if (!trace.remainingRaw.empty())
        trace.remainingRaw += ',';
    trace.remainingRaw += std::to_string(after.freezeMs.raw) + '/' + std::to_string(after.staticMs.raw);
}

// 快照必须从缓冲区起点恢复；测试同时保留与 clone 独立的恢复分支。
World restoreTimingWorld(const World& world)
{
    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    REQUIRE(restored.hash() == world.hash());
    return restored;
}

// 每帧比较独立推进后的全部确定性状态和直接读数。
void tickTimingBranches(World& forward, World& cloned, World& restored)
{
    FrameInput input;
    input.frame = forward.frame() + 1;
    forward.tick(input);
    cloned.tick(input);
    restored.tick(input);
    CHECK(forward.ecs().singleton<WorldClock>().dtMs == kLogicDtMs);
    CHECK(cloned.hash() == forward.hash());
    CHECK(restored.hash() == forward.hash());
}

// 成功运行也输出矩阵；raw 使用 Q44.20，字符从左到右对应连续完整帧。
void reportTiming(const std::string& label, const TimingTrace& trace)
{
    std::cout << "[hitstop-timing] " << label << " dt_raw=" << kLogicDtMs.raw
              << " paused=" << trace.paused << " move=" << trace.moved << " animation=" << trace.animated
              << " counts(p/m/a)=" << std::count(trace.paused.begin(), trace.paused.end(), '1') << '/'
              << std::count(trace.moved.begin(), trace.moved.end(), '1') << '/'
              << std::count(trace.animated.begin(), trace.animated.end(), '1')
              << " remaining_raw(freeze/static)=" << trace.remainingRaw << '\n';
}

// 摘要只作旁证，连受击端延迟执行时的 stop 行也输出，绝不用于计算暂停次数。
void reportStopFacts(const World& world, int32_t freezeMs, int32_t delayMs)
{
    for (const auto& line : world.traceLines())
        if (line.starts_with("stop "))
            std::cout << "[hitstop-timing] frame=" << world.frame() << " freeze_ms=" << freezeMs
                      << " delay_ms=" << delayMs << " summary=" << line << '\n';
}

// 以下字面轨迹锁定当前行为，不声明设计上应当暂停多少帧。
void checkTimingTrace(const TimingTrace& trace, const char* paused, const char* advanced)
{
    INFO("Remaining freeze/static raw: " << trace.remainingRaw);
    CHECK(trace.paused == paused);
    CHECK(trace.moved == advanced);
    CHECK(trace.animated == advanced);
}

// 临时配置行只属于本用例，析构恢复配置表，禁止覆盖已有内容。
template <typename T>
class ScopedTimingRow
{
public:
    explicit ScopedTimingRow(T row) : m_id(row.id)
    {
        auto& rows = table();
        const auto it = std::lower_bound(rows.begin(), rows.end(), m_id,
                                        [](const T& value, int32_t id) { return value.id < id; });
        REQUIRE((it == rows.end() || it->id != m_id));
        rows.insert(it, std::move(row));
    }

    ~ScopedTimingRow()
    {
        std::erase_if(table(), [this](const T& row) { return row.id == m_id; });
    }

    ScopedTimingRow(const ScopedTimingRow&) = delete;
    ScopedTimingRow& operator=(const ScopedTimingRow&) = delete;

private:
    static std::vector<T>& table()
    {
        return const_cast<std::vector<T>&>(conf::Config::instance().table<T>());
    }

    int32_t m_id;
};
}  // namespace

TEST_CASE("hitstop timing: pre-P2 budgets measure paused movement and animation")
{
    // 整数毫秒与精确 dt 分开；100 ms 略大于三个实际逻辑帧。
    const Fixed dt = kLogicDtMs;
    const Fixed oneRaw = Fixed::fromRaw(1);
    struct BudgetCase
    {
        const char* label;
        Fixed freezeMs;
        Fixed staticMs;
        const char* paused;
        const char* advanced;
    };
    const BudgetCase cases[] = {
        {"none", {}, {}, "000000", "111111"},
        {"freeze-16ms", "16"_fx, {}, "000000", "111111"},
        {"freeze-dt-minus-raw", dt - oneRaw, {}, "000000", "111111"},
        {"freeze-exact-dt", dt, {}, "000000", "111111"},
        {"freeze-dt-plus-raw", dt + oneRaw, {}, "100000", "011111"},
        {"freeze-50ms", "50"_fx, {}, "100000", "011111"},
        {"freeze-exact-2dt", dt + dt, {}, "100000", "011111"},
        {"freeze-exact-3dt", dt + dt + dt, {}, "110000", "001111"},
        {"freeze-100ms", "100"_fx, {}, "111000", "000111"},
        {"static-16ms", {}, "16"_fx, "000000", "111111"},
        {"static-exact-dt", {}, dt, "000000", "111111"},
        {"static-dt-plus-raw", {}, dt + oneRaw, "100000", "011111"},
        {"static-exact-3dt", {}, dt + dt + dt, "110000", "001111"},
        {"static-100ms", {}, "100"_fx, "111000", "000111"},
        {"freeze-16ms-static-dt", "16"_fx, dt, "000000", "111111"},
        {"freeze-16ms-static-50ms", "16"_fx, "50"_fx, "100000", "011111"},
        {"freeze-50ms-static-16ms", "50"_fx, "16"_fx, "100000", "011111"},
    };

    for (const auto& test : cases)
    {
        CAPTURE(test.label);
        World forward = makeTimingWorld();
        const Entity probe = spawnTimingProbe(forward);
        auto& pause = forward.ecs().get<PauseComponent>(probe);
        pause.freezeMs = test.freezeMs;
        pause.staticMs = test.staticMs;
        pause.paused = test.freezeMs > Fixed{} || test.staticMs > Fixed{};
        World cloned = forward.clone();
        World restored = restoreTimingWorld(forward);
        TimingSample before = sampleTiming(forward, probe);
        TimingTrace trace;
        for (int frame = 0; frame < kFollowupFrames; ++frame)
        {
            CAPTURE(frame);
            tickTimingBranches(forward, cloned, restored);
            const TimingSample after = sampleTiming(forward, probe);
            CHECK(sampleTiming(cloned, probe) == after);
            CHECK(sampleTiming(restored, probe) == after);
            appendTiming(trace, before, after);
            before = after;
        }
        reportTiming(std::string("pre-P2 ") + test.label + " initial_raw=" +
                         std::to_string(test.freezeMs.raw) + '/' + std::to_string(test.staticMs.raw), trace);
        checkTimingTrace(trace, test.paused, test.advanced);
        CHECK(before.freezeMs == Fixed{});
        CHECK(before.staticMs == Fixed{});
    }
}

TEST_CASE("hitstop timing: Combat P8 admission and next P2 agree after clone and snapshot")
{
    buff_test::loadAssets();
    struct CombatCase
    {
        int32_t freezeMs;
        int32_t delayMs;
        const char* sourcePaused;
        const char* sourceAdvanced;
        const char* targetPaused;
        const char* targetAdvanced;
    };
    // 首字符是命中帧，其余六字符是后续完整帧；HitDef 只允许整数毫秒。
    const CombatCase cases[] = {
        {16, 0, "0000000", "1111111", "0000000", "1111111"},
        {33, 0, "0000000", "1111111", "0000000", "1111111"},
        {34, 0, "0100000", "1011111", "0100000", "1011111"},
        {50, 0, "0100000", "1011111", "0100000", "1011111"},
        {67, 0, "0110000", "1001111", "0110000", "1001111"},
        {100, 0, "0111000", "1000111", "0111000", "1000111"},
        {16, 67, "0000000", "1111111", "0000000", "1111111"},
        {67, 67, "0110000", "1001111", "0001100", "1110011"},
    };
    for (const auto& test : cases)
    {
        CAPTURE(test.freezeMs);
        CAPTURE(test.delayMs);
        constexpr int32_t kHitId = 99091401;
        constexpr int32_t kEffectId = 99091402;
        conf::battle::HitDef hit;
        hit.id = kHitId;
        hit.freezeTime = test.freezeMs;
        hit.freezeTimeDelay = test.delayMs;
        hit.hitCounts = 1;
        hit.hitInterval = -1;
        hit.hitMust = 1;
        hit.displacementId = -1;
        ScopedTimingRow<conf::battle::HitDef> hitRow(hit);
        conf::battle::EffectDef effectDef;
        effectDef.id = kEffectId;
        effectDef.hitId = kHitId;
        effectDef.hitTarget = static_cast<int32_t>(conf::battle::EffectHitTarget::Enemy);
        ScopedTimingRow<conf::battle::EffectDef> effectRow(effectDef);

        World forward = makeTimingWorld();
        const Entity attacker = buff_test::spawnActor(forward, 1, 2, 4);
        const Entity target = buff_test::spawnActor(forward, 4, 4, 2);
        forward.ecs().get<IdentityComponent>(attacker).ordinal = 1;
        forward.ecs().get<IdentityComponent>(target).ordinal = 2;
        configureTimingProbe(forward, attacker);
        configureTimingProbe(forward, target);
        forward.ecs().add(target, HitStateComponent{});
        const Entity effect = spawnTimingProbe(forward, SpawnKind::Effect);
        forward.ecs().get<IdentityComponent>(effect).configId = kEffectId;
        EffectInfoComponent effectInfo;
        effectInfo.configId = kEffectId;
        effectInfo.owner = attacker;
        forward.ecs().add(effect, effectInfo);
        forward.ecs().add(effect, HitTrackerComponent{});

        // 只注入一次接触事实，真实调度在 P8 消费；不依赖动画框或碰撞时机。
        // 角色不挂 Intent，避免受击状态切换重置动作时间；本用例不核验受击 FSM。
        forward.ecs().singleton<EventQueue<ContactEvent>>().push({effect, target, ContactPhase::Began, {}});
        const std::array<Entity, 3> probes{attacker, effect, target};
        const std::array<const char*, 3> names{"attacker", "effect", "target"};
        std::array<TimingSample, 3> before;
        std::array<TimingTrace, 3> traces;
        for (size_t index = 0; index < probes.size(); ++index)
            before[index] = sampleTiming(forward, probes[index]);
        forward.tick(FrameInput{forward.frame() + 1, {}, {}, {}});
        REQUIRE(forward.ecs().get<HitTrackerComponent>(effect).hitCount == 1);
        REQUIRE(forward.ecs().get<HitStateComponent>(target).pendingHitDefId == kHitId);
        const auto& actions = forward.ecs().singleton<ScheduledActions>().actions;
        REQUIRE(actions.size() == 1);
        CHECK(actions.front().owner == target);
        CHECK(actions.front().dueMs == Fixed::fromInt(test.delayMs));
        CHECK(actions.front().freezeMs == Fixed::fromInt(test.freezeMs));
        for (size_t index = 0; index < probes.size(); ++index)
        {
            const TimingSample after = sampleTiming(forward, probes[index]);
            CHECK_FALSE(after.paused);
            CHECK(after.staticMs == Fixed{});
            CHECK(after.freezeMs == (probes[index] == target ? Fixed{} : Fixed::fromInt(test.freezeMs)));
            appendTiming(traces[index], before[index], after);
            before[index] = after;
        }
        // 此时源端预算已写入但 paused=false，受击端仍有待执行动作；必须原样恢复。
        World cloned = forward.clone();
        World restored = restoreTimingWorld(forward);
        reportStopFacts(forward, test.freezeMs, test.delayMs);
        for (int frame = 0; frame < kFollowupFrames; ++frame)
        {
            CAPTURE(frame);
            tickTimingBranches(forward, cloned, restored);
            reportStopFacts(forward, test.freezeMs, test.delayMs);
            for (size_t index = 0; index < probes.size(); ++index)
            {
                const TimingSample after = sampleTiming(forward, probes[index]);
                CHECK(sampleTiming(cloned, probes[index]) == after);
                CHECK(sampleTiming(restored, probes[index]) == after);
                appendTiming(traces[index], before[index], after);
                before[index] = after;
            }
        }
        for (size_t index = 0; index < probes.size(); ++index)
        {
            CAPTURE(names[index]);
            reportTiming("Combat freeze_ms=" + std::to_string(test.freezeMs) +
                             " delay_ms=" + std::to_string(test.delayMs) + " endpoint=" + names[index], traces[index]);
            const bool victim = probes[index] == target;
            checkTimingTrace(traces[index], victim ? test.targetPaused : test.sourcePaused,
                             victim ? test.targetAdvanced : test.sourceAdvanced);
            CHECK(before[index].freezeMs == Fixed{});
            CHECK(before[index].staticMs == Fixed{});
        }
        CHECK(forward.ecs().singleton<ScheduledActions>().actions.empty());
    }
}
