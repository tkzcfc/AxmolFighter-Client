#include "BuffTestSupport.h"

#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/combat/CombatRules.h"
#include "mugen/sim/life/EntityFactory.h"

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
int32_t nextRoleId()
{
    static int32_t n = 99030000;
    return n++;
}

int32_t nextEffectId()
{
    static int32_t n = 99040000;
    return n++;
}

int32_t nextHitId()
{
    static int32_t n = 99050000;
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

RoleDef roleWithId(int32_t id)
{
    const auto* source = conf::Config::instance().find<RoleDef>(101);
    REQUIRE(source != nullptr);
    RoleDef role = *source;
    role.id       = id;
    role.aiId.clear();
    role.buffIds.clear();
    role.timeRage.clear();
    return role;
}

HitDef noDamageHit(int32_t id)
{
    HitDef hit;
    hit.id         = id;
    hit.hitType    = -1;
    hit.hitCounts  = -1;
    hit.hitInterval = -1;
    hit.hitMust    = 1;
    return hit;
}

EffectDef effectWithHit(int32_t id, int32_t hitId, EffectHitTarget target)
{
    EffectDef effect;
    effect.id         = id;
    effect.hitId      = hitId;
    effect.hitTarget  = static_cast<int32_t>(target);
    effect.autoRelease = 1;
    return effect;
}

SpawnRequest roleRequest(int32_t roleId)
{
    SpawnRequest request;
    request.kind     = SpawnKind::Role;
    request.configId = roleId;
    request.level    = 1;
    request.camp     = 2;
    request.position = {};
    return request;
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
}  // namespace

TEST_CASE("role spawn admits configured buffs in source order")
{
    Harness h;
    TableGuard<RoleDef> roles;

    BuffDef first = makeBuff(nextBuffId());
    BuffDef second = makeBuff(nextBuffId());
    const int32_t firstId = h.add(first);
    const int32_t secondId = h.add(second);

    const int32_t roleId = nextRoleId();
    RoleDef role = roleWithId(roleId);
    role.buffIds = {firstId, secondId};
    roles.add(std::move(role));

    const Entity entity = life::rules::materialize(h.world, roleRequest(roleId), SpawnStage::RoleTimeline);
    REQUIRE(entity.value != 0);
    const auto& instances = h.world.ecs().get<BuffListComponent>(entity).instances;
    REQUIRE(instances.size() == 2);
    CHECK(instances[0].id == firstId);
    CHECK(instances[1].id == secondId);
    CHECK(instances[0].applicator == entity);
    CHECK(instances[1].applicator == entity);
}

TEST_CASE("health hitRestrain gates direct damage at the shared HP entry")
{
    Harness h;
    TableGuard<RoleDef> roles;
    const int32_t attackerBlockedId = nextRoleId();
    const int32_t targetBlockedId   = nextRoleId();
    const int32_t allowedId         = nextRoleId();

    RoleDef attacker = roleWithId(attackerBlockedId);
    attacker.hitRestrain = {0, 1, 1};
    roles.add(std::move(attacker));
    RoleDef target = roleWithId(targetBlockedId);
    target.hitRestrain = {1, 0, 1};
    roles.add(std::move(target));
    RoleDef allowed = roleWithId(allowedId);
    allowed.hitRestrain = {1, 1, 1};
    roles.add(std::move(allowed));

    h.world.ecs().get<IdentityComponent>(h.self).configId  = attackerBlockedId;
    h.world.ecs().get<IdentityComponent>(h.other).configId = allowedId;
    const Fixed before = h.world.ecs().get<HealthComponent>(h.other).hp;
    health::rules::applyDelta(h.world, h.other, Fixed::fromInt(-100), HpCause::Hit, h.self, h.self);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).hp == before);

    h.world.ecs().get<IdentityComponent>(h.self).configId  = allowedId;
    h.world.ecs().get<IdentityComponent>(h.other).configId = targetBlockedId;
    health::rules::applyDelta(h.world, h.other, Fixed::fromInt(-100), HpCause::Hit, h.self, h.self);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).hp == before);
    health::rules::applyDelta(h.world, h.other, Fixed::fromInt(-100), HpCause::Dot, h.self);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).hp == before);

    h.world.ecs().get<IdentityComponent>(h.self).configId  = allowedId;
    h.world.ecs().get<IdentityComponent>(h.other).configId = allowedId;
    health::rules::applyDelta(h.world, h.other, Fixed::fromInt(-100), HpCause::Hit, h.self, h.self);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).hp == before - Fixed::fromInt(100));
    health::rules::applyDelta(h.world, h.other, Fixed::fromInt(-100), HpCause::Dot, h.self);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).hp == before - Fixed::fromInt(200));
}

