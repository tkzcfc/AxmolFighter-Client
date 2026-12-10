#include "BuffTestSupport.h"
#include "mugen/avatar/AvatarPaths.h"
#include "mugen/avatar/MotionPlayer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/life/EntityFactory.h"

#include <algorithm>
#include <utility>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
constexpr int32_t kDummyRole = 310348;

World makeWorld()
{
    buff_test::loadAssets();
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    World world;
    WorldSetup setup;
    setup.seed = 31;
    setup.aiEnabled = false;
    REQUIRE(world.init(setup));
    return world;
}

Entity spawnRole(World& world, int32_t roleId, Entity owner = {}, int32_t lifetimeMs = 0,
                 EntityCamp camp = EntityCamp::Our)
{
    REQUIRE(conf::Config::instance().find<RoleDef>(roleId) != nullptr);
    SpawnRequest request;
    request.kind = SpawnKind::Role;
    request.configId = roleId;
    request.owner = owner;
    request.lifetimeMs = lifetimeMs;
    request.level = 1;
    request.camp = static_cast<int32_t>(camp);
    request.position.x = owner.value == 0 ? "-1000"_fx : "1000"_fx;
    const Entity entity = life::rules::materialize(world, request, SpawnStage::Lifecycle);
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(world.ecs().get<HealthComponent>(entity).hp > Fixed{});
    return entity;
}

Entity spawnOwner(World& world, EntityCamp camp = EntityCamp::Our)
{
    const auto roleId = character_class::defaultRoleId(CharacterClass::kSwordman);
    REQUIRE(roleId.has_value());
    return spawnRole(world, *roleId, {}, 0, camp);
}

void tick(World& world)
{
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

// Timer input is changed only on an existing positive-lifetime factory role.
void armExpiry(World& world, Entity entity)
{
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(world.ecs().has<SummonComponent>(entity));
    REQUIRE(world.ecs().get<SummonComponent>(entity).remainingMs > Fixed{});
    world.ecs().get<SummonComponent>(entity).remainingMs = kLogicDtMs;
}

void requireAnnounced(const World& world, Entity entity)
{
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(world.ecs().get<HealthComponent>(entity).dead);
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).deathAnnounced);
    REQUIRE_FALSE(world.ecs().has<DespawningComponent>(entity));
}

// Return a value: no instance reference survives a public mutation.
BuffInstance instance(World& world, Entity holder, int32_t id)
{
    REQUIRE(world.ecs().alive(holder));
    const auto* found = buff_test::findBuff(world, holder, id);
    REQUIRE(found != nullptr);
    return *found;
}

void requireHook(const World& world, Entity summoned, Entity holder, uint32_t serial)
{
    REQUIRE(world.ecs().alive(summoned));
    CHECK(world.ecs().get<BuffListComponent>(summoned).summonDeathHook.holder == holder);
    CHECK(world.ecs().get<BuffListComponent>(summoned).summonDeathHook.serial == serial);
}

Fixed sourceStat(const World& world, Entity holder, uint32_t serial, BuffStat stat)
{
    REQUIRE(world.ecs().alive(holder));
    Fixed value;
    for (const auto& mod : world.ecs().get<StatsComponent>(holder).mods)
        if (mod.source == serial && mod.stat == static_cast<int32_t>(stat))
            value += mod.value;
    return value;
}

Fixed ep(const World& world, Entity holder)
{
    REQUIRE(world.ecs().alive(holder));
    return world.ecs().get<HealthComponent>(holder).ep;
}

int32_t admit(World& world, Entity holder, buff_test::BuffDefGuard& defs, BuffDef def)
{
    REQUIRE(world.ecs().alive(holder));
    const int32_t id = defs.add(std::move(def));
    BuffContext context;
    context.applicator = holder;
    buff::rules::admit(world, holder, id, context);
    REQUIRE(buff_test::findBuff(world, holder, id) != nullptr);
    return id;
}

int32_t addAbility(buff_test::AbilityDefGuard& defs)
{
    AbilityDef def;
    def.id = buff_test::nextAbilityId();
    def.status = LowerStatus::Lowered;
    def.probability = "100"_fx;
    return defs.add(std::move(def));
}

// Authored consumer fixtures do not establish an ordinary gameplay grant chain.
BuffDef linkDef(int32_t ability, int32_t roleId = kDummyRole)
{
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    def.admission.target = 1;
    def.persistent.push_back(buff_test::statOp(BuffStat::AvoidHurt, buff_test::constVal("0.2"_fx), true));
    BuffOp lock;
    lock.kind = BuffOpKind::HpLock;
    lock.value = buff_test::constVal("10"_fx);
    def.persistent.push_back(lock);
    BuffOp abilityOp;
    abilityOp.kind = BuffOpKind::Ability;
    abilityOp.i0 = ability;
    def.persistent.push_back(abilityOp);
    BuffOp link;
    link.kind = BuffOpKind::SummonLink;
    link.summonRoleId = roleId;
    def.persistent.push_back(link);
    return def;
}

int32_t addPulse(buff_test::BuffDefGuard& defs, Fixed amount = "1"_fx)
{
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    def.admission.subType = -1;
    def.admission.target = 1;
    def.onEnter.push_back(buff_test::resourceOp(ResourceId::Ep, buff_test::constVal(amount)));
    return defs.add(std::move(def));
}

BuffDef rattleDef(int32_t ability, int32_t child)
{
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    def.admission.target = 1;
    BuffOp rattle;
    rattle.kind = BuffOpKind::OnSummonDeath;
    rattle.i0 = ability;
    rattle.ids = {child};
    def.persistent.push_back(rattle);
    return def;
}

BuffOp applySelf(int32_t id)
{
    BuffOp op;
    op.kind = BuffOpKind::Apply;
    op.to = ApplyTo::Self;
    op.ids = {id};
    return op;
}

std::vector<uint8_t> bytes(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    return {buffer.data(), buffer.data() + buffer.len()};
}

World restore(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    buffer.resetPosition();
    World result;
    REQUIRE(result.deserialize(buffer));
    return result;
}

void requireMatched(const World& expected, const World& actual)
{
    CHECK(actual.frame() == expected.frame());
    CHECK(actual.hash() == expected.hash());
    CHECK(hashCanonical(actual.ecs().singleton<RngState>()) == hashCanonical(expected.ecs().singleton<RngState>()));
    CHECK(bytes(actual) == bytes(expected));
}

// Independent ordinary-combat control: select the already established real Summon motion shape.
// The packed/permanent/timed identity tests below always use 310348 instead.
int32_t ordinarySummonRole()
{
    const auto& config = conf::Config::instance();
    for (const auto& row : config.table<RoleDef>())
    {
        if (row.roleType != static_cast<int32_t>(EntityRoleType::kSummon) || row.hitDisplacementId != -1 ||
            std::any_of(row.buffIds.begin(), row.buffIds.end(), [](int32_t id) { return id > 0; }))
            continue;
        const auto* spine = config.find<conf::ResSpineConfig>(row.resSpineId);
        if (!spine)
            continue;
        MotionPlayer player;
        if (player.bind(AvatarPaths::motionFileFromSpine(spine->fileName)) &&
            player.play(role::motionName(RoleStateId::Hit), {}, false) &&
            player.play(role::motionName(RoleStateId::Death), {}, false))
            return row.id;
    }
    REQUIRE_MESSAGE(false, "A summon with ordinary hit and death motions is required");
    return 0;
}

void driveHitUp(World& world, Entity target)
{
    int32_t hitId = 0;
    for (const auto& hit : conf::Config::instance().table<HitDef>())
    {
        const auto* displacement = conf::Config::instance().find<conf::DisplacementConfig>(hit.displacementId);
        if (hit.hitType == 1 && hit.displacementId > 0 && displacement &&
            (displacement->gravity != Fixed{} ||
             (displacement->velocity.size() > 1 && displacement->velocity[1] != Fixed{})))
        {
            hitId = hit.id;
            break;
        }
    }
    REQUIRE(hitId > 0);
    const HitDef hit = conf::Config::instance().get<HitDef>(hitId);
    REQUIRE(world.ecs().alive(target));
    world.ecs().get<HitStateComponent>(target).pendingHitDefId = hit.id;
    world.ecs().get<HitStateComponent>(target).pendingHitType = hit.hitType;
    world.ecs().get<HitStateComponent>(target).pendingDisplacementId = hit.displacementId;
    world.ecs().get<HitStateComponent>(target).pendingTowardX = 1;
    world.ecs().get<HitStateComponent>(target).stiffTime = Fixed::fromInt(hit.stiffTime);
    tick(world);
    REQUIRE(world.ecs().alive(target));
    REQUIRE(world.ecs().get<RoleStateComponent>(target).state == RoleStateId::Hit);
    for (int frame = 0; frame < 480; ++frame)
    {
        REQUIRE(world.ecs().alive(target));
        if (world.ecs().get<RoleStateComponent>(target).state == RoleStateId::HitUp)
            break;
        tick(world);
    }
    REQUIRE(world.ecs().alive(target));
    REQUIRE(world.ecs().get<RoleStateComponent>(target).state == RoleStateId::HitUp);
    REQUIRE_FALSE(world.ecs().get<HealthComponent>(target).dead);
}

