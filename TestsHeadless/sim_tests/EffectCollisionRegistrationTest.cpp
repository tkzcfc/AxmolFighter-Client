#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/MotionPlayer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/anim/HitboxRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/room/RoomWarning.h"

#include <algorithm>
#include <string>
#include <variant>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 真实打包资源、唯一随机流和完整调度；房间导演与 AI 不参与几何夹具。
World registrationWorld()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.seed = 31;
    setup.aiEnabled = false;
    World world;
    REQUIRE(world.init(setup));
    REQUIRE(world.drawPolicy() == nullptr);
    return world;
}

// 保留职业角色的真实动作、属性、阵营掩码与组件装配，不修改配置或框体。
Entity registrationRole(World& world, EntityCamp camp = EntityCamp::Our)
{
    SpawnRequest request;
    request.kind = SpawnKind::Role;
    request.configId = 101;
    request.level = 1;
    request.camp = static_cast<int32_t>(camp);
    const Entity entity = life::rules::materialize(world, request, SpawnStage::Room);
    REQUIRE(world.ecs().alive(entity));
    return entity;
}

void tick(World& world)
{
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

// 在真实出生同步点装配，出生 Buff 与首片段也通过这次完整帧发出。
Entity birthEffect(World& world, Entity owner, int32_t configId)
{
    SpawnRequest request;
    request.kind = SpawnKind::Effect;
    request.configId = configId;
    request.owner = owner;
    request.position = world.ecs().get<TransformComponent>(owner).position;
    request.vectorX = "1"_fx;
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(request);
    tick(world);
    Entity effect;
    world.ecs().each<IdentityComponent, EffectInfoComponent>(
        [&](Entity entity, const IdentityComponent& identity, const EffectInfoComponent& info) {
            if (identity.born.frame == world.frame() && info.configId == configId && info.owner == owner)
            {
                REQUIRE(effect.value == 0);
                effect = entity;
            }
        });
    REQUIRE(world.ecs().alive(effect));
    const auto& def = conf::Config::instance().get<EffectDef>(configId);
    REQUIRE_FALSE(def.clips.empty());
    CHECK(world.ecs().get<ActionTimelineComponent>(effect).clips == def.clips);
    CHECK(world.ecs().get<LifetimeComponent>(effect).autoRelease == def.autoRelease);
    CHECK(world.ecs().get<HitboxesComponent>(effect).sampledFrame == world.frame());
    const auto motion = world.ecs().get<MotionStateComponent>(effect);
    MotionPlayer player;
    REQUIRE(player.bind(motion.motionFile));
    REQUIRE(player.play(motion.motionName, motion.entryId, motion.loop));
    REQUIRE(player.getDurationMs() > 0);
    return effect;
}

std::string semanticKey(const World& world, Entity entity)
{
    const auto& identity = world.ecs().get<IdentityComponent>(entity);
    return std::string(identity.kind == SpawnKind::Effect ? "fx:" : "role:") +
           std::to_string(identity.configId) + '#' + std::to_string(identity.ordinal);
}

int traceCount(const World& world, const std::string& exact)
{
    return static_cast<int>(std::count(world.traceLines().begin(), world.traceLines().end(), exact));
}

bool hasTracePrefix(const World& world, const std::string& prefix)
{
    return std::any_of(world.traceLines().begin(), world.traceLines().end(),
                       [&](const std::string& line) { return line.starts_with(prefix); });
}

// 拷贝观察值，避免跨帧保留向量中的实例引用。
BuffInstance birthBuff(const World& world, Entity holder)
{
    const auto& instances = world.ecs().get<BuffListComponent>(holder).instances;
    const auto found = std::find_if(instances.begin(), instances.end(), [](const BuffInstance& instance) {
        return instance.id == 11960 && !instance.removing;
    });
    REQUIRE(found != instances.end());
    CHECK(std::count_if(instances.begin(), instances.end(), [](const BuffInstance& instance) {
        return instance.id == 11960 && !instance.removing;
    }) == 1);
    return *found;
}

bool overlaps(const std::vector<WorldBox>& attack, const std::vector<WorldBox>& damage)
{
    for (const auto& first : attack)
        for (const auto& second : damage)
            if (worldBoxesOverlap(first, second, nullptr))
                return true;
    return false;
}

// 两个方向都来自已采样的原生 hitbox 轨道，不能以空受击数组证明入站排除。
void requireNativeBothWays(const World& world, Entity effect, Entity role)
{
    const auto& boxes = world.ecs().get<HitboxesComponent>(effect);
    const auto& body = world.ecs().get<HitboxesComponent>(role);
    REQUIRE_FALSE(boxes.attack.empty());
    REQUIRE_FALSE(boxes.damage.empty());
    REQUIRE_FALSE(body.attack.empty());
    REQUIRE_FALSE(body.damage.empty());
    REQUIRE(overlaps(boxes.attack, body.damage));
    REQUIRE(overlaps(body.attack, boxes.damage));
    const auto& first = world.ecs().get<IdentityComponent>(effect);
    const auto& second = world.ecs().get<IdentityComponent>(role);
    REQUIRE(hasAny(first.hostileMask, second.camp));
    REQUIRE(hasAny(second.hostileMask, first.camp));
}

bool remembers(const World& world, Entity source, Entity target)
{
    const auto* memory = world.ecs().tryGet<ContactMemoryComponent>(source);
    return memory && std::find(memory->contacts.begin(), memory->contacts.end(), target) != memory->contacts.end();
}

// 主分支已完成真实帧；观察副本只重查同一原生几何，保留主分支的帧末事实与状态。
std::vector<ContactEvent> sampledContacts(const World& world)
{
    REQUIRE(world.ecs().singleton<EventQueue<ContactEvent>>().empty());
    World observed = world.clone();
    const uint64_t rngBefore = hashCanonical(observed.ecs().singleton<RngState>());
    runCollision(observed);
    CHECK(hashCanonical(observed.ecs().singleton<RngState>()) == rngBefore);
    return observed.ecs().singleton<EventQueue<ContactEvent>>().items;
}

void checkUnregistered(const World& world, Entity effect)
{
    world.ecs().each<ContactMemoryComponent>([&](Entity source, const ContactMemoryComponent& memory) {
        if (source == effect)
            CHECK(memory.contacts.empty());
        CHECK(std::find(memory.contacts.begin(), memory.contacts.end(), effect) == memory.contacts.end());
    });
    const auto contacts = sampledContacts(world);
    CHECK(std::none_of(contacts.begin(), contacts.end(), [&](const ContactEvent& event) {
        return event.a == effect || event.b == effect;
    }));
}

std::vector<uint8_t> serialized(const World& world)
{
    ByteBuffer bytes;
    world.serialize(bytes);
    return {bytes.data(), bytes.data() + bytes.len()};
}

World restore(const World& world)
{
    ByteBuffer bytes;
    world.serialize(bytes);
    bytes.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(bytes));
    REQUIRE(restored.hash() == world.hash());
    return restored;
}