TEST_CASE("effect spawn admits owner buffs and special ability")
{
    Harness h;
    TableGuard<EffectDef> effects;

    BuffDef buff = makeBuff(nextBuffId());
    const int32_t buffId = h.add(buff);
    const int32_t abilityId = nextAbilityId();
    AbilityDef ability;
    ability.id       = abilityId;
    ability.status   = LowerStatus::Lowered;
    ability.subType  = 0;
    ability.events   = {TriggerPoint::InitAbility};
    h.addAbility(ability);

    const int32_t effectId = nextEffectId();
    EffectDef effect;
    effect.id               = effectId;
    effect.buffId           = {buffId};
    effect.specialabilityId = abilityId;
    effects.add(std::move(effect));

    const Entity entity = life::rules::materialize(h.world, effectRequest(effectId, h.self), SpawnStage::EffectTimeline);
    REQUIRE(entity.value != 0);
    CHECK(findBuff(h.world, h.self, buffId) != nullptr);
    const auto& abilities = h.world.ecs().get<AbilityListComponent>(h.self).instances;
    REQUIRE(abilities.size() == 1);
    CHECK(abilities[0].id == abilityId);
}

TEST_CASE("effect hitTarget gates ally and self, then admits buffAllId")
{
    Harness h;
    TableGuard<EffectDef> effects;
    TableGuard<HitDef> hits;

    auto& otherIdentity = h.world.ecs().get<IdentityComponent>(h.other);
    otherIdentity.camp       = h.world.ecs().get<IdentityComponent>(h.self).camp;
    otherIdentity.hostileMask = h.world.ecs().get<IdentityComponent>(h.self).hostileMask;

    BuffDef allyBuff = makeBuff(nextBuffId());
    const int32_t allyBuffId = h.add(allyBuff);
    const int32_t hitId = nextHitId();
    hits.add(noDamageHit(hitId));
    const int32_t effectId = nextEffectId();
    EffectDef effect = effectWithHit(effectId, hitId, EffectHitTarget::Ally);
    effect.buffAllId = allyBuffId;
    effects.add(effect);

    const Entity effectEntity = life::rules::materialize(h.world, effectRequest(effectId, h.self), SpawnStage::EffectTimeline);
    REQUIRE(effectEntity.value != 0);
    h.world.ecs().singleton<EventQueue<ContactEvent>>().push({effectEntity, h.other, ContactPhase::Began, {}});
    runCombat(h.world);
    CHECK(findBuff(h.world, h.other, allyBuffId) != nullptr);
    CHECK(findBuff(h.world, h.self, allyBuffId) == nullptr);
    CHECK(h.world.ecs().get<HitTrackerComponent>(effectEntity).hitCount == 0);

    combat::rules::HitContext selfContext;
    CHECK(combat::rules::gate(h.world, {effectEntity, h.self, ContactPhase::Began, {}}, selfContext));

    effect.hitTarget = static_cast<int32_t>(EffectHitTarget::Enemy);
    effects.add(effect);
    const Entity blockedEffect = life::rules::materialize(h.world, effectRequest(effectId, h.self), SpawnStage::EffectTimeline);
    combat::rules::HitContext blocked;
    CHECK_FALSE(combat::rules::gate(h.world, {blockedEffect, h.other, ContactPhase::Began, {}}, blocked));
}

TEST_CASE("effect hitTarget All damages enemies and admits buffAllId to allies")
{
    Harness h;
    h.world.ecs().add(h.other, HitStateComponent{});
    TableGuard<EffectDef> effects;
    TableGuard<HitDef> hits;

    const auto& selfIdentity = h.world.ecs().get<IdentityComponent>(h.self);
    const Entity ally = spawnActor(h.world, 1, static_cast<int32_t>(selfIdentity.camp),
                                   static_cast<int32_t>(selfIdentity.hostileMask));

    BuffDef allyBuff = makeBuff(nextBuffId());
    BuffDef enemyBuff = makeBuff(nextBuffId());
    const int32_t allyBuffId  = h.add(allyBuff);
    const int32_t enemyBuffId = h.add(enemyBuff);
    const int32_t hitId = nextHitId();
    hits.add(noDamageHit(hitId));
    const int32_t effectId = nextEffectId();
    EffectDef effect = effectWithHit(effectId, hitId, EffectHitTarget::All);
    effect.buffAllId = allyBuffId;
    effect.debuffId  = {enemyBuffId};
    effects.add(effect);

    const Entity effectEntity = life::rules::materialize(h.world, effectRequest(effectId, h.self), SpawnStage::EffectTimeline);
    REQUIRE(effectEntity.value != 0);
    auto& contacts = h.world.ecs().singleton<EventQueue<ContactEvent>>();
    contacts.push({effectEntity, ally, ContactPhase::Began, {}});
    contacts.push({effectEntity, h.other, ContactPhase::Began, {}});
    runCombat(h.world);

    CHECK(findBuff(h.world, ally, allyBuffId) != nullptr);
    CHECK(findBuff(h.world, h.self, allyBuffId) == nullptr);
    CHECK(findBuff(h.world, h.other, enemyBuffId) != nullptr);
    CHECK(findBuff(h.world, ally, enemyBuffId) == nullptr);
    CHECK(h.world.ecs().get<HitTrackerComponent>(effectEntity).hitCount == 1);

    EffectDef allyHitEffect = effectWithHit(nextEffectId(), hitId, EffectHitTarget::AllyHit);
    effects.add(allyHitEffect);
    const Entity allyHitEntity =
        life::rules::materialize(h.world, effectRequest(allyHitEffect.id, h.self), SpawnStage::EffectTimeline);
    combat::rules::HitContext allyHitAlly;
    combat::rules::HitContext allyHitEnemy;
    CHECK(combat::rules::gate(h.world, {allyHitEntity, ally, ContactPhase::Began, {}}, allyHitAlly));
    CHECK_FALSE(combat::rules::gate(h.world, {allyHitEntity, h.other, ContactPhase::Began, {}}, allyHitEnemy));
}