Entity queueCombatHit(World& world, Entity attacker, Entity target)
{
    int32_t effectId = 0;
    for (const auto& effect : conf::Config::instance().table<EffectDef>())
    {
        const auto* hit = conf::Config::instance().find<HitDef>(effect.hitId);
        if (hit && hit->hitType == 0 && hit->hitCondition == 0 && hit->hurtRate >= "1"_fx &&
            (hit->hitCounts == -1 || hit->hitCounts > 0) &&
            effect.hitTarget == static_cast<int32_t>(EffectHitTarget::Enemy) &&
            std::none_of(effect.debuffId.begin(), effect.debuffId.end(), [](int32_t id) { return id > 0; }))
        {
            effectId = effect.id;
            break;
        }
    }
    REQUIRE(effectId > 0);
    const Entity effect = world.ecs().create();
    IdentityComponent identity;
    identity.kind = SpawnKind::Effect;
    identity.configId = effectId;
    identity.owner = attacker;
    identity.ordinal = world.ecs().singleton<SpawnRegistry>().next(effectId);
    world.ecs().add(effect, identity);
    EffectInfoComponent info;
    info.configId = effectId;
    info.owner = attacker;
    world.ecs().add(effect, info);
    world.ecs().add(effect, TransformComponent{});
    world.ecs().add(effect, HitTrackerComponent{});
    world.ecs().add(effect, PauseComponent{});
    world.ecs().singleton<EventQueue<ContactEvent>>().push({effect, target, ContactPhase::Began, {}});
    return effect;
}
}  // namespace

TEST_CASE("BuffSummonDummy packed rows retain the first-effect role and existing ability key")
{
    buff_test::loadAssets();
    const auto* role = conf::Config::instance().find<RoleDef>(kDummyRole);
    REQUIRE(role != nullptr);
    CHECK(role->roleType == static_cast<int32_t>(EntityRoleType::kSummon));
    for (const int32_t id : {15533203, 15533602, 15533702})
    {
        CAPTURE(id);
        const auto* def = conf::Config::instance().find<BuffDef>(id);
        REQUIRE(def != nullptr);
        REQUIRE(def->status == LowerStatus::Lowered);
        int links = 0;
        int abilities = 0;
        for (const auto& op : def->persistent)
        {
            if (op.kind == BuffOpKind::SummonLink)
            {
                ++links;
                CHECK(op.summonRoleId == kDummyRole);
            }
            if (op.kind == BuffOpKind::Ability)
            {
                ++abilities;
                CHECK(op.i0 == 550030);
                REQUIRE(conf::Config::instance().find<AbilityDef>(op.i0) != nullptr);
            }
        }
        CHECK(links == 1);
        CHECK(abilities == 1);
    }
}

TEST_CASE("BuffSummonDummy pending factory binding chooses first eligible and never rebinds recycled handles")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity other = spawnOwner(world);
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    const int32_t link = admit(world, owner, defs, linkDef(key));
    REQUIRE(instance(world, owner, link).latched);
    CHECK(instance(world, owner, link).boundSummon.value == 0);
    tick(world);
    CHECK(instance(world, owner, link).boundSummon.value == 0);

    const Entity wrongOwner = spawnRole(world, kDummyRole, other);
    const Entity indirect = spawnRole(world, kDummyRole, wrongOwner);
    const int32_t ownerRole = world.ecs().get<IdentityComponent>(owner).configId;
    const Entity wrongConfig = spawnRole(world, ownerRole, owner);
    // Identity-only public ECS distractors isolate kind/type gates; eligible candidates use the factory.
    for (const bool wrongKind : {true, false})
    {
        const Entity decoy = world.ecs().create();
        IdentityComponent identity;
        identity.kind = wrongKind ? SpawnKind::Effect : SpawnKind::Role;
        identity.roleType = wrongKind ? EntityRoleType::kSummon : EntityRoleType::kMonster;
        identity.configId = kDummyRole;
        identity.owner = owner;
        world.ecs().add(decoy, identity);
    }
    tick(world);
    CHECK(instance(world, owner, link).boundSummon.value == 0);
    int32_t lifetime = 0;
    SUBCASE("permanent factory role has no timed component") {}
    SUBCASE("positive-lifetime factory role") { lifetime = 1000000; }
    const Entity first = spawnRole(world, kDummyRole, owner, lifetime);
    REQUIRE(world.ecs().get<IdentityComponent>(first).kind == SpawnKind::Role);
    REQUIRE(world.ecs().get<IdentityComponent>(first).roleType == EntityRoleType::kSummon);
    REQUIRE(world.ecs().get<IdentityComponent>(first).configId == kDummyRole);
    REQUIRE(world.ecs().get<IdentityComponent>(first).owner == owner);
    CHECK(world.ecs().has<SummonComponent>(first) == (lifetime > 0));
    const Entity second = spawnRole(world, kDummyRole, owner, lifetime);
    tick(world);
    REQUIRE(instance(world, owner, link).boundSummon == first);
    const uint32_t serial = instance(world, owner, link).serial;
    requireHook(world, first, owner, serial);
    requireHook(world, second, {}, 0);
    for (const Entity decoy : {wrongOwner, indirect, wrongConfig})
        requireHook(world, decoy, {}, 0);

    // Explicit destruction/reuse is controlled stale-handle input, not a natural despawn claim.
    world.ecs().destroy(first);
    world.ecs().flushDestroyed();
    REQUIRE_FALSE(world.ecs().alive(first));
    const Entity recycled = spawnRole(world, kDummyRole, owner, lifetime);
    REQUIRE(recycled.index() == first.index());
    REQUIRE(recycled.generation() != first.generation());
    for (int frame = 0; frame < 3; ++frame)
    {
        tick(world);
        CHECK(instance(world, owner, link).boundSummon == first);
        CHECK_FALSE(instance(world, owner, link).summonByeFired);
        requireHook(world, second, {}, 0);
        requireHook(world, recycled, {}, 0);
    }
}

TEST_CASE("BuffSummonDummy first AfterHit activation distinguishes installation from admission order")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnRole(world, kDummyRole, owner);
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    bool delayed = false;
    SUBCASE("Enter A then Enter B installs B") {}
    SUBCASE("earlier inactive A first begins after B installs A") { delayed = true; }
    auto first = linkDef(key);
    if (delayed)
    {
        first.lifecycle.executeType = 3;
        first.activation.beginOn = TriggerPoint::AfterHit;
        first.activation.latchOn = static_cast<int32_t>(BuffHook::Begin);
    }
    const int32_t a = admit(world, owner, defs, std::move(first));
    const uint32_t serialA = instance(world, owner, a).serial;
    const int32_t b = admit(world, owner, defs, linkDef(key));
    const uint32_t serialB = instance(world, owner, b).serial;
    REQUIRE(serialA < serialB);
    REQUIRE(instance(world, owner, b).boundSummon == summoned);
    requireHook(world, summoned, owner, serialB);
    tick(world);
    if (delayed)
    {
        REQUIRE_FALSE(instance(world, owner, a).active);
        REQUIRE_FALSE(instance(world, owner, a).latched);
        REQUIRE(instance(world, owner, a).boundSummon.value == 0);
        CHECK(sourceStat(world, owner, serialA, BuffStat::AvoidHurt) == Fixed{});
        BuffContext hit;
        hit.target = summoned;
        buff::rules::fire(world, owner, TriggerPoint::AfterHit, hit);
        REQUIRE(instance(world, owner, a).active);
        REQUIRE(instance(world, owner, a).latched);
    }
    REQUIRE(instance(world, owner, a).boundSummon == summoned);
    REQUIRE(instance(world, owner, b).boundSummon == summoned);
    requireHook(world, summoned, owner, delayed ? serialA : serialB);
    CHECK(sourceStat(world, owner, serialA, BuffStat::AvoidHurt) == "0.2"_fx);
    CHECK(sourceStat(world, owner, serialB, BuffStat::AvoidHurt) == "0.2"_fx);
}