void checkMatched(const World& world, const World& other)
{
    CHECK(other.frame() == world.frame());
    CHECK(other.hash() == world.hash());
    CHECK(serialized(other) == serialized(world));
    CHECK(hashCanonical(other.ecs().singleton<RngState>()) == hashCanonical(world.ecs().singleton<RngState>()));
    CHECK(other.traceLines() == world.traceLines());
}
}  // namespace

TEST_CASE("S5 natural registration: unchanged no-Hit effects keep birth Buff and native geometry without contacts")
{
    int32_t effectId = 920910;
    SUBCASE("920910") {}
    SUBCASE("920980") { effectId = 920980; }
    World world = registrationWorld();
    const Entity owner = registrationRole(world);
    tick(world);
    const auto& def = conf::Config::instance().get<EffectDef>(effectId);
    REQUIRE(conf::Config::instance().find<HitDef>(def.hitId) == nullptr);
    REQUIRE(std::find(def.buffId.begin(), def.buffId.end(), 11960) != def.buffId.end());
    REQUIRE(def.autoRelease == 1);
    const Entity effect = birthEffect(world, owner, effectId);
    const std::string added = "buff + " + semanticKey(world, owner) + " 11960";
    const auto original = birthBuff(world, owner);
    REQUIRE(traceCount(world, added) == 1);
    REQUIRE(original.stacks == 1);
    int admissions = 1;
    int nativeFrames = 0;
    bool completedMotion = false;
    Fixed previousMotion;
    Fixed previousInterval = original.interval;
    const uint64_t birthRng = hashCanonical(world.ecs().singleton<RngState>());
    for (int frame = 0; frame < 16 && world.ecs().alive(effect); ++frame)
    {
        requireNativeBothWays(world, effect, owner);
        ++nativeFrames;
        const auto motion = world.ecs().get<MotionStateComponent>(effect);
        CHECK(motion.timeMs >= previousMotion);
        previousMotion = motion.timeMs;
        completedMotion = completedMotion || motion.completedLoops > 0;
        CHECK(world.ecs().get<HitboxesComponent>(effect).sampledFrame == world.frame());
        CHECK(world.ecs().get<ActionTimelineComponent>(effect).clips == def.clips);
        CHECK(world.ecs().get<HitTrackerComponent>(effect).hitCount == 0);
        checkUnregistered(world, effect);
        tick(world);
        admissions += traceCount(world, added);
        const auto current = birthBuff(world, owner);
        CHECK(current.serial == original.serial);
        CHECK(current.stacks == original.stacks);
        CHECK(current.maxInterval == original.maxInterval);
        CHECK(current.interval > previousInterval);
        previousInterval = current.interval;
        CHECK(hashCanonical(world.ecs().singleton<RngState>()) == birthRng);
    }
    CHECK(nativeFrames >= 2);
    CHECK(completedMotion);
    CHECK_FALSE(world.ecs().alive(effect));
    CHECK(world.ecs().alive(owner));
    CHECK(admissions == 1);
    checkUnregistered(world, effect);
}

