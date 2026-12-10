#include "doctest.h"
#include "BuffTestSupport.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/combat/CombatRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
int32_t nextEffectId()
{
    static int32_t n = 99060000;
    return n++;
}

int32_t nextHitId()
{
    static int32_t n = 99070000;
    return n++;
}

template <typename T>
std::vector<T>& table()
{
    return const_cast<std::vector<T>&>(conf::Config::instance().table<T>());
}

template <typename T>
struct TableGuard
{
    std::vector<int32_t> ids;

    ~TableGuard() { clear(); }

    int32_t add(T row)
    {
        const int32_t id = row.id;
        auto& rows       = table<T>();
        const auto it    = std::lower_bound(rows.begin(), rows.end(), id,
                                            [](const T& value, int32_t key) { return value.id < key; });
        if (it != rows.end() && it->id == id)
            *it = std::move(row);
        else
            rows.insert(it, std::move(row));
        ids.push_back(id);
        return id;
    }

    void clear()
    {
        auto& rows = table<T>();
        for (const int32_t id : ids)
            std::erase_if(rows, [id](const T& row) { return row.id == id; });
        ids.clear();
    }
};

HitDef intervalHit(int32_t id, int32_t hitCounts, int32_t hitInterval)
{
    HitDef hit;
    hit.id          = id;
    hit.hitType     = -1;
    hit.hitCounts   = hitCounts;
    hit.hitInterval = hitInterval;
    hit.hitMust     = 1;
    return hit;
}

EffectDef effectWithHit(int32_t id, int32_t hitId)
{
    EffectDef effect;
    effect.id          = id;
    effect.hitId       = hitId;
    effect.hitTarget   = static_cast<int32_t>(EffectHitTarget::Enemy);
    effect.autoRelease = 1;
    return effect;
}

SpawnRequest effectRequest(int32_t effectId, Entity owner)
{
    SpawnRequest request;
    request.kind     = SpawnKind::Effect;
    request.configId = effectId;
    request.owner    = owner;
    request.position = {};
    return request;
}

void pushContact(World& world, Entity effect, Entity target)
{
    world.ecs().singleton<EventQueue<ContactEvent>>().push({effect, target, ContactPhase::Began, {}});
}

bool gated(World& world, Entity effect, Entity target)
{
    combat::rules::HitContext ctx;
    return combat::rules::gate(world, {effect, target, ContactPhase::Began, {}}, ctx);
}
}  // namespace

TEST_CASE("hit interval: per-frame hitCount limit resets after PauseTick")
{
    Harness h;
    TableGuard<EffectDef> effects;
    TableGuard<HitDef> hits;

    const Entity enemy2 = spawnActor(h.world, 4, 4, 2);
    const Entity enemy3 = spawnActor(h.world, 4, 4, 2);
    for (const Entity target : {h.other, enemy2, enemy3})
        h.world.ecs().add(target, HitStateComponent{});

    const int32_t hitId = nextHitId();
    hits.add(intervalHit(hitId, 2, 1000));
    const int32_t effectId = nextEffectId();
    effects.add(effectWithHit(effectId, hitId));

    const Entity effect =
        life::rules::materialize(h.world, effectRequest(effectId, h.self), SpawnStage::EffectTimeline);
    REQUIRE(effect.value != 0);

    pushContact(h.world, effect, h.other);
    pushContact(h.world, effect, enemy2);
    pushContact(h.world, effect, enemy3);
    runCombat(h.world);

    auto& tracker = h.world.ecs().get<HitTrackerComponent>(effect);
    CHECK(tracker.hitCount == 2);
    CHECK(tracker.hitTargets.empty());
    CHECK(tracker.hitInterval == Fixed::fromInt(1000));
    CHECK_FALSE(gated(h.world, effect, enemy3));
    h.world.ecs().singleton<EventQueue<ContactEvent>>().clear();

    runPauseTick(h.world);
    CHECK(tracker.hitCount == 0);
    CHECK(tracker.hitInterval == Fixed::fromInt(1000) - h.world.ecs().singleton<WorldClock>().dtMs);
    CHECK_FALSE(gated(h.world, effect, h.other));
    CHECK_FALSE(gated(h.world, effect, enemy2));

    tracker.hitInterval = {};
    CHECK(gated(h.world, effect, h.other));
    CHECK(gated(h.world, effect, enemy3));

    pushContact(h.world, effect, h.other);
    pushContact(h.world, effect, enemy3);
    runCombat(h.world);
    CHECK(tracker.hitCount == 2);
}

TEST_CASE("hit interval -1: PauseTick clears hitCount but keeps per-target dedup")
{
    Harness h;
    TableGuard<EffectDef> effects;
    TableGuard<HitDef> hits;

    const Entity enemy2 = spawnActor(h.world, 4, 4, 2);
    h.world.ecs().add(h.other, HitStateComponent{});
    h.world.ecs().add(enemy2, HitStateComponent{});

    const int32_t hitId = nextHitId();
    hits.add(intervalHit(hitId, -1, -1));
    const int32_t effectId = nextEffectId();
    effects.add(effectWithHit(effectId, hitId));

    const Entity effect =
        life::rules::materialize(h.world, effectRequest(effectId, h.self), SpawnStage::EffectTimeline);
    REQUIRE(effect.value != 0);

    pushContact(h.world, effect, h.other);
    runCombat(h.world);
    auto& tracker = h.world.ecs().get<HitTrackerComponent>(effect);
    CHECK(tracker.hitCount == 1);
    REQUIRE(tracker.hitTargets.size() == 1);
    CHECK(tracker.hitTargets.front() == h.other);

    runPauseTick(h.world);
    CHECK(tracker.hitCount == 0);
    CHECK(tracker.hitTargets.size() == 1);
    CHECK_FALSE(gated(h.world, effect, h.other));
    CHECK(gated(h.world, effect, enemy2));
}

TEST_CASE("hit interval PauseTick still clears hitCount while the effect is frozen")
{
    Harness h;
    const Entity effect = h.world.ecs().create();
    h.world.ecs().add(effect, PauseComponent{});
    HitTrackerComponent tracker;
    tracker.hitCount    = 3;
    tracker.hitInterval = Fixed::fromInt(500);
    h.world.ecs().add(effect, tracker);

    auto& pause      = h.world.ecs().get<PauseComponent>(effect);
    pause.freezeMs   = Fixed::fromInt(200);
    const Fixed dt   = h.world.ecs().singleton<WorldClock>().dtMs;
    runPauseTick(h.world);

    const auto& after = h.world.ecs().get<HitTrackerComponent>(effect);
    CHECK(after.hitCount == 0);
    CHECK(after.hitInterval == Fixed::fromInt(500));
    CHECK(h.world.ecs().get<PauseComponent>(effect).paused);
    CHECK(h.world.ecs().get<PauseComponent>(effect).freezeMs == Fixed::fromInt(200) - dt);
}