TEST_CASE("BuffSummonDummy targeted logical death and loser Exit respect the installed remote token")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnRole(world, kDummyRole, owner, 1000000);
    const Entity identical = spawnRole(world, kDummyRole, owner, 1000000);
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    const int32_t pulse = addPulse(defs);
    admit(world, owner, defs, rattleDef(key, pulse));
    const int32_t a = admit(world, owner, defs, linkDef(key));
    const uint32_t serialA = instance(world, owner, a).serial;
    const int32_t b = admit(world, owner, defs, linkDef(key));
    const uint32_t serialB = instance(world, owner, b).serial;
    REQUIRE(instance(world, owner, a).boundSummon == summoned);
    REQUIRE(instance(world, owner, b).boundSummon == summoned);
    requireHook(world, summoned, owner, serialB);
    world.ecs().get<PauseComponent>(identical).freezeMs = "10000"_fx;
    armExpiry(world, identical);
    tick(world);
    requireAnnounced(world, identical);
    CHECK(ep(world, owner) == Fixed{});
    CHECK_FALSE(instance(world, owner, a).summonByeFired);
    CHECK_FALSE(instance(world, owner, b).summonByeFired);

    bool exitFirst = false;
    SUBCASE("death while both instances survive") {}
    SUBCASE("loser Exit before winner death") { exitFirst = true; }
    if (exitFirst)
    {
        buff::rules::remove(world, owner, a);
        CHECK(ep(world, owner) == "1"_fx);
        requireHook(world, summoned, owner, serialB);
    }
    REQUIRE(world.ecs().alive(summoned));
    world.ecs().get<PauseComponent>(summoned).freezeMs = "10000"_fx;
    armExpiry(world, summoned);
    tick(world);
    requireAnnounced(world, summoned);
    CHECK(ep(world, owner) == (exitFirst ? "2"_fx : "1"_fx));
    REQUIRE(instance(world, owner, b).summonByeFired);
    CHECK(instance(world, owner, b).boundSummon == summoned);
    CHECK(sourceStat(world, owner, serialB, BuffStat::AvoidHurt) == Fixed{});
    CHECK(sourceStat(world, owner, serialB, BuffStat::HpLock) == Fixed{});
    if (!exitFirst)
    {
        CHECK_FALSE(instance(world, owner, a).summonByeFired);
        CHECK(instance(world, owner, a).boundSummon == summoned);
        CHECK(sourceStat(world, owner, serialA, BuffStat::AvoidHurt) == "0.2"_fx);
        CHECK(sourceStat(world, owner, serialA, BuffStat::HpLock) == "10"_fx);
        buff::rules::remove(world, owner, a);
        requireHook(world, summoned, owner, serialB);
        CHECK(ep(world, owner) == "2"_fx);
    }
    buff::rules::remove(world, owner, b);
    requireHook(world, summoned, {}, 0);
    tick(world);
    CHECK(ep(world, owner) == "2"_fx);
    REQUIRE(buff_test::findBuff(world, owner, pulse) != nullptr);
}

TEST_CASE("BuffSummonDummy rattle history clears without restoration and matches the ability key")
{
    World base = makeWorld();
    const Entity owner = spawnOwner(base);
    const Entity summoned = spawnRole(base, kDummyRole, owner);
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    const int32_t otherKey = addAbility(abilities);
    const int32_t pulse1 = addPulse(defs);
    const int32_t pulse2 = addPulse(defs, "10"_fx);
    auto olderRattle = rattleDef(key, pulse1);
    olderRattle.admission.maxStacks = 2;
    olderRattle.admission.resetType = 4;
    const int32_t r1 = admit(base, owner, defs, std::move(olderRattle));
    bool nonfinalExit = false;
    SUBCASE("final older rattle Exit") {}
    SUBCASE("nonfinal older rattle layer Exit")
    {
        nonfinalExit = true;
        buff::rules::admit(base, owner, r1);
        REQUIRE(instance(base, owner, r1).stacks == 2);
    }
    const int32_t r2 = defs.add(rattleDef(key, pulse2));
    const int32_t link = defs.add(linkDef(key));
    const int32_t mismatch = defs.add(linkDef(otherKey));
    World cleared = base.clone();
    World installed = base.clone();
    const auto exitOlder = [&](World& branch) {
        if (nonfinalExit)
        {
            buff::rules::removeRule(branch, owner, r1, false);
            REQUIRE(instance(branch, owner, r1).stacks == 1);
        }
        else
            buff::rules::remove(branch, owner, r1);
    };
    buff::rules::admit(cleared, owner, r2);
    exitOlder(cleared);
    exitOlder(installed);
    buff::rules::admit(installed, owner, r2);
    REQUIRE(instance(cleared, owner, r2).serial == instance(installed, owner, r2).serial);
    CHECK(cleared.ecs().get<BuffListComponent>(owner).dummyRattleSerial == 0);
    CHECK(installed.ecs().get<BuffListComponent>(owner).dummyRattleSerial == instance(installed, owner, r2).serial);
    for (World* world : {&cleared, &installed})
    {
        tick(*world);
        buff::rules::admit(*world, owner, mismatch);
        REQUIRE(instance(*world, owner, mismatch).boundSummon == summoned);
        buff::rules::remove(*world, owner, mismatch);
        CHECK(ep(*world, owner) == Fixed{});
        CHECK(buff_test::findBuff(*world, owner, pulse1) == nullptr);
        CHECK(buff_test::findBuff(*world, owner, pulse2) == nullptr);
        buff::rules::admit(*world, owner, link);
        REQUIRE(instance(*world, owner, link).boundSummon == summoned);
        buff::rules::remove(*world, owner, link);
    }
    CHECK(ep(cleared, owner) == Fixed{});
    CHECK(buff_test::findBuff(cleared, owner, pulse2) == nullptr);
    CHECK(ep(installed, owner) == "10"_fx);
    REQUIRE(buff_test::findBuff(installed, owner, pulse2) != nullptr);
    CHECK(buff_test::eventCount(installed, BuffPhase::Added, pulse2) == 1);
    CHECK(buff_test::findBuff(installed, owner, pulse1) == nullptr);
    CHECK(installed.ecs().get<BuffListComponent>(owner).dummyRattleSerial == instance(installed, owner, r2).serial);
}

TEST_CASE("BuffSummonDummy configured callbacks survive Exit reentry and guard recursive own-link removal")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnRole(world, kDummyRole, owner, 1000000);
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    SUBCASE("old rattle Exit installs a new winner before outer cleanup returns")
    {
        const int32_t pulse = addPulse(defs);
        const int32_t next = defs.add(rattleDef(key, pulse));
        auto old = rattleDef(key, pulse);
        old.onExit.push_back(applySelf(next));
        const int32_t previous = admit(world, owner, defs, std::move(old));
        buff::rules::remove(world, owner, previous);
        REQUIRE(buff_test::findBuff(world, owner, previous) == nullptr);
        REQUIRE(instance(world, owner, next).latched);
        REQUIRE(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == instance(world, owner, next).serial);
        const int32_t link = admit(world, owner, defs, linkDef(key));
        REQUIRE(instance(world, owner, link).boundSummon == summoned);
        buff::rules::remove(world, owner, link);
        CHECK(ep(world, owner) == "1"_fx);
        CHECK(buff_test::eventCount(world, BuffPhase::Added, pulse) == 1);
        CHECK(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == instance(world, owner, next).serial);
        tick(world);
        CHECK(ep(world, owner) == "1"_fx);
    }
    SUBCASE("bye child removes its own link without a second pulse")
    {
        const int32_t link = defs.add(linkDef(key));
        auto child = buff_test::makeBuff(buff_test::nextBuffId());
        child.admission.target = 1;
        child.admission.subType = -1;
        child.onEnter.push_back(buff_test::resourceOp(ResourceId::Ep, buff_test::constVal("1"_fx)));
        BuffOp remove;
        remove.kind = BuffOpKind::Remove;
        remove.by = RemoveBy::Id;
        remove.ids = {link};
        child.onEnter.push_back(remove);
        const int32_t pulse = defs.add(std::move(child));
        const int32_t rattle = admit(world, owner, defs, rattleDef(key, pulse));
        buff::rules::admit(world, owner, link);
        REQUIRE(instance(world, owner, link).boundSummon == summoned);
        world.ecs().get<PauseComponent>(summoned).freezeMs = "10000"_fx;
        armExpiry(world, summoned);
        tick(world);
        requireAnnounced(world, summoned);
        CHECK(buff_test::findBuff(world, owner, link) == nullptr);
        CHECK(ep(world, owner) == "1"_fx);
        REQUIRE(buff_test::findBuff(world, owner, pulse) != nullptr);
        requireHook(world, summoned, {}, 0);
        CHECK(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == instance(world, owner, rattle).serial);
        for (int frame = 0; frame < 3; ++frame)
        {
            tick(world);
            requireAnnounced(world, summoned);
            CHECK(ep(world, owner) == "1"_fx);
        }
    }
}