TEST_CASE("S5 natural registration: resolved ordinary and hitType minus one effects retain native contacts")
{
    int32_t effectId = 920000;
    bool noDamage = false;
    SUBCASE("920000 resolves ordinary Hit920000") {}
    SUBCASE("920430 resolves no-damage Hit920280") { effectId = 920430; noDamage = true; }
    World world = registrationWorld();
    const Entity owner = registrationRole(world);
    const Entity target = registrationRole(world, EntityCamp::Enemy);
    tick(world);
    const auto& def = conf::Config::instance().get<EffectDef>(effectId);
    const auto* hit = conf::Config::instance().find<HitDef>(def.hitId);
    REQUIRE(hit != nullptr);
    REQUIRE(def.hitId == (noDamage ? 920280 : 920000));
    REQUIRE(hit->hitType == (noDamage ? -1 : 0));
    REQUIRE(hit->hitInterval == -1);
    const Fixed hp = world.ecs().get<HealthComponent>(target).hp;
    bool accepted = false;
    // 原生属性闪避允许 MISS；有限次真实出生继续抽取既有随机流，不改抽样策略或统计规则。
    for (int attempt = 0; attempt < 8 && !accepted; ++attempt)
    {
        const Entity effect = birthEffect(world, owner, effectId);
        const std::string key = semanticKey(world, effect);
        const std::string hitPrefix = "hit " + key + ' ' + semanticKey(world, target) + ' ';
        for (int frame = 0; frame < 12 && world.ecs().alive(effect) && !accepted; ++frame)
        {
            tick(world);
            if (!world.ecs().alive(effect))
                break;
            const bool actualHit = traceCount(world, hitPrefix + std::to_string(hit->id) + " hit") == 1;
            accepted = noDamage ? world.ecs().get<HitStateComponent>(target).beHitEffectId == effectId : actualHit;
            if (!accepted)
                continue;
            requireNativeBothWays(world, effect, target);
            CHECK(remembers(world, effect, target));
            const auto& tracker = world.ecs().get<HitTrackerComponent>(effect);
            CHECK(tracker.hitCount == 1);
            CHECK(tracker.hitTargets == std::vector<Entity>{target});
            const auto contacts = sampledContacts(world);
            CHECK(std::any_of(contacts.begin(), contacts.end(), [&](const ContactEvent& event) {
                return event.a == effect && event.b == target && event.phase == ContactPhase::Continue;
            }));
            if (noDamage)
            {
                CHECK(world.ecs().get<HealthComponent>(target).hp == hp);
                CHECK(world.ecs().get<HitStateComponent>(target).pendingHitDefId == 0);
                CHECK(world.ecs().get<RoleStateComponent>(target).state == RoleStateId::Idle);
                CHECK_FALSE(hasTracePrefix(world, hitPrefix));
                CHECK(std::none_of(world.ecs().singleton<PresentationEvents>().events.begin(),
                                   world.ecs().singleton<PresentationEvents>().events.end(),
                                   [&](const PresentationEvent& event) {
                                       return event.entity == target && std::holds_alternative<HitImpact>(event.payload);
                                   }));
            }
            else
            {
                CHECK(world.ecs().get<HealthComponent>(target).hp < hp);
                CHECK(world.ecs().get<HitStateComponent>(target).pendingHitDefId == hit->id);
                CHECK(std::any_of(world.ecs().singleton<PresentationEvents>().events.begin(),
                                  world.ecs().singleton<PresentationEvents>().events.end(),
                                  [&](const PresentationEvent& event) {
                                      return event.entity == target && std::holds_alternative<HitImpact>(event.payload);
                                  }));
            }
        }
    }
    REQUIRE_MESSAGE(accepted, "A bounded native effect contact must reach accepted resolution");
}