TEST_CASE("timeRage admits configured buffs once the timer expires")
{
    Harness h;
    TableGuard<RoleDef> roles;

    BuffDef rageBuff = makeBuff(nextBuffId());
    const int32_t rageBuffId = h.add(rageBuff);
    const int32_t roleId = nextRoleId();
    RoleDef role = roleWithId(roleId);
    role.roleType = static_cast<int32_t>(EntityRoleType::kMonster);
    // 复制自英雄行，改成怪物后须换用怪物属性曲线分段。
    role.attributeProfileId = 140000;
    role.timeRage = {{1}, {1}, {rageBuffId}};
    roles.add(std::move(role));

    const Entity entity = life::rules::materialize(h.world, roleRequest(roleId), SpawnStage::RoleTimeline);
    REQUIRE(entity.value != 0);
    CHECK(findBuff(h.world, entity, rageBuffId) == nullptr);
    REQUIRE(h.world.ecs().has<TimeRageComponent>(entity));
    CHECK(h.world.ecs().get<TimeRageComponent>(entity).remainingSec == Fixed::fromInt(1));

    auto& clock = h.world.ecs().singleton<WorldClock>();
    clock.dtSec = Fixed::fromInt(1);
    clock.dtMs  = Fixed::fromInt(1000);
    runVitalsTick(h.world);
    CHECK(findBuff(h.world, entity, rageBuffId) != nullptr);
    CHECK(h.world.ecs().get<TimeRageComponent>(entity).triggered);

    const uint32_t serial = findBuff(h.world, entity, rageBuffId)->serial;
    runVitalsTick(h.world);
    CHECK(findBuff(h.world, entity, rageBuffId)->serial == serial);
}

TEST_CASE("crazy EP decay uses RoleDef rate scaled by CpCostScale")
{
    Harness h;
    TableGuard<RoleDef> roles;

    const int32_t roleId = nextRoleId();
    RoleDef role = roleWithId(roleId);
    role.crazyEpDecayPerMs = "0.5"_fx;
    roles.add(std::move(role));
    h.world.ecs().get<IdentityComponent>(h.self).configId = roleId;
    h.world.ecs().get<SkillCastComponent>(h.self).crazy = true;
    auto& health = h.world.ecs().get<HealthComponent>(h.self);
    health.ep    = Fixed::fromInt(1000);

    auto& clock = h.world.ecs().singleton<WorldClock>();
    clock.dtSec = "0.01"_fx;
    clock.dtMs  = Fixed::fromInt(10);
    // 中性倍率：10 毫秒 × 0.5。
    runVitalsTick(h.world);
    CHECK(health.ep == Fixed::fromInt(995));

    // 消耗倍率 +0.5 后为 1.5 倍。
    h.world.ecs().get<StatsComponent>(h.self).mods.push_back(
        {static_cast<int32_t>(BuffStat::CpCostScale), "0.5"_fx, 0});
    runVitalsTick(h.world);
    CHECK(health.ep == "987.5"_fx);
    CHECK(h.world.ecs().get<SkillCastComponent>(h.self).crazy);
}

TEST_CASE("crazy EP decay negative CpCostScale restores EP up to max")
{
    Harness h;
    TableGuard<RoleDef> roles;

    const int32_t roleId = nextRoleId();
    RoleDef role = roleWithId(roleId);
    role.crazyEpDecayPerMs = "0.5"_fx;
    roles.add(std::move(role));
    h.world.ecs().get<IdentityComponent>(h.self).configId = roleId;
    h.world.ecs().get<SkillCastComponent>(h.self).crazy = true;
    auto& health = h.world.ecs().get<HealthComponent>(h.self);
    health.ep    = Fixed::fromInt(990);

    auto& clock = h.world.ecs().singleton<WorldClock>();
    clock.dtSec = "0.01"_fx;
    clock.dtMs  = Fixed::fromInt(10);
    // 倍率 1 + (-2) = -1：10 毫秒 × 0.5 × -1 使 EP 增加 5，上限为 maxEp。
    h.world.ecs().get<StatsComponent>(h.self).mods.push_back(
        {static_cast<int32_t>(BuffStat::CpCostScale), Fixed::fromInt(-2), 0});
    runVitalsTick(h.world);
    CHECK(health.ep == Fixed::fromInt(995));
    CHECK(h.world.ecs().get<SkillCastComponent>(h.self).crazy);

    runVitalsTick(h.world);
    CHECK(health.ep == health.maxEp);
    runVitalsTick(h.world);
    CHECK(health.ep == health.maxEp);
}