TEST_CASE("BuffSummonDummy timed bye survives nonfinal layers without restoring protection or erasing other facts")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnRole(world, kDummyRole, owner, 1000000);
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    const int32_t pulse = addPulse(defs);
    admit(world, owner, defs, rattleDef(key, pulse));
    auto link = linkDef(key);
    link.admission.maxStacks = 2;
    link.admission.resetType = 4;
    link.admission.removeAllStacks = false;
    ValueExpr perStack;
    perStack.kind = ValueKind::PerStack;
    perStack.a = "3"_fx;
    link.persistent.push_back(buff_test::statOp(BuffStat::Atk, perStack, true));
    const int32_t ruleId = link.admission.ruleId;
    const int32_t id = admit(world, owner, defs, std::move(link));
    buff::rules::admit(world, owner, id);
    REQUIRE(instance(world, owner, id).stacks == 2);
    REQUIRE(instance(world, owner, id).boundSummon == summoned);
    const uint32_t serial = instance(world, owner, id).serial;
    CHECK(sourceStat(world, owner, serial, BuffStat::AvoidHurt) == "0.2"_fx);
    CHECK(sourceStat(world, owner, serial, BuffStat::HpLock) == "10"_fx);
    CHECK(sourceStat(world, owner, serial, BuffStat::Atk) == "6"_fx);
    auto other = buff_test::makeBuff(buff_test::nextBuffId());
    other.admission.maxStacks = 2;
    other.admission.resetType = 4;
    other.persistent.push_back(buff_test::statOp(BuffStat::AvoidHurt, buff_test::constVal("0.1"_fx), true));
    BuffOp lock;
    lock.kind = BuffOpKind::HpLock;
    lock.value = buff_test::constVal("5"_fx);
    other.persistent.push_back(lock);
    other.persistent.push_back(buff_test::statOp(BuffStat::Def, perStack, true));
    const int32_t otherRule = other.admission.ruleId;
    const int32_t otherId = admit(world, owner, defs, std::move(other));
    buff::rules::admit(world, owner, otherId);
    const uint32_t otherSerial = instance(world, owner, otherId).serial;
    REQUIRE(instance(world, owner, otherId).stacks == 2);
    world.ecs().get<PauseComponent>(summoned).freezeMs = "10000"_fx;
    armExpiry(world, summoned);
    tick(world);
    requireAnnounced(world, summoned);
    REQUIRE(instance(world, owner, id).summonByeFired);
    CHECK(instance(world, owner, id).boundSummon == summoned);
    CHECK(ep(world, owner) == "1"_fx);
    CHECK(sourceStat(world, owner, serial, BuffStat::AvoidHurt) == Fixed{});
    CHECK(sourceStat(world, owner, serial, BuffStat::HpLock) == Fixed{});
    CHECK(sourceStat(world, owner, serial, BuffStat::Atk) == "6"_fx);
    for (int frame = 0; frame < 3; ++frame)
    {
        REQUIRE(world.ecs().alive(summoned));
        REQUIRE(world.ecs().has<SummonComponent>(summoned));
        CHECK(world.ecs().get<SummonComponent>(summoned).remainingMs == "-1"_fx);
        health::rules::expireSummon(world, summoned);
        tick(world);
        requireAnnounced(world, summoned);
        CHECK(ep(world, owner) == "1"_fx);
    }
    buff::rules::removeRule(world, owner, ruleId, false);
    REQUIRE(instance(world, owner, id).stacks == 1);
    CHECK(instance(world, owner, id).summonByeFired);
    CHECK(instance(world, owner, id).boundSummon == summoned);
    CHECK(sourceStat(world, owner, serial, BuffStat::AvoidHurt) == Fixed{});
    CHECK(sourceStat(world, owner, serial, BuffStat::HpLock) == Fixed{});
    CHECK(sourceStat(world, owner, serial, BuffStat::Atk) == "3"_fx);
    CHECK(sourceStat(world, owner, otherSerial, BuffStat::AvoidHurt) == "0.1"_fx);
    CHECK(sourceStat(world, owner, otherSerial, BuffStat::HpLock) == "5"_fx);
    CHECK(sourceStat(world, owner, otherSerial, BuffStat::Def) == "6"_fx);
    buff::rules::removeRule(world, owner, otherRule, false);
    REQUIRE(instance(world, owner, otherId).stacks == 1);
    CHECK(sourceStat(world, owner, otherSerial, BuffStat::Def) == "3"_fx);
    CHECK(sourceStat(world, owner, otherSerial, BuffStat::AvoidHurt) == "0.1"_fx);
    buff::rules::removeRule(world, owner, ruleId, false);
    CHECK(buff_test::findBuff(world, owner, id) == nullptr);
    CHECK(ep(world, owner) == "1"_fx);
    CHECK(sourceStat(world, owner, serial, BuffStat::Atk) == Fixed{});
    CHECK(sourceStat(world, owner, otherSerial, BuffStat::HpLock) == "5"_fx);
    buff::rules::remove(world, owner, otherId);
    CHECK(sourceStat(world, owner, otherSerial, BuffStat::HpLock) == Fixed{});
    CHECK(sourceStat(world, owner, otherSerial, BuffStat::AvoidHurt) == Fixed{});
}

TEST_CASE("BuffSummonDummy late installation catches announced live bodies but cannot recover destroyed candidates")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity summoned = spawnRole(world, kDummyRole, owner, 1000000);
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    const int32_t pulse = addPulse(defs);
    admit(world, owner, defs, rattleDef(key, pulse));
    SUBCASE("announced dead-but-present role synchronously catches up each new installation once")
    {
        world.ecs().get<PauseComponent>(summoned).freezeMs = "10000"_fx;
        armExpiry(world, summoned);
        tick(world);
        requireAnnounced(world, summoned);
        REQUIRE(world.ecs().get<PauseComponent>(summoned).paused);
        REQUIRE(world.ecs().get<RoleStateComponent>(summoned).stateMs == Fixed{});
        const int32_t a = admit(world, owner, defs, linkDef(key));
        REQUIRE(instance(world, owner, a).boundSummon == summoned);
        REQUIRE(instance(world, owner, a).summonByeFired);
        CHECK(ep(world, owner) == "1"_fx);
        REQUIRE(buff_test::findBuff(world, owner, pulse) != nullptr);
        const uint64_t before = world.hash();
        CHECK(health::rules::isDead(world.ecs().get<HealthComponent>(summoned)));
        CHECK(health::rules::isDead(world.ecs().get<HealthComponent>(summoned)));
        CHECK(health::rules::isExpiredTimedSummon(world, summoned));
        CHECK(health::rules::isExpiredTimedSummon(world, summoned));
        CHECK(world.hash() == before);
        tick(world);
        requireAnnounced(world, summoned);
        CHECK(ep(world, owner) == "1"_fx);
        const int32_t b = admit(world, owner, defs, linkDef(key));
        REQUIRE(instance(world, owner, b).boundSummon == summoned);
        REQUIRE(instance(world, owner, b).summonByeFired);
        CHECK(ep(world, owner) == "2"_fx);
        buff::rules::remove(world, owner, a);
        buff::rules::remove(world, owner, b);
        tick(world);
        CHECK(ep(world, owner) == "2"_fx);
    }
    SUBCASE("explicit ECS destruction before binding is unrecoverable")
    {
        // Consume birth facts normally before deliberate component reclamation.
        tick(world);
        REQUIRE(world.ecs().alive(summoned));
        REQUIRE(world.ecs().has<SummonComponent>(summoned));
        REQUIRE(world.ecs().get<SummonComponent>(summoned).remainingMs > Fixed{});
        REQUIRE_FALSE(world.ecs().get<HealthComponent>(summoned).dead);
        world.ecs().destroy(summoned);
        world.ecs().flushDestroyed();
        REQUIRE_FALSE(world.ecs().alive(summoned));
        const int32_t link = admit(world, owner, defs, linkDef(key));
        for (int frame = 0; frame < 3; ++frame)
        {
            tick(world);
            CHECK(instance(world, owner, link).boundSummon.value == 0);
            CHECK_FALSE(instance(world, owner, link).summonByeFired);
            CHECK(ep(world, owner) == Fixed{});
            CHECK(buff_test::findBuff(world, owner, pulse) == nullptr);
        }
    }
}