TEST_CASE("S5 natural registration: cached native geometry respects no-Hit exclusion through warning and restore")
{
    int32_t noHitId = 920910;
    SUBCASE("920910 frozen native collider") {}
    SUBCASE("920980 frozen native collider") { noHitId = 920980; }
    World world = registrationWorld();
    const Entity owner = registrationRole(world);
    const Entity target = registrationRole(world, EntityCamp::Enemy);
    tick(world);
    const Entity absent = birthEffect(world, owner, noHitId);
    world.ecs().get<PauseComponent>(absent).freezeMs = "1000"_fx;
    const Entity valid = birthEffect(world, owner, 920430);
    world.ecs().get<PauseComponent>(valid).freezeMs = "1000"_fx;
    requireNativeBothWays(world, absent, owner);
    requireNativeBothWays(world, valid, target);
    checkUnregistered(world, absent);
    auto& warning = world.ecs().singleton<mugen::sim::RoomState>().warning;
    warning.phase = BossWarningPhase::BossBlocking;
    warning.startFrame = world.frame();
    warning.durationFrames = 4;
    const uint64_t absentBoxes = hashCanonical(world.ecs().get<HitboxesComponent>(absent));
    const uint64_t validBoxes = hashCanonical(world.ecs().get<HitboxesComponent>(valid));
    const uint64_t ownerBoxes = hashCanonical(world.ecs().get<HitboxesComponent>(owner));
    const uint64_t targetBoxes = hashCanonical(world.ecs().get<HitboxesComponent>(target));
    const uint64_t absentMotion = hashCanonical(world.ecs().get<MotionStateComponent>(absent));
    const uint64_t validMotion = hashCanonical(world.ecs().get<MotionStateComponent>(valid));
    const uint64_t absentTimeline = hashCanonical(world.ecs().get<ActionTimelineComponent>(absent));
    const uint64_t validTimeline = hashCanonical(world.ecs().get<ActionTimelineComponent>(valid));
    const auto original = birthBuff(world, owner);
    const std::string added = "buff + " + semanticKey(world, owner) + " 11960";
    World cloned = world.clone();
    World restored = restore(world);
    for (int frame = 0; frame < 3; ++frame)
    {
        const FrameInput input{world.frame() + 1, {}, {}, {}};
        world.tick(input);
        cloned.tick(input);
        restored.tick(input);
        checkMatched(world, cloned);
        checkMatched(world, restored);
        for (const World* branch : {&world, &cloned, &restored})
        {
            REQUIRE(branch->ecs().alive(absent));
            REQUIRE(branch->ecs().alive(valid));
            CHECK(room::rules::bossWarningBlocking(*branch));
            CHECK(branch->ecs().get<PauseComponent>(absent).paused);
            CHECK(branch->ecs().get<PauseComponent>(valid).paused);
            CHECK(hashCanonical(branch->ecs().get<HitboxesComponent>(absent)) == absentBoxes);
            CHECK(hashCanonical(branch->ecs().get<HitboxesComponent>(valid)) == validBoxes);
            CHECK(hashCanonical(branch->ecs().get<HitboxesComponent>(owner)) == ownerBoxes);
            CHECK(hashCanonical(branch->ecs().get<HitboxesComponent>(target)) == targetBoxes);
            CHECK(hashCanonical(branch->ecs().get<MotionStateComponent>(absent)) == absentMotion);
            CHECK(hashCanonical(branch->ecs().get<MotionStateComponent>(valid)) == validMotion);
            CHECK(hashCanonical(branch->ecs().get<ActionTimelineComponent>(absent)) == absentTimeline);
            CHECK(hashCanonical(branch->ecs().get<ActionTimelineComponent>(valid)) == validTimeline);
            checkUnregistered(*branch, absent);
            CHECK(remembers(*branch, valid, target));
            CHECK(remembers(*branch, owner, target));
            const auto& tracker = branch->ecs().get<HitTrackerComponent>(valid);
            CHECK(tracker.hitCount == (frame == 0 ? 1 : 0));
            CHECK(tracker.hitTargets == std::vector<Entity>{target});
            const auto contacts = sampledContacts(*branch);
            CHECK(std::any_of(contacts.begin(), contacts.end(), [&](const ContactEvent& event) {
                return event.a == valid && event.b == target && event.phase == ContactPhase::Continue;
            }));
            CHECK(traceCount(*branch, added) == 0);
            const auto current = birthBuff(*branch, owner);
            CHECK(current.serial == original.serial);
            CHECK(current.stacks == original.stacks);
        }
    }
}