TEST_CASE("BuffSummonDummy ordinary combat waits for hit-family logical announcement before bye")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const int32_t roleId = ordinarySummonRole();
    CAPTURE(roleId);
    const Entity summoned = spawnRole(world, roleId, owner, 1000000);
    const Entity attacker = spawnOwner(world, EntityCamp::Enemy);
    driveHitUp(world, summoned);
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    const int32_t pulse = addPulse(defs);
    admit(world, owner, defs, rattleDef(key, pulse));
    REQUIRE(world.ecs().alive(summoned));
    REQUIRE(world.ecs().alive(attacker));
    world.ecs().get<HealthComponent>(summoned).hp = "1"_fx;
    world.ecs().get<PauseComponent>(summoned).freezeMs = "1000"_fx;
    world.ecs().get<StatsComponent>(attacker).base[static_cast<size_t>(StatId::Atk)] = "100000"_fx;
    world.ecs().get<StatsComponent>(attacker).base[static_cast<size_t>(StatId::Matk)] = "100000"_fx;
    DrawPolicy policy;
    world.setDrawPolicy(&policy);
    const Entity effect = queueCombatHit(world, attacker, summoned);
    tick(world);
    REQUIRE(world.ecs().alive(effect));
    REQUIRE(world.ecs().get<HitTrackerComponent>(effect).hitCount == 1);
    REQUIRE(world.ecs().alive(summoned));
    REQUIRE(world.ecs().get<HealthComponent>(summoned).dead);
    REQUIRE(world.ecs().get<RoleStateComponent>(summoned).state == RoleStateId::HitUp);
    REQUIRE(world.ecs().get<RoleStateComponent>(summoned).deathRequested);
    REQUIRE(world.ecs().get<RoleStateComponent>(summoned).deathKiller == attacker);
    REQUIRE_FALSE(world.ecs().get<RoleStateComponent>(summoned).deathAnnounced);
    REQUIRE_FALSE(world.ecs().has<DespawningComponent>(summoned));
    REQUIRE(world.ecs().get<SummonComponent>(summoned).remainingMs > Fixed{});
    REQUIRE_FALSE(health::rules::isExpiredTimedSummon(world, summoned));
    const int32_t link = admit(world, owner, defs, linkDef(key, roleId));
    REQUIRE(instance(world, owner, link).boundSummon == summoned);
    CHECK_FALSE(instance(world, owner, link).summonByeFired);
    CHECK(ep(world, owner) == Fixed{});
    for (int frame = 0; frame < 2; ++frame)
    {
        tick(world);
        REQUIRE(world.ecs().alive(summoned));
        REQUIRE(role::isHitState(world.ecs().get<RoleStateComponent>(summoned).state));
        CHECK_FALSE(world.ecs().get<RoleStateComponent>(summoned).deathAnnounced);
        CHECK_FALSE(instance(world, owner, link).summonByeFired);
        CHECK(ep(world, owner) == Fixed{});
    }
    REQUIRE(world.ecs().alive(summoned));
    world.ecs().get<PauseComponent>(summoned).freezeMs = {};
    bool sawDown = false;
    bool sawFloor = false;
    for (int frame = 0; frame < 480; ++frame)
    {
        REQUIRE(world.ecs().alive(summoned));
        const RoleStateId state = world.ecs().get<RoleStateComponent>(summoned).state;
        sawDown = sawDown || state == RoleStateId::HitDown;
        sawFloor = sawFloor || state == RoleStateId::HitFloor;
        if (world.ecs().get<RoleStateComponent>(summoned).deathAnnounced)
            break;
        CHECK(ep(world, owner) == Fixed{});
        tick(world);
    }
    requireAnnounced(world, summoned);
    CHECK(sawDown);
    CHECK(sawFloor);
    CHECK(world.ecs().get<RoleStateComponent>(summoned).state == RoleStateId::Death);
    CHECK(world.ecs().get<SummonComponent>(summoned).remainingMs > Fixed{});
    REQUIRE(instance(world, owner, link).summonByeFired);
    CHECK(instance(world, owner, link).boundSummon == summoned);
    CHECK(ep(world, owner) == "1"_fx);
    REQUIRE(buff_test::findBuff(world, owner, pulse) != nullptr);
    world.ecs().get<PauseComponent>(summoned).freezeMs = "10000"_fx;
    for (int frame = 0; frame < 3; ++frame)
    {
        tick(world);
        requireAnnounced(world, summoned);
        CHECK(ep(world, owner) == "1"_fx);
    }
    buff::rules::remove(world, owner, link);
    CHECK(ep(world, owner) == "1"_fx);
}

TEST_CASE("BuffSummonDummy public pending competing cleared and fired histories roundtrip and continue identically")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    const int32_t pulse = addPulse(defs);
    const int32_t r1 = admit(world, owner, defs, rattleDef(key, pulse));
    const int32_t r2 = defs.add(rattleDef(key, pulse));
    enum class History { Pending, Newer, Older, Cleared, Fired };
    History history = History::Pending;
    SUBCASE("pending") {}
    SUBCASE("competing newer Enter winner") { history = History::Newer; }
    SUBCASE("competing older first-Begin winner") { history = History::Older; }
    SUBCASE("cleared rattle with surviving newer instance") { history = History::Cleared; }
    SUBCASE("retained fired link") { history = History::Fired; }
    auto first = linkDef(key);
    if (history == History::Older)
    {
        first.lifecycle.executeType = 3;
        first.activation.beginOn = TriggerPoint::AfterHit;
        first.activation.latchOn = static_cast<int32_t>(BuffHook::Begin);
    }
    const int32_t a = admit(world, owner, defs, std::move(first));
    const int32_t b = defs.add(linkDef(key));
    Entity summoned;
    if (history != History::Pending)
    {
        summoned = spawnRole(world, kDummyRole, owner, 1000000);
        tick(world);
        buff::rules::admit(world, owner, b);
        if (history == History::Older)
        {
            REQUIRE_FALSE(instance(world, owner, a).active);
            REQUIRE(instance(world, owner, a).boundSummon.value == 0);
            buff::rules::fire(world, owner, TriggerPoint::AfterHit);
        }
        REQUIRE(instance(world, owner, a).boundSummon == summoned);
        REQUIRE(instance(world, owner, b).boundSummon == summoned);
        requireHook(world, summoned, owner, instance(world, owner, history == History::Older ? a : b).serial);
        if (history == History::Cleared)
        {
            buff::rules::admit(world, owner, r2);
            buff::rules::remove(world, owner, r1);
            REQUIRE(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == 0);
            REQUIRE(buff_test::findBuff(world, owner, r2) != nullptr);
        }
        if (history == History::Fired)
        {
            world.ecs().get<PauseComponent>(summoned).freezeMs = "10000"_fx;
            armExpiry(world, summoned);
            tick(world);
            requireAnnounced(world, summoned);
            REQUIRE(instance(world, owner, b).summonByeFired);
            REQUIRE_FALSE(instance(world, owner, a).summonByeFired);
            CHECK(ep(world, owner) == "1"_fx);
        }
    }
    else
    {
        tick(world);
        REQUIRE(instance(world, owner, a).boundSummon.value == 0);
    }
    World cloned = world.clone();
    World restored = restore(world);
    requireMatched(world, cloned);
    requireMatched(world, restored);
    if (history == History::Pending)
    {
        summoned = spawnRole(world, kDummyRole, owner, 1000000);
        CHECK(spawnRole(cloned, kDummyRole, owner, 1000000) == summoned);
        CHECK(spawnRole(restored, kDummyRole, owner, 1000000) == summoned);
    }
    for (int frame = 0; frame < 12; ++frame)
    {
        for (World* branch : {&world, &cloned, &restored})
        {
            if (frame == 2)
                buff::rules::remove(*branch, owner, a);
            if (frame == 4 && history != History::Fired)
            {
                REQUIRE(branch->ecs().alive(summoned));
                branch->ecs().get<PauseComponent>(summoned).freezeMs = "10000"_fx;
                armExpiry(*branch, summoned);
            }
            if (frame == 7)
                buff::rules::remove(*branch, owner, b);
            if (frame == 9)
            {
                buff::rules::remove(*branch, owner, r1);
                buff::rules::remove(*branch, owner, r2);
            }
        }
        requireMatched(world, cloned);
        requireMatched(world, restored);
        const FrameInput input{world.frame() + 1, {}, {}, {}};
        world.tick(input);
        cloned.tick(input);
        restored.tick(input);
        requireMatched(world, cloned);
        requireMatched(world, restored);
    }
    CHECK(buff_test::findBuff(world, owner, a) == nullptr);
    CHECK(buff_test::findBuff(world, owner, b) == nullptr);
    CHECK(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == 0);
}

TEST_CASE("BuffSummonDummy acquisition: active admission cannot bind without acquiring")
{
    int32_t executeType = 1;
    SUBCASE("failed Enter conditions") {}
    SUBCASE("executeType2 has no Enter") { executeType = 2; }
    for (const bool announced : {false, true})
    {
        CAPTURE(executeType);
        CAPTURE(announced);
        World world = makeWorld();
        const Entity owner = spawnOwner(world);
        buff_test::BuffDefGuard defs;
        buff_test::AbilityDefGuard abilities;
        const int32_t key = addAbility(abilities);
        const int32_t pulse = addPulse(defs);
        const int32_t rattle = admit(world, owner, defs, rattleDef(key, pulse));
        REQUIRE(instance(world, owner, rattle).active);
        REQUIRE(instance(world, owner, rattle).latched);
        REQUIRE(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == instance(world, owner, rattle).serial);
        const Entity summoned = spawnRole(world, kDummyRole, owner, 1000000);
        if (announced)
        {
            world.ecs().get<PauseComponent>(summoned).freezeMs = "10000"_fx;
            armExpiry(world, summoned);
            tick(world);
            requireAnnounced(world, summoned);
        }
        REQUIRE(world.ecs().alive(summoned));
        REQUIRE(world.ecs().get<IdentityComponent>(summoned).kind == SpawnKind::Role);
        REQUIRE(world.ecs().get<IdentityComponent>(summoned).roleType == EntityRoleType::kSummon);
        REQUIRE(world.ecs().get<IdentityComponent>(summoned).configId == kDummyRole);
        REQUIRE(world.ecs().get<IdentityComponent>(summoned).owner == owner);
        REQUIRE(world.ecs().has<SummonComponent>(summoned));
        REQUIRE(world.ecs().get<HealthComponent>(summoned).dead == announced);
        REQUIRE(world.ecs().get<RoleStateComponent>(summoned).deathAnnounced == announced);
        if (!announced)
        {
            REQUIRE(world.ecs().get<HealthComponent>(summoned).hp > Fixed{});
            REQUIRE(world.ecs().get<SummonComponent>(summoned).remainingMs > Fixed{});
        }
        requireHook(world, summoned, {}, 0);
        auto def = linkDef(key);
        def.lifecycle.executeType = executeType;
        // No generic deferred Enter is due during this acquisition-only observation.
        def.lifecycle.times = -1;
        def.lifecycle.intervalSec = "10"_fx;
        if (executeType == 1)
        {
            Predicate gate;
            gate.kind = PredKind::HasFlag;
            gate.id = static_cast<int32_t>(BuffFlag::Stealth);
            def.activation.conditions.push_back(gate);
        }
        REQUIRE_FALSE(buff_test::hasFlag(world, owner, ExtraState::Stealth));
        const int32_t link = admit(world, owner, defs, std::move(def));
        const uint32_t serial = instance(world, owner, link).serial;
        for (int observation = 0; observation < 2; ++observation)
        {
            CAPTURE(observation);
            if (observation != 0)
                tick(world);
            REQUIRE(instance(world, owner, link).active);
            CHECK_FALSE(instance(world, owner, link).latched);
            CHECK(instance(world, owner, link).serial == serial);
            CHECK(instance(world, owner, link).boundSummon.value == 0);
            CHECK_FALSE(instance(world, owner, link).summonByeFired);
            CHECK(sourceStat(world, owner, serial, BuffStat::AvoidHurt) == Fixed{});
            CHECK(sourceStat(world, owner, serial, BuffStat::HpLock) == Fixed{});
            CHECK(std::none_of(world.ecs().get<AbilityListComponent>(owner).instances.begin(),
                               world.ecs().get<AbilityListComponent>(owner).instances.end(),
                               [key](const auto& installed) { return installed.id == key; }));
            REQUIRE(world.ecs().alive(summoned));
            REQUIRE(world.ecs().has<SummonComponent>(summoned));
            if (announced)
                requireAnnounced(world, summoned);
            else
            {
                REQUIRE_FALSE(world.ecs().get<HealthComponent>(summoned).dead);
                REQUIRE(world.ecs().get<SummonComponent>(summoned).remainingMs > Fixed{});
            }
            requireHook(world, summoned, {}, 0);
            CHECK(ep(world, owner) == Fixed{});
            CHECK(buff_test::findBuff(world, owner, pulse) == nullptr);
            CHECK(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == instance(world, owner, rattle).serial);
        }
    }
}

TEST_CASE("BuffSummonDummy acquisition: pending histories survive base early returns and roundtrip")
{
    enum class History { Never, Enter, FirstBegin, DeadHolder };
    History history = History::Enter;
    SUBCASE("never-acquired pending control") { history = History::Never; }
    SUBCASE("canonical acquired Enter waits outside its interval") {}
    SUBCASE("approved first Begin waits outside its interval") { history = History::FirstBegin; }
    SUBCASE("acquired timed holder dies before its candidate exists") { history = History::DeadHolder; }
    World world = makeWorld();
    // Synthetic grants on real factory actors isolate retry; this is not a natural grant-chain claim.
    const Entity rootOwner = spawnOwner(world);
    const Entity owner = history == History::DeadHolder
        ? spawnRole(world, kDummyRole, rootOwner, 1000000)
        : rootOwner;
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    const int32_t pulse = addPulse(defs);
    const int32_t rattle = admit(world, owner, defs, rattleDef(key, pulse));
    auto marker = buff_test::makeBuff(buff_test::nextBuffId());
    marker.persistent.push_back(buff_test::flagOp(BuffFlag::Stealth));
    const int32_t markerId = defs.add(std::move(marker));
    if (history != History::Never)
        buff::rules::admit(world, owner, markerId);
    REQUIRE(buff_test::hasFlag(world, owner, ExtraState::Stealth) == (history != History::Never));
    auto def = linkDef(key);
    def.lifecycle.times = -1;
    def.lifecycle.intervalSec = "10"_fx;
    Predicate gate;
    gate.kind = PredKind::HasFlag;
    gate.id = static_cast<int32_t>(BuffFlag::Stealth);
    def.activation.conditions.push_back(gate);
    if (history == History::FirstBegin)
    {
        def.lifecycle.executeType = 3;
        def.activation.beginOn = TriggerPoint::AfterHit;
        def.activation.latchOn = static_cast<int32_t>(BuffHook::Begin);
    }
    REQUIRE(def.activation.releaseOn == static_cast<int32_t>(BuffHook::Exit));
    const int32_t link = admit(world, owner, defs, std::move(def));
    const uint32_t serial = instance(world, owner, link).serial;
    if (history == History::FirstBegin)
    {
        REQUIRE_FALSE(instance(world, owner, link).active);
        REQUIRE_FALSE(instance(world, owner, link).latched);
        REQUIRE(sourceStat(world, owner, serial, BuffStat::AvoidHurt) == Fixed{});
        buff::rules::fire(world, owner, TriggerPoint::AfterHit);
    }
    const bool acquired = history != History::Never;
    REQUIRE(instance(world, owner, link).active);
    REQUIRE(instance(world, owner, link).latched == acquired);
    REQUIRE(instance(world, owner, link).maxTimes == -1);
    REQUIRE(instance(world, owner, link).maxInterval == "10"_fx);
    REQUIRE(instance(world, owner, link).boundSummon.value == 0);
    REQUIRE_FALSE(instance(world, owner, link).summonByeFired);
    REQUIRE(sourceStat(world, owner, serial, BuffStat::AvoidHurt) == (acquired ? "0.2"_fx : Fixed{}));
    REQUIRE(sourceStat(world, owner, serial, BuffStat::HpLock) == (acquired ? "10"_fx : Fixed{}));
    REQUIRE(instance(world, owner, rattle).active);
    REQUIRE(instance(world, owner, rattle).latched);
    REQUIRE(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == instance(world, owner, rattle).serial);
    if (acquired)
        buff::rules::remove(world, owner, markerId);
    REQUIRE_FALSE(buff_test::hasFlag(world, owner, ExtraState::Stealth));
    if (history == History::DeadHolder)
    {
        REQUIRE(world.ecs().alive(owner));
        world.ecs().get<PauseComponent>(owner).freezeMs = "10000"_fx;
        armExpiry(world, owner);
        tick(world);
        requireAnnounced(world, owner);
        REQUIRE(instance(world, owner, link).latched);
        REQUIRE_FALSE(instance(world, owner, link).summonByeFired);
    }
    World cloned = world.clone();
    World restored = restore(world);
    requireMatched(world, cloned);
    requireMatched(world, restored);
    const Entity summoned = spawnRole(world, kDummyRole, owner, 1000000);
    REQUIRE(spawnRole(cloned, kDummyRole, owner, 1000000) == summoned);
    REQUIRE(spawnRole(restored, kDummyRole, owner, 1000000) == summoned);
    requireMatched(world, cloned);
    requireMatched(world, restored);
    for (int frame = 0; frame < 12; ++frame)
    {
        const FrameInput input{world.frame() + 1, {}, {}, {}};
        world.tick(input);
        cloned.tick(input);
        restored.tick(input);
        requireMatched(world, cloned);
        requireMatched(world, restored);
        for (World* branch : {&world, &cloned, &restored})
        {
            if (history == History::DeadHolder)
                requireAnnounced(*branch, owner);
            REQUIRE(branch->ecs().alive(summoned));
            REQUIRE(branch->ecs().has<SummonComponent>(summoned));
            REQUIRE(branch->ecs().get<SummonComponent>(summoned).remainingMs > Fixed{});
            REQUIRE_FALSE(branch->ecs().get<HealthComponent>(summoned).dead);
            CHECK(instance(*branch, owner, link).serial == serial);
            CHECK(instance(*branch, owner, link).latched == acquired);
            CHECK(instance(*branch, owner, link).boundSummon == (acquired ? summoned : Entity{}));
            CHECK_FALSE(instance(*branch, owner, link).summonByeFired);
            CHECK(instance(*branch, owner, link).interval < "10"_fx);
            requireHook(*branch, summoned, acquired ? owner : Entity{}, acquired ? serial : 0);
            CHECK(sourceStat(*branch, owner, serial, BuffStat::AvoidHurt) == (acquired ? "0.2"_fx : Fixed{}));
            CHECK(sourceStat(*branch, owner, serial, BuffStat::HpLock) == (acquired ? "10"_fx : Fixed{}));
            CHECK(ep(*branch, owner) == Fixed{});
            CHECK(buff_test::findBuff(*branch, owner, pulse) == nullptr);
            CHECK(branch->ecs().get<BuffListComponent>(owner).dummyRattleSerial == instance(*branch, owner, rattle).serial);
        }
    }
}

TEST_CASE("BuffSummonDummy acquisition: refresh preserves eligibility and genuine Exit retires it")
{
    enum class History { PendingRefresh, FirstRefresh, Replacement, LayerExit };
    History history = History::PendingRefresh;
    SUBCASE("same-id refresh of acquired pending instance") {}
    SUBCASE("same-id refresh first acquires after a public flag grant") { history = History::FirstRefresh; }
    SUBCASE("different-id same-rule replacement retires before reacquisition") { history = History::Replacement; }
    SUBCASE("nonfinal removeRule retires the unbound surviving layer") { history = History::LayerExit; }
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    const int32_t pulse = addPulse(defs);
    const int32_t rattle = admit(world, owner, defs, rattleDef(key, pulse));
    REQUIRE(instance(world, owner, rattle).latched);
    REQUIRE(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == instance(world, owner, rattle).serial);
    auto marker = buff_test::makeBuff(buff_test::nextBuffId());
    marker.persistent.push_back(buff_test::flagOp(BuffFlag::SuperArmor));
    const int32_t markerId = defs.add(std::move(marker));
    if (history != History::FirstRefresh)
        buff::rules::admit(world, owner, markerId);
    REQUIRE(buff_test::hasFlag(world, owner, ExtraState::SuperArmor) == (history != History::FirstRefresh));
    auto def = linkDef(key);
    def.admission.maxStacks = 2;
    def.admission.resetType = 4;
    def.admission.removeAllStacks = false;
    def.lifecycle.times = -1;
    def.lifecycle.intervalSec = "10"_fx;
    Predicate gate;
    gate.kind = PredKind::HasFlag;
    gate.id = static_cast<int32_t>(BuffFlag::SuperArmor);
    def.activation.conditions.push_back(gate);
    const int32_t ruleId = def.admission.ruleId;
    auto replacement = def;
    replacement.id = buff_test::nextBuffId();
    const int32_t link = defs.add(std::move(def));
    const int32_t replacementId = defs.add(std::move(replacement));
    REQUIRE_FALSE(world.ecs().get<SkillBookComponent>(owner).skills.empty());
    BuffContext original;
    original.applicator = owner;
    original.frontSkillId = world.ecs().get<SkillBookComponent>(owner).skills.front().configId;
    REQUIRE(original.frontSkillId > 0);
    buff::rules::admit(world, owner, link, original);
    const uint32_t serial = instance(world, owner, link).serial;
    REQUIRE(instance(world, owner, link).latched == (history != History::FirstRefresh));
    REQUIRE(instance(world, owner, link).boundSummon.value == 0);
    REQUIRE_FALSE(instance(world, owner, link).summonByeFired);
    REQUIRE(sourceStat(world, owner, serial, BuffStat::AvoidHurt) ==
            (history == History::FirstRefresh ? Fixed{} : "0.2"_fx));
    REQUIRE(sourceStat(world, owner, serial, BuffStat::HpLock) ==
            (history == History::FirstRefresh ? Fixed{} : "10"_fx));
    if (history == History::PendingRefresh)
        buff::rules::remove(world, owner, markerId);
    if (history == History::FirstRefresh)
        buff::rules::admit(world, owner, markerId);
    REQUIRE(buff_test::hasFlag(world, owner, ExtraState::SuperArmor) == (history != History::PendingRefresh));
    const int32_t current = history == History::Replacement ? replacementId : link;
    buff::rules::admit(world, owner, current);
    REQUIRE(instance(world, owner, current).stacks == 2);
    if (history == History::LayerExit)
        buff::rules::removeRule(world, owner, ruleId, false);
    const bool retired = history == History::Replacement || history == History::LayerExit;
    REQUIRE(instance(world, owner, current).serial == serial);
    CHECK(instance(world, owner, current).initialId == link);
    CHECK(instance(world, owner, current).frontSkillId == original.frontSkillId);
    CHECK(instance(world, owner, current).boundSkill == -1);
    CHECK(instance(world, owner, current).stacks == (history == History::LayerExit ? 1 : 2));
    REQUIRE(instance(world, owner, current).latched);
    REQUIRE(instance(world, owner, current).summonByeFired == retired);
    REQUIRE(instance(world, owner, current).boundSummon.value == 0);
    CHECK(sourceStat(world, owner, serial, BuffStat::AvoidHurt) == (retired ? Fixed{} : "0.2"_fx));
    CHECK(sourceStat(world, owner, serial, BuffStat::HpLock) == (retired ? Fixed{} : "10"_fx));
    CHECK(ep(world, owner) == (retired ? "1"_fx : Fixed{}));
    CHECK((buff_test::findBuff(world, owner, pulse) != nullptr) == retired);
    // Public factory/ECS order is controlled here; raw-source query scheduling is not reproduced.
    const Entity summoned = spawnRole(world, kDummyRole, owner, 1000000);
    tick(world);
    REQUIRE(world.ecs().alive(summoned));
    REQUIRE(world.ecs().has<SummonComponent>(summoned));
    REQUIRE(world.ecs().get<SummonComponent>(summoned).remainingMs > Fixed{});
    REQUIRE_FALSE(world.ecs().get<HealthComponent>(summoned).dead);
    CHECK(instance(world, owner, current).serial == serial);
    CHECK(instance(world, owner, current).frontSkillId == original.frontSkillId);
    CHECK(instance(world, owner, current).boundSummon == (retired ? Entity{} : summoned));
    CHECK(instance(world, owner, current).summonByeFired == retired);
    requireHook(world, summoned, retired ? Entity{} : owner, retired ? 0 : serial);
    CHECK(ep(world, owner) == (retired ? "1"_fx : Fixed{}));
    world.ecs().get<PauseComponent>(summoned).freezeMs = "10000"_fx;
    armExpiry(world, summoned);
    tick(world);
    requireAnnounced(world, summoned);
    REQUIRE(world.ecs().has<SummonComponent>(summoned));
    CHECK(world.ecs().get<SummonComponent>(summoned).remainingMs == "-1"_fx);
    CHECK(instance(world, owner, current).summonByeFired);
    CHECK(instance(world, owner, current).boundSummon == (retired ? Entity{} : summoned));
    CHECK(ep(world, owner) == "1"_fx);
    REQUIRE(buff_test::findBuff(world, owner, pulse) != nullptr);
    tick(world);
    requireAnnounced(world, summoned);
    CHECK(instance(world, owner, current).serial == serial);
    CHECK(instance(world, owner, current).frontSkillId == original.frontSkillId);
    CHECK(instance(world, owner, current).summonByeFired);
    CHECK(instance(world, owner, current).boundSummon == (retired ? Entity{} : summoned));
    requireHook(world, summoned, retired ? Entity{} : owner, retired ? 0 : serial);
    CHECK(ep(world, owner) == "1"_fx);
    CHECK(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == instance(world, owner, rattle).serial);
}

TEST_CASE("BuffSummonDummy rattle admission: Self child is neutral while accepted rattle history survives")
{
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity hostile = spawnOwner(world, EntityCamp::Enemy);
    const Entity summoned = spawnRole(world, kDummyRole, owner, 1000000);
    tick(world);
    int32_t frontA = 0;
    int32_t boundB = 0;
    REQUIRE(world.ecs().alive(owner));
    for (const auto& skill : world.ecs().get<SkillBookComponent>(owner).skills)
        if (skill.configId > 0)
        {
            if (frontA == 0)
                frontA = skill.configId;
            else if (skill.configId != frontA)
            {
                boundB = skill.configId;
                break;
            }
        }
    REQUIRE(frontA > 0);
    REQUIRE(boundB > 0);
    REQUIRE(frontA != boundB);
    REQUIRE(conf::Config::instance().find<SkillDef>(frontA) != nullptr);
    REQUIRE(conf::Config::instance().find<SkillDef>(boundB) != nullptr);
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    REQUIRE(key > 0);
    auto child = buff_test::makeBuff(buff_test::nextBuffId());
    child.admission.target = 1;
    child.admission.binding = 1;
    child.persistent.push_back(buff_test::flagOp(BuffFlag::Stealth));
    child.onEnter.push_back(buff_test::resourceOp(ResourceId::Ep, buff_test::constVal("1"_fx)));
    const int32_t childId = defs.add(std::move(child));
    auto rattle = rattleDef(key, childId);
    rattle.admission.binding = 1;
    rattle.activation.beginOn = TriggerPoint::AfterHit;
    REQUIRE(rattle.activation.latchOn == static_cast<int32_t>(BuffHook::Enter));
    REQUIRE(rattle.activation.releaseOn == static_cast<int32_t>(BuffHook::Exit));
    const int32_t rattleId = defs.add(std::move(rattle));
    const int32_t link = defs.add(linkDef(key));
    // Synthetic public contexts use real skill IDs; they do not establish a natural grant chain.
    BuffContext admission;
    admission.boundSkill = boundB;
    admission.frontSkillId = frontA;
    buff::rules::admit(world, owner, rattleId, admission);
    REQUIRE(instance(world, owner, rattleId).active);
    REQUIRE(instance(world, owner, rattleId).latched);
    const uint32_t serial = instance(world, owner, rattleId).serial;
    REQUIRE(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == serial);
    REQUIRE(instance(world, owner, rattleId).boundSkill == boundB);
    REQUIRE(instance(world, owner, rattleId).frontSkillId == frontA);
    REQUIRE(instance(world, owner, rattleId).skillId == -1);
    REQUIRE(instance(world, owner, rattleId).eventTarget.value == 0);
    REQUIRE(world.ecs().alive(hostile));
    REQUIRE_FALSE(world.ecs().get<HealthComponent>(hostile).dead);
    BuffContext hit;
    hit.skillId = boundB;
    hit.target = hostile;
    hit.damage = "7"_fx;
    hit.tpSpent = "2"_fx;
    hit.critical = true;
    buff::rules::fire(world, owner, TriggerPoint::AfterHit, hit);
    const BuffInstance accepted = instance(world, owner, rattleId);
    REQUIRE(accepted.serial == serial);
    REQUIRE(accepted.active);
    REQUIRE(accepted.latched);
    REQUIRE(accepted.applicator == owner);
    REQUIRE(accepted.boundSkill == boundB);
    REQUIRE(accepted.frontSkillId == frontA);
    REQUIRE(accepted.skillId == boundB);
    REQUIRE(accepted.eventTarget == hostile);
    REQUIRE(accepted.damage == hit.damage);
    REQUIRE(accepted.tpSpent == hit.tpSpent);
    REQUIRE(accepted.critical);
    REQUIRE(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == serial);
    buff::rules::admit(world, owner, link);
    REQUIRE(instance(world, owner, link).latched);
    REQUIRE(instance(world, owner, link).boundSummon == summoned);
    REQUIRE_FALSE(instance(world, owner, link).summonByeFired);
    requireHook(world, summoned, owner, instance(world, owner, link).serial);
    REQUIRE(buff_test::findBuff(world, owner, childId) == nullptr);
    REQUIRE_FALSE(buff_test::hasFlag(world, owner, ExtraState::Stealth));
    REQUIRE(ep(world, owner) == Fixed{});

    // Public link Exit is the bounded bye control; the existing suite independently proves logical death.
    buff::rules::remove(world, owner, link);
    REQUIRE(buff_test::findBuff(world, owner, childId) != nullptr);
    REQUIRE(buff_test::hasFlag(world, owner, ExtraState::Stealth));
    REQUIRE(ep(world, owner) == "1"_fx);
    const BuffInstance delivered = instance(world, owner, childId);
    REQUIRE(delivered.active);
    REQUIRE(delivered.latched);
    CHECK(delivered.applicator == owner);
    CHECK(delivered.boundSkill == -1);
    CHECK(delivered.frontSkillId == 0);
    CHECK(delivered.skillId == -1);
    CHECK(delivered.eventTarget.value == 0);
    CHECK(delivered.effectId == 0);
    CHECK(delivered.damage == Fixed{});
    CHECK(delivered.tpSpent == Fixed{});
    CHECK_FALSE(delivered.critical);
    CHECK_FALSE(delivered.targetDead);
    CHECK(hashCanonical(instance(world, owner, rattleId)) == hashCanonical(accepted));
    CHECK(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == serial);
    requireHook(world, summoned, {}, 0);
    buff::rules::remove(world, owner, link);
    CHECK(ep(world, owner) == "1"_fx);
    CHECK(buff_test::eventCount(world, BuffPhase::Added, childId) == 1);
    CHECK(hashCanonical(instance(world, owner, rattleId)) == hashCanonical(accepted));
    CHECK(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == serial);
}

TEST_CASE("BuffSummonDummy rattle admission: group children use each recipient as default applicator")
{
    int32_t target = 4;
    SUBCASE("target4 includes holder teammate and real allied summon") {}
    SUBCASE("target5 includes hostile and excludes every ally") { target = 5; }
    World world = makeWorld();
    const Entity owner = spawnOwner(world);
    const Entity teammate = spawnOwner(world);
    const Entity hostile = spawnOwner(world, EntityCamp::Enemy);
    const Entity summoned = spawnRole(world, kDummyRole, owner, 1000000);
    tick(world);
    // These fixed factory memberships isolate attribution; source RoleGroup ordering is not asserted.
    for (const Entity actor : {owner, teammate, hostile, summoned})
    {
        REQUIRE(world.ecs().alive(actor));
        REQUIRE(world.ecs().get<IdentityComponent>(actor).kind == SpawnKind::Role);
        REQUIRE_FALSE(world.ecs().get<HealthComponent>(actor).dead);
    }
    REQUIRE(world.ecs().get<IdentityComponent>(owner).camp == EntityCamp::Our);
    REQUIRE(world.ecs().get<IdentityComponent>(teammate).camp == EntityCamp::Our);
    REQUIRE(world.ecs().get<IdentityComponent>(summoned).camp == EntityCamp::Our);
    REQUIRE(world.ecs().get<IdentityComponent>(summoned).roleType == EntityRoleType::kSummon);
    REQUIRE(world.ecs().get<IdentityComponent>(summoned).owner == owner);
    REQUIRE(world.ecs().has<SummonComponent>(summoned));
    REQUIRE(world.ecs().get<SummonComponent>(summoned).remainingMs > Fixed{});
    REQUIRE(world.ecs().get<IdentityComponent>(hostile).camp == EntityCamp::Enemy);
    REQUIRE(hasAny(world.ecs().get<IdentityComponent>(owner).hostileMask,
                   world.ecs().get<IdentityComponent>(hostile).camp));
    buff_test::BuffDefGuard defs;
    buff_test::AbilityDefGuard abilities;
    const int32_t key = addAbility(abilities);
    auto child = buff_test::makeBuff(buff_test::nextBuffId());
    child.admission.target = target;
    child.admission.binding = 1;
    child.persistent.push_back(buff_test::flagOp(BuffFlag::Stealth));
    child.onEnter.push_back(buff_test::resourceOp(ResourceId::Ep, buff_test::constVal("1"_fx)));
    const int32_t childId = defs.add(std::move(child));
    const int32_t rattleId = defs.add(rattleDef(key, childId));
    const int32_t link = defs.add(linkDef(key));
    buff::rules::admit(world, owner, rattleId);
    const BuffInstance installed = instance(world, owner, rattleId);
    REQUIRE(installed.active);
    REQUIRE(installed.latched);
    REQUIRE(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == installed.serial);
    buff::rules::admit(world, owner, link);
    REQUIRE(instance(world, owner, link).latched);
    REQUIRE(instance(world, owner, link).boundSummon == summoned);
    REQUIRE_FALSE(instance(world, owner, link).summonByeFired);
    requireHook(world, summoned, owner, instance(world, owner, link).serial);
    for (const Entity actor : {owner, teammate, hostile, summoned})
    {
        REQUIRE(buff_test::findBuff(world, actor, childId) == nullptr);
        REQUIRE_FALSE(buff_test::hasFlag(world, actor, ExtraState::Stealth));
        REQUIRE(ep(world, actor) == Fixed{});
    }
    buff::rules::remove(world, owner, link);
    const std::vector<Entity> recipients = target == 4 ? std::vector<Entity>{owner, teammate, summoned}
                                                        : std::vector<Entity>{hostile};
    const std::vector<Entity> excluded = target == 4 ? std::vector<Entity>{hostile}
                                                    : std::vector<Entity>{owner, teammate, summoned};
    for (const Entity recipient : recipients)
    {
        CAPTURE(recipient.value);
        REQUIRE(world.ecs().alive(recipient));
        REQUIRE(buff_test::findBuff(world, recipient, childId) != nullptr);
        REQUIRE(buff_test::hasFlag(world, recipient, ExtraState::Stealth));
        REQUIRE(ep(world, recipient) == "1"_fx);
        const BuffInstance delivered = instance(world, recipient, childId);
        REQUIRE(delivered.active);
        REQUIRE(delivered.latched);
        CHECK(delivered.applicator == recipient);
        CHECK(delivered.boundSkill == -1);
        CHECK(delivered.frontSkillId == 0);
        CHECK(delivered.skillId == -1);
        CHECK(delivered.eventTarget.value == 0);
        CHECK(delivered.effectId == 0);
        CHECK(delivered.damage == Fixed{});
        CHECK(delivered.tpSpent == Fixed{});
        CHECK_FALSE(delivered.critical);
        CHECK_FALSE(delivered.targetDead);
    }
    for (const Entity actor : excluded)
    {
        REQUIRE(world.ecs().alive(actor));
        CHECK(buff_test::findBuff(world, actor, childId) == nullptr);
        CHECK_FALSE(buff_test::hasFlag(world, actor, ExtraState::Stealth));
        CHECK(ep(world, actor) == Fixed{});
    }
    CHECK(hashCanonical(instance(world, owner, rattleId)) == hashCanonical(installed));
    CHECK(world.ecs().get<BuffListComponent>(owner).dummyRattleSerial == installed.serial);
    requireHook(world, summoned, {}, 0);
    buff::rules::remove(world, owner, link);
    CHECK(buff_test::eventCount(world, BuffPhase::Added, childId) == static_cast<int32_t>(recipients.size()));
    for (const Entity recipient : recipients)
        CHECK(ep(world, recipient) == "1"_fx);
}
