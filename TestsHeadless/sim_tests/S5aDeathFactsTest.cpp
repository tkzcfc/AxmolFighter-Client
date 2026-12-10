#include "BuffTestSupport.h"
#include "InputTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/combat/CombatRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/skill/SkillRules.h"

#include <algorithm>
#include <string>
#include <utility>
#include <variant>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 使用同一真实职业装配，槽位与非槽位英雄只在工厂请求中区分。
PlayerSetup playerSetup()
{
    const auto roleId = character_class::defaultRoleId(CharacterClass::kSwordman);
    REQUIRE(roleId.has_value());
    auto player = loadout::defaultSetup(*roleId);
    player.level = 1;
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    player.slot = 0;
    player.isAi = false;
    return player;
}

// 默认关闭房间导演；复活用例另外启用真实副本入口。
World makeWorld(bool controlled = false, bool copy = false)
{
    buff_test::loadAssets();
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.seed = 31;
    setup.aiEnabled = false;
    if (controlled || copy)
        setup.players.push_back(playerSetup());
    World world;
    if (copy)
    {
        setup.roomId = 2010101;
        setup.copyId = 101;
        REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    }
    else
        REQUIRE(world.init(setup));
    return world;
}

// 实体身份、动作、属性、技能簿与寿命均由工厂创建。
Entity spawnRole(World& world, int32_t roleId, EntityCamp camp = EntityCamp::Our, bool controlled = false,
                 Entity owner = {}, int32_t lifetimeMs = 0)
{
    SpawnRequest request;
    request.kind = SpawnKind::Role;
    request.configId = roleId;
    request.camp = static_cast<int32_t>(camp);
    request.level = 1;
    request.hasPlayerSlot = controlled;
    request.playerSlot = 0;
    request.owner = owner;
    request.lifetimeMs = lifetimeMs;
    request.position.x = camp == EntityCamp::Our ? "-1000"_fx : "1000"_fx;
    const Entity entity = life::rules::materialize(world, request, SpawnStage::Lifecycle);
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(world.ecs().get<HealthComponent>(entity).hp > Fixed{});
    return entity;
}

// 这些测试沿用现有死亡动作夹具；清除附带配置使钩子观察独立。
void isolateRole(RoleDef& row)
{
    row.aiId.clear();
    row.buffIds.clear();
    row.timeRage.clear();
    row.hitRestrain = {1, 1, 1};
    row.koEffectId = 0;
    row.deathEffectId = 0;
}

// 对受击许可与结果只覆盖一行真实特效和其命中配置。
const EffectDef& contactEffect()
{
    const auto& config = conf::Config::instance();
    const auto& rows = config.table<EffectDef>();
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const EffectDef& row) {
        return config.find<HitDef>(row.hitId) != nullptr;
    });
    REQUIRE(found != rows.end());
    return *found;
}

// 不带时间轴、减益或表现派生，仍使用真实工厂与 CombatSystem 接触入口。
void isolateContact(EffectDef& effect, HitDef& hit)
{
    const int32_t effectId = effect.id;
    const int32_t hitId = hit.id;
    effect = EffectDef{};
    effect.id = effectId;
    effect.hitId = hitId;
    effect.hitTarget = static_cast<int32_t>(EffectHitTarget::Enemy);
    effect.autoRelease = 1;
    hit = HitDef{};
    hit.id = hitId;
    hit.hitType = 0;
    hit.hitCounts = -1;
    hit.hitInterval = -1;
    hit.hitMust = 1;
    hit.hurtRate = "1"_fx;
    hit.pvpHurtRate = "1"_fx;
}

// 接触是 CombatSystem 的公开事实输入，不伪造 HitEvent 或击杀结果。
Entity queueContact(World& world, int32_t effectId, Entity attacker, Entity target)
{
    SpawnRequest request;
    request.kind = SpawnKind::Effect;
    request.configId = effectId;
    request.owner = attacker;
    const Entity effect = life::rules::materialize(world, request, SpawnStage::Combat);
    REQUIRE(world.ecs().alive(effect));
    world.ecs().singleton<EventQueue<ContactEvent>>().push({effect, target, ContactPhase::Began, {}});
    return effect;
}

// 探针通过真实 Buff 准入，允许死后执行以免死亡门控掩盖误调用。
int32_t admitBuff(World& world, Entity entity, buff_test::BuffDefGuard& guard, BuffDef def)
{
    const int32_t id = guard.add(std::move(def));
    BuffContext context;
    context.applicator = entity;
    context.target = entity;
    buff::rules::admit(world, entity, id, context);
    REQUIRE(buff_test::findBuff(world, entity, id) != nullptr);
    return id;
}

// 不同 EP 增量区分 BeforeDeath 与 HpChange 的实际分派。
void addHook(World& world, Entity entity, buff_test::BuffDefGuard& guard, TriggerPoint point, Fixed pulse)
{
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    def.admission.addType = 1;
    def.lifecycle.executeType = 3;
    def.activation.beginOn = point;
    def.onBegin.push_back(buff_test::resourceOp(ResourceId::Ep, buff_test::constVal(pulse)));
    admitBuff(world, entity, guard, std::move(def));
}

// 空输入仍经过整张调度表。
void tick(World& world)
{
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

// 在实体回收前保留诊断键，帧末只计真实事实队列的 DebugSink 输出。
std::string roleKey(const World& world, Entity entity)
{
    const auto& identity = world.ecs().get<IdentityComponent>(entity);
    return "role:" + std::to_string(identity.configId) + '#' + std::to_string(identity.ordinal);
}

// 精确匹配避免把其他实体或配置前缀算进死亡次数。
int traceCount(const World& world, const std::string& line)
{
    return static_cast<int>(std::count(world.traceLines().begin(), world.traceLines().end(), line));
}

// 保留真实职业装配的普攻入口，不依赖技能簿下标。
int32_t attackIndex(const World& world, Entity entity)
{
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const int32_t index = book.find(basicActionKey(conf::EnumBasicAction::Attack), 1);
    REQUIRE(index != kNoSkill);
    return index;
}

// 独立反序列化分支覆盖队列、动作时钟与生命周期标记的继续执行。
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

// 每帧核对世界、随机流和事实旁证，避免只比较最终布局。
void checkMatched(const World& world, const World& other)
{
    CHECK(other.frame() == world.frame());
    CHECK(other.hash() == world.hash());
    CHECK(hashCanonical(other.ecs().singleton<RngState>()) == hashCanonical(world.ecs().singleton<RngState>()));
    CHECK(other.traceLines() == world.traceLines());
}
}  // namespace

TEST_CASE("S5a death facts: factory Machine HP depletion skips BeforeDeath and fires HpChange")
{
    bool machine = true;
    SUBCASE("Machine remains logically alive at zero HP") {}
    SUBCASE("ordinary lethal HP still announces a death request") { machine = false; }
    World world = makeWorld();
    test::ScopedConfigOverride role(conf::Config::instance().get<RoleDef>(21881));
    isolateRole(role.value());
    role.value().roleType = static_cast<int32_t>(machine ? EntityRoleType::kMachine : EntityRoleType::kMonster);
    role.value().hitCount = -1;
    const Entity attacker = spawnRole(world, playerSetup().roleId);
    const Entity target = spawnRole(world, role.value().id, EntityCamp::Enemy);
    CHECK(world.ecs().get<HealthComponent>(target).machineHitsRemaining == (machine ? -1 : 0));
    buff_test::BuffDefGuard buffs;
    addHook(world, target, buffs, TriggerPoint::BeforeDeath, "1"_fx);
    addHook(world, target, buffs, TriggerPoint::HpChange, "10"_fx);
    const Fixed hp = world.ecs().get<HealthComponent>(target).hp;
    health::rules::applyDelta(world, target, -hp, HpCause::Hit, attacker, {});
    const auto& health = world.ecs().get<HealthComponent>(target);
    CHECK(health.hp == Fixed{});
    CHECK(health.dead == !machine);
    CHECK(health.ep == (machine ? "10"_fx : "1"_fx));
    const auto& hpEvents = world.ecs().singleton<EventQueue<HpEvent>>().items;
    REQUIRE(hpEvents.size() == 1);
    CHECK(hpEvents.front().delta == -hp);
    const auto& requests = world.ecs().singleton<EventQueue<DeathRequest>>().items;
    CHECK(requests.size() == (machine ? 0u : 1u));
    if (!requests.empty())
    {
        CHECK(requests.front().entity == target);
        CHECK(requests.front().killer == attacker);
    }
    const std::string key = roleKey(world, target);
    tick(world);
    CHECK(traceCount(world, "death " + key) == (machine ? 0 : 1));
    CHECK(world.ecs().get<RoleStateComponent>(target).deathRequested == !machine);
}

TEST_CASE("S5a death facts: canonical contact admission rejects dead positive HP and admits living zero HP")
{
    bool dead = false;
    bool zeroHp = true;
    bool finite = false;
    SUBCASE("zero HP living Machine") {}
    SUBCASE("positive HP dead Machine") { dead = true; zeroHp = false; }
    SUBCASE("positive HP living control") { zeroHp = false; }
    SUBCASE("positive-count Machine keeps an accepted damage control") { zeroHp = false; finite = true; }
    World world = makeWorld();
    test::ScopedConfigOverride role(conf::Config::instance().get<RoleDef>(21881));
    isolateRole(role.value());
    role.value().roleType = static_cast<int32_t>(EntityRoleType::kMachine);
    role.value().hitCount = finite ? 2 : -1;
    test::ScopedConfigOverride effect(contactEffect());
    test::ScopedConfigOverride hit(conf::Config::instance().get<HitDef>(effect.value().hitId));
    isolateContact(effect.value(), hit.value());
    const Entity attacker = spawnRole(world, playerSetup().roleId);
    const Entity target = spawnRole(world, role.value().id, EntityCamp::Enemy);
    // 显式边界状态使查询与接触测试不依赖上一用例的 HP 修复。
    world.ecs().get<StatsComponent>(target).base[static_cast<size_t>(StatId::Hp)] = "1000000"_fx;
    auto& health = world.ecs().get<HealthComponent>(target);
    health.maxHp = world.ecs().get<StatsComponent>(target).maxHp();
    health.dead = dead;
    health.hp = zeroHp ? Fixed{} : health.maxHp;
    const Entity carrier = queueContact(world, effect.value().id, attacker, target);
    const uint64_t before = world.hash();
    const uint64_t rngBefore = hashCanonical(world.ecs().singleton<RngState>());
    for (int i = 0; i < 4; ++i)
    {
        CHECK(health::rules::isDead(health) == dead);
        combat::rules::HitContext context;
        CHECK(combat::rules::gate(world, {carrier, target, ContactPhase::Began, {}}, context) == !dead);
    }
    CHECK(world.hash() == before);
    CHECK(hashCanonical(world.ecs().singleton<RngState>()) == rngBefore);
    runCombat(world);
    const auto& hits = world.ecs().singleton<EventQueue<HitEvent>>().items;
    CHECK(hits.size() == (!dead && finite ? 1u : 0u));
    CHECK(world.ecs().get<HitTrackerComponent>(carrier).hitCount == (dead ? 0 : 1));
    if (!dead)
    {
        if (finite)
        {
            REQUIRE(hits.size() == 1);
            CHECK(hits.front().result == HitResult::Hit);
            CHECK_FALSE(hits.front().killed);
        }
        CHECK_FALSE(world.ecs().get<HealthComponent>(target).dead);
        CHECK(world.ecs().get<ComboMeterComponent>(attacker).killedTargets.empty());
        CHECK(world.ecs().get<ComboMeterComponent>(attacker).count == (finite ? 1 : 0));
        CHECK(world.ecs().get<HealthComponent>(target).machineHitsRemaining == (finite ? 1 : -1));
        CHECK((hashCanonical(world.ecs().singleton<RngState>()) != rngBefore) == finite);
    }
}

TEST_CASE("S5a death facts: hit killed fact survives synchronous AfterHit HP changes")
{
    bool lethalDamage = true;
    SUBCASE("lethal damage remains credited after callback healing") {}
    SUBCASE("callback death cannot relabel nonlethal damage") { lethalDamage = false; }
    World world = makeWorld();
    test::ScopedConfigOverride role(conf::Config::instance().get<RoleDef>(21881));
    isolateRole(role.value());
    test::ScopedConfigOverride effect(contactEffect());
    test::ScopedConfigOverride hit(conf::Config::instance().get<HitDef>(effect.value().hitId));
    isolateContact(effect.value(), hit.value());
    const Entity attacker = spawnRole(world, playerSetup().roleId);
    const Entity target = spawnRole(world, role.value().id, EntityCamp::Enemy);
    world.ecs().get<StatsComponent>(target).base[static_cast<size_t>(StatId::Hp)] = "1000000"_fx;
    auto& health = world.ecs().get<HealthComponent>(target);
    health.maxHp = world.ecs().get<StatsComponent>(target).maxHp();
    health.hp = lethalDamage ? "1"_fx : health.maxHp;
    buff_test::BuffDefGuard buffs;
    auto child = buff_test::makeBuff(buff_test::nextBuffId());
    child.admission.addType = 1;
    child.onEnter.push_back(buff_test::resourceOp(ResourceId::Hp,
                                                 buff_test::constVal(lethalDamage ? health.maxHp : -health.maxHp)));
    const int32_t childId = buffs.add(std::move(child));
    auto callback = buff_test::makeBuff(buff_test::nextBuffId());
    callback.lifecycle.executeType = 3;
    callback.activation.beginOn = TriggerPoint::AfterHit;
    BuffOp apply;
    apply.kind = BuffOpKind::Apply;
    apply.to = ApplyTo::EventTarget;
    apply.ids = {childId};
    callback.onBegin.push_back(apply);
    admitBuff(world, attacker, buffs, std::move(callback));
    queueContact(world, effect.value().id, attacker, target);
    runCombat(world);
    REQUIRE(buff_test::findBuff(world, target, childId) != nullptr);
    REQUIRE(world.ecs().singleton<EventQueue<HitEvent>>().items.size() == 1);
    const auto& fact = world.ecs().singleton<EventQueue<HitEvent>>().items.front();
    CHECK(fact.damage > Fixed{});
    CHECK(fact.killed == lethalDamage);
    CHECK(world.ecs().get<HealthComponent>(target).dead);
    CHECK((world.ecs().get<HealthComponent>(target).hp > Fixed{}) == lethalDamage);
    const auto& killed = world.ecs().get<ComboMeterComponent>(attacker).killedTargets;
    CHECK(killed.size() == (lethalDamage ? 1u : 0u));
}

TEST_CASE("S5a death facts: SkillAi target admission reads canonical death without query effects")
{
    bool dead = false;
    bool zeroHp = true;
    SUBCASE("living zero HP target is a valid opponent") {}
    SUBCASE("dead positive HP target is rejected") { dead = true; zeroHp = false; }
    SUBCASE("healthy opponent control") { zeroHp = false; }
    World world = makeWorld();
    const Entity caster = spawnRole(world, playerSetup().roleId);
    const Entity target = spawnRole(world, 21881, EntityCamp::Enemy);
    const auto& rows = conf::Config::instance().table<SkillAiDef>();
    REQUIRE_FALSE(rows.empty());
    test::ScopedConfigOverride ai(rows.front());
    const int32_t aiId = ai.value().id;
    ai.value() = SkillAiDef{};
    ai.value().id = aiId;
    ai.value().oppDisX = {0, 100};
    ai.value().mustAll = {1};
    const int32_t index = attackIndex(world, caster);
    auto& runtime = world.ecs().get<SkillBookComponent>(caster).skills[static_cast<size_t>(index)];
    skill::rules::initSkillAiRuntime(world, caster, runtime, aiId, false);
    world.ecs().get<IntentComponent>(caster).target = target;
    world.ecs().get<TransformComponent>(target).position = world.ecs().get<TransformComponent>(caster).position;
    auto& health = world.ecs().get<HealthComponent>(target);
    health.dead = dead;
    health.hp = zeroHp ? Fixed{} : health.maxHp;
    const uint64_t before = world.hash();
    const uint64_t rngBefore = hashCanonical(world.ecs().singleton<RngState>());
    for (int i = 0; i < 4; ++i)
        CHECK(skill::rules::queryCastAvailability(world, caster, index, CastSource::AiDirect) ==
              (dead ? skill::rules::CastAvailability::SkillAiRejected : skill::rules::CastAvailability::Ok));
    CHECK(world.hash() == before);
    CHECK(hashCanonical(world.ecs().singleton<RngState>()) == rngBefore);
    const auto prepared = skill::rules::prepareCast(world, caster, index, CastSource::AiDirect);
    CHECK(prepared.has_value() == !dead);
    if (prepared)
        CHECK(skill::rules::commitCast(world, caster, *prepared));
    CHECK(world.ecs().get<SkillCastComponent>(caster).skill == (dead ? kNoSkill : index));
}

TEST_CASE("S5a death facts: real player input admits living zero HP and rejects dead positive HP")
{
    bool dead = false;
    bool zeroHp = true;
    SUBCASE("zero HP living input") {}
    SUBCASE("positive HP dead input") { dead = true; zeroHp = false; }
    SUBCASE("healthy input control") { zeroHp = false; }
    World world = makeWorld(true);
    const Entity entity = spawnRole(world, playerSetup().roleId, EntityCamp::Our, true);
    auto& health = world.ecs().get<HealthComponent>(entity);
    health.dead = dead;
    health.hp = zeroHp ? Fixed{} : health.maxHp;
    const std::string prefix = "cast " + roleKey(world, entity) + ' ';
    world.tick(inputtest::frameWith(world.frame() + 1, inputtest::tapInput(0, InputKey::Attack)));
    const auto casts = std::count_if(world.traceLines().begin(), world.traceLines().end(),
                                     [&](const std::string& line) { return line.starts_with(prefix); });
    CHECK(casts == (dead ? 0 : 1));
    CHECK((world.ecs().get<SkillCastComponent>(entity).skill != kNoSkill) == !dead);
}

TEST_CASE("S5a death facts: lethal hero ticks announce then complete once and retain every hero")
{
    bool controlled = true;
    SUBCASE("player slot hero") {}
    SUBCASE("hero identity without a player slot") { controlled = false; }
    World world = makeWorld(controlled);
    const Entity entity = spawnRole(world, playerSetup().roleId, EntityCamp::Our, controlled);
    const Entity killer = spawnRole(world, 21881, EntityCamp::Enemy);
    REQUIRE(world.ecs().get<IdentityComponent>(entity).roleType == EntityRoleType::kHero);
    CHECK(world.ecs().get<IdentityComponent>(entity).playerSlot.has_value() == controlled);
    world.ecs().get<MotionStateComponent>(entity).rate = "0.5"_fx;
    const std::string key = roleKey(world, entity);
    health::rules::applyDelta(world, entity, -world.ecs().get<HealthComponent>(entity).hp, HpCause::Hit, killer, {});
    int logical = 0;
    int completed = 0;
    uint64_t logicalFrame = 0;
    uint64_t completedFrame = 0;
    int afterCompletion = 0;
    for (int frame = 0; frame < 360 && afterCompletion < 20; ++frame)
    {
        tick(world);
        const int announcements = traceCount(world, "death " + key);
        const int completions = traceCount(world, "deathcompleted " + key);
        logical += announcements;
        completed += completions;
        if (announcements != 0)
        {
            logicalFrame = world.frame();
            CHECK(completions == 0);
        }
        if (completions != 0)
            completedFrame = world.frame();
        if (!world.ecs().alive(entity))
            break;
        const auto& state = world.ecs().get<RoleStateComponent>(entity);
        CHECK(state.deathKiller == killer);
        if (state.state == RoleStateId::Death)
            CHECK(world.ecs().get<MotionStateComponent>(entity).rate == "1"_fx);
        if (state.deathCompleted)
        {
            CHECK(state.state == RoleStateId::Death);
            CHECK(state.deathAnnounced);
            CHECK(world.ecs().get<HitStateComponent>(entity).animationEnd);
            CHECK(state.stateMs > Fixed::fromInt(conf::kRoleDeathTime));
            ++afterCompletion;
        }
    }
    CHECK(logical == 1);
    CHECK(completed == 1);
    CHECK(logicalFrame > 0);
    CHECK(completedFrame > logicalFrame);
    CHECK(afterCompletion == 20);
    REQUIRE(world.ecs().alive(entity));
    CHECK(world.ecs().get<RoleStateComponent>(entity).deathCompleted);
    CHECK_FALSE(world.ecs().has<DespawningComponent>(entity));
}

TEST_CASE("S5a death facts: completion requires Death body animation displacement and strict time")
{
    World world = makeWorld(true);
    bool retainHero = true;
    bool controlled = false;
    bool initiallyBlocked = true;
    bool wrongBody = false;
    bool animationPending = false;
    bool displacementPending = false;
    bool atThreshold = false;
    int32_t displacementId = 133;
    SUBCASE("wrong body cannot complete") { wrongBody = true; }
    SUBCASE("animation must finish") { animationPending = true; }
    SUBCASE("configured displacement must finish") { displacementPending = true; }
    SUBCASE("time equal to threshold is insufficient") { atThreshold = true; }
    SUBCASE("minus one displacement does not need an end flag")
    {
        initiallyBlocked = false;
        displacementId = -1;
        displacementPending = true;
    }
    SUBCASE("zero displacement does not need an end flag")
    {
        initiallyBlocked = false;
        displacementId = 0;
        displacementPending = true;
    }
    SUBCASE("ordinary completion is recorded before despawn")
    {
        initiallyBlocked = false;
        retainHero = false;
    }
    SUBCASE("player slot does not retain a non-Hero")
    {
        initiallyBlocked = false;
        retainHero = false;
        controlled = true;
    }
    const Entity entity = spawnRole(world, retainHero ? playerSetup().roleId : 21881, EntityCamp::Our, controlled);
    const Entity killer = spawnRole(world, playerSetup().roleId);
    // 隔离 DeathSystem 拥有的完成边界；自然动作推进由相邻整帧用例覆盖。
    auto& state = world.ecs().get<RoleStateComponent>(entity);
    state.state = RoleStateId::Death;
    state.deathRequested = true;
    state.deathAnnounced = true;
    state.deathKiller = killer;
    state.stateMs = Fixed::fromInt(conf::kRoleDeathTime) + (atThreshold ? Fixed{} : Fixed::fromRaw(1));
    world.ecs().get<HealthComponent>(entity).dead = true;
    auto& motion = world.ecs().get<MotionStateComponent>(entity);
    motion.motionName = wrongBody ? "stand" : role::motionName(RoleStateId::Death);
    auto& hit = world.ecs().get<HitStateComponent>(entity);
    hit.displacementId = displacementId;
    hit.animationEnd = !animationPending;
    hit.displacementEnd = !displacementPending;
    if (initiallyBlocked)
    {
        runDeath(world);
        CHECK_FALSE(state.deathCompleted);
        CHECK(world.ecs().singleton<EventQueue<DeathCompletedEvent>>().empty());
        CHECK(world.ecs().singleton<EventQueue<DespawnRequest>>().empty());
        motion.motionName = role::motionName(RoleStateId::Death);
        hit.animationEnd = true;
        hit.displacementEnd = true;
        state.stateMs = Fixed::fromInt(conf::kRoleDeathTime) + Fixed::fromRaw(1);
    }
    const uint64_t rngBefore = hashCanonical(world.ecs().singleton<RngState>());
    runDeath(world);
    CHECK(state.deathCompleted);
    const auto& completed = world.ecs().singleton<EventQueue<DeathCompletedEvent>>().items;
    REQUIRE(completed.size() == 1);
    CHECK(completed.front().entity == entity);
    CHECK(completed.front().killer == killer);
    CHECK(world.ecs().has<DespawningComponent>(entity) == !retainHero);
    CHECK(world.ecs().singleton<EventQueue<DespawnRequest>>().items.size() == (retainHero ? 0u : 1u));
    runDeath(world);
    CHECK(completed.size() == 1);
    CHECK(world.ecs().singleton<EventQueue<DeathEvent>>().empty());
    if (retainHero)
        CHECK(hashCanonical(world.ecs().singleton<RngState>()) == rngBefore);
}

TEST_CASE("S5a death facts: real revive rearms completion across clone and snapshot continuation")
{
    buff_test::loadAssets();
    test::ScopedConfigOverride copy(conf::Config::instance().get<conf::CopyConfig>(101));
    copy.value().maxRevive = 1;
    World world = makeWorld(true, true);
    const Entity entity = world.ecs().singleton<PlayerSlots>().entities.at(0);
    const std::string key = roleKey(world, entity);
    health::rules::applyDelta(world, entity, -world.ecs().get<HealthComponent>(entity).hp, HpCause::Hit, entity, {});
    World cloned = world.clone();
    World restored = restore(world);
    int logical = 0;
    int completed = 0;
    // 从尚未消费 DeathRequest 的快照走完第一轮自然死亡。
    for (int frame = 0; frame < 300; ++frame)
    {
        const FrameInput input{world.frame() + 1, {}, {}, {}};
        world.tick(input);
        cloned.tick(input);
        restored.tick(input);
        checkMatched(world, cloned);
        checkMatched(world, restored);
        logical += traceCount(world, "death " + key);
        completed += traceCount(world, "deathcompleted " + key);
    }
    CHECK(logical == 1);
    CHECK(completed == 1);
    REQUIRE(world.ecs().alive(entity));
    CHECK(world.ecs().get<RoleStateComponent>(entity).deathCompleted);
    // 再从完成后的存档继续，先验证标记不会重复产生完成事实。
    cloned = world.clone();
    restored = restore(world);
    for (int frame = 0; frame < 5; ++frame)
    {
        const FrameInput input{world.frame() + 1, {}, {}, {}};
        world.tick(input);
        cloned.tick(input);
        restored.tick(input);
        checkMatched(world, cloned);
        checkMatched(world, restored);
        CHECK(traceCount(world, "deathcompleted " + key) == 0);
    }
    REQUIRE(world.ecs().singleton<mugen::sim::RoomState>().reviving);
    FrameInput revive{world.frame() + 1, {}, {}, {}};
    revive.systemCommands.push_back(ReviveCommand{0});
    world.tick(revive);
    cloned.tick(revive);
    restored.tick(revive);
    checkMatched(world, cloned);
    checkMatched(world, restored);
    const FrameInput resume{world.frame() + 1, {}, {}, {}};
    world.tick(resume);
    cloned.tick(resume);
    restored.tick(resume);
    checkMatched(world, cloned);
    checkMatched(world, restored);
    for (World* branch : {&world, &cloned, &restored})
    {
        REQUIRE(branch->ecs().alive(entity));
        const auto& state = branch->ecs().get<RoleStateComponent>(entity);
        CHECK(state.state == RoleStateId::Idle);
        CHECK_FALSE(state.deathCompleted);
        CHECK_FALSE(state.deathRequested);
        CHECK_FALSE(state.deathAnnounced);
        CHECK(state.deathKiller.value == 0);
        CHECK_FALSE(branch->ecs().get<HealthComponent>(entity).dead);
        CHECK(branch->ecs().get<HealthComponent>(entity).hp == branch->ecs().get<HealthComponent>(entity).maxHp);
        health::rules::applyDelta(*branch, entity, -branch->ecs().get<HealthComponent>(entity).hp,
                                 HpCause::Hit, entity, {});
    }
    for (int frame = 0; frame < 300; ++frame)
    {
        const FrameInput input{world.frame() + 1, {}, {}, {}};
        world.tick(input);
        cloned.tick(input);
        restored.tick(input);
        checkMatched(world, cloned);
        checkMatched(world, restored);
        logical += traceCount(world, "death " + key);
        completed += traceCount(world, "deathcompleted " + key);
    }
    CHECK(logical == 2);
    CHECK(completed == 2);
    REQUIRE(world.ecs().alive(entity));
    CHECK(world.ecs().get<RoleStateComponent>(entity).deathCompleted);
    CHECK(world.ecs().get<RoleStateComponent>(entity).deathKiller == entity);
    CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 1);
}

TEST_CASE("S5a death facts: ordinary and timed summon ticks complete once before corpse cleanup")
{
    bool timed = false;
    SUBCASE("ordinary lethal HP completion") {}
    SUBCASE("real timed summon expiry completion") { timed = true; }
    World world = makeWorld();
    const Entity owner = spawnRole(world, playerSetup().roleId);
    const Entity entity = timed ? spawnRole(world, 310348, EntityCamp::Our, false, owner, 1000000)
                                : spawnRole(world, 21881, EntityCamp::Enemy);
    const std::string key = roleKey(world, entity);
    if (timed)
    {
        REQUIRE(world.ecs().has<SummonComponent>(entity));
        world.ecs().get<SummonComponent>(entity).remainingMs = kLogicDtMs;
    }
    else
        health::rules::applyDelta(world, entity, -world.ecs().get<HealthComponent>(entity).hp,
                                 HpCause::Hit, owner, {});
    int logical = 0;
    int completed = 0;
    int despawns = 0;
    int afterDespawn = 0;
    uint64_t logicalFrame = 0;
    uint64_t completedFrame = 0;
    uint64_t despawnFrame = 0;
    for (int frame = 0; frame < 600 && afterDespawn < 10; ++frame)
    {
        tick(world);
        const int announcements = traceCount(world, "death " + key);
        const int completions = traceCount(world, "deathcompleted " + key);
        logical += announcements;
        completed += completions;
        if (announcements != 0)
        {
            logicalFrame = world.frame();
            REQUIRE(world.ecs().alive(entity));
            CHECK(world.ecs().get<RoleStateComponent>(entity).deathKiller == (timed ? Entity{} : owner));
            CHECK_FALSE(world.ecs().get<RoleStateComponent>(entity).deathCompleted);
            if (timed)
                CHECK(world.ecs().get<SummonComponent>(entity).remainingMs == "-1"_fx);
        }
        if (completions != 0)
            completedFrame = world.frame();
        for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
            if (event.entity == entity && std::holds_alternative<EntityDespawned>(event.payload))
            {
                ++despawns;
                despawnFrame = world.frame();
            }
        if (!world.ecs().alive(entity))
            ++afterDespawn;
    }
    CHECK(logical == 1);
    CHECK(completed == 1);
    CHECK(despawns == 1);
    CHECK(completedFrame > logicalFrame);
    CHECK(completedFrame == despawnFrame);
    CHECK(afterDespawn == 10);
    CHECK_FALSE(world.ecs().alive(entity));
    CHECK(world.ecs().alive(owner));
}

TEST_CASE("S5a death facts: Machine hit helper consumes positive counts once and ignores ordinary roles")
{
    bool machine = true;
    int32_t hitCount = 2;
    SUBCASE("two accepted hits produce one credited death") {}
    SUBCASE("minus one Machine is immortal") { hitCount = -1; }
    SUBCASE("ordinary role ignores a configured positive hit count") { machine = false; }
    World world = makeWorld();
    test::ScopedConfigOverride role(conf::Config::instance().get<RoleDef>(21881));
    isolateRole(role.value());
    role.value().roleType = static_cast<int32_t>(machine ? EntityRoleType::kMachine : EntityRoleType::kMonster);
    role.value().hitCount = hitCount;
    test::ScopedConfigOverride effect(contactEffect());
    test::ScopedConfigOverride hit(conf::Config::instance().get<HitDef>(effect.value().hitId));
    isolateContact(effect.value(), hit.value());
    const Entity attacker = spawnRole(world, playerSetup().roleId);
    const Entity target = spawnRole(world, role.value().id, EntityCamp::Enemy);
    SpawnRequest request;
    request.kind = SpawnKind::Effect;
    request.configId = effect.value().id;
    request.owner = attacker;
    const Entity carrier = life::rules::materialize(world, request, SpawnStage::Combat);
    REQUIRE(world.ecs().alive(carrier));
    REQUIRE(world.ecs().get<HealthComponent>(target).machineHitsRemaining == (machine ? hitCount : 0));
    buff_test::BuffDefGuard buffs;
    addHook(world, target, buffs, TriggerPoint::BeforeDeath, "1"_fx);
    addHook(world, target, buffs, TriggerPoint::HpChange, "10"_fx);
    const Fixed hp = world.ecs().get<HealthComponent>(target).hp;
    const uint64_t rngBefore = hashCanonical(world.ecs().singleton<RngState>());
    if (machine && hitCount > 0)
    {
        CHECK_FALSE(health::rules::applyMachineHit(world, target, attacker, carrier));
        CHECK(world.ecs().get<HealthComponent>(target).machineHitsRemaining == 1);
        CHECK_FALSE(health::rules::isDead(world.ecs().get<HealthComponent>(target)));
        CHECK(world.ecs().singleton<EventQueue<DeathRequest>>().empty());
        World cloned = world.clone();
        World restored = restore(world);
        for (World* branch : {&world, &cloned, &restored})
        {
            CHECK(health::rules::applyMachineHit(*branch, target, attacker, carrier));
            const auto& health = branch->ecs().get<HealthComponent>(target);
            CHECK(health.machineHitsRemaining == 0);
            CHECK(health::rules::isDead(health));
            CHECK(health.hp == hp);
            CHECK(health.ep == Fixed{});
            CHECK(branch->ecs().singleton<EventQueue<HpEvent>>().empty());
            const auto& requests = branch->ecs().singleton<EventQueue<DeathRequest>>().items;
            REQUIRE(requests.size() == 1);
            CHECK(requests.front().entity == target);
            CHECK(requests.front().killer == attacker);
            CHECK(requests.front().effect == carrier);
            const uint64_t after = branch->hash();
            for (int i = 0; i < 4; ++i)
                CHECK_FALSE(health::rules::applyMachineHit(*branch, target, attacker, carrier));
            CHECK(branch->hash() == after);
            CHECK(hashCanonical(branch->ecs().singleton<RngState>()) == rngBefore);
            runDeath(*branch);
            const auto& announcements = branch->ecs().singleton<EventQueue<DeathEvent>>().items;
            REQUIRE(announcements.size() == 1);
            CHECK(announcements.front().entity == target);
            CHECK(announcements.front().killer == attacker);
        }
        CHECK(cloned.hash() == world.hash());
        CHECK(restored.hash() == world.hash());
    }
    else
    {
        const uint64_t before = world.hash();
        for (int i = 0; i < 4; ++i)
            CHECK_FALSE(health::rules::applyMachineHit(world, target, attacker, carrier));
        CHECK(world.hash() == before);
        CHECK(world.ecs().get<HealthComponent>(target).machineHitsRemaining == (machine ? -1 : 0));
        CHECK_FALSE(health::rules::isDead(world.ecs().get<HealthComponent>(target)));
        CHECK(world.ecs().get<HealthComponent>(target).hp == hp);
        CHECK(world.ecs().singleton<EventQueue<DeathRequest>>().empty());
        CHECK(world.ecs().singleton<EventQueue<HpEvent>>().empty());
        CHECK(hashCanonical(world.ecs().singleton<RngState>()) == rngBefore);
    }
}

TEST_CASE("S5a death facts: synthetic timed Machine expiry keeps sentinel and death priority")
{
    int32_t hitCount = 2;
    bool hitFirst = false;
    SUBCASE("expiry overrides remaining positive hit count") {}
    SUBCASE("expiry overrides immortal hit count") { hitCount = -1; }
    SUBCASE("expiry preserves an already queued hit death while forcing Death entry")
    {
        hitCount = 1;
        hitFirst = true;
    }
    World world = makeWorld();
    test::ScopedConfigOverride role(conf::Config::instance().get<RoleDef>(21881));
    isolateRole(role.value());
    role.value().roleType = static_cast<int32_t>(EntityRoleType::kMachine);
    role.value().hitCount = hitCount;
    const Entity owner = spawnRole(world, playerSetup().roleId);
    const Entity target = spawnRole(world, role.value().id, EntityCamp::Our, false, owner, 1000000);
    REQUIRE(world.ecs().has<SummonComponent>(target));
    buff_test::BuffDefGuard buffs;
    addHook(world, target, buffs, TriggerPoint::BeforeDeath, "1"_fx);
    addHook(world, target, buffs, TriggerPoint::HpChange, "10"_fx);
    // 合成规则交叠而非配置可达性；到期还必须覆盖空中霸体的普通死亡延迟。
    auto armor = buff_test::makeBuff(buff_test::nextBuffId());
    armor.persistent.push_back(buff_test::flagOp(BuffFlag::SuperArmor));
    admitBuff(world, target, buffs, std::move(armor));
    world.ecs().get<TransformComponent>(target).position.y = "1000"_fx;
    world.ecs().get<DisplacementComponent>(target).gravity = {};
    if (hitFirst)
        REQUIRE(health::rules::applyMachineHit(world, target, owner));
    world.ecs().get<SummonComponent>(target).remainingMs = kLogicDtMs;
    const std::string key = roleKey(world, target);
    tick(world);
    REQUIRE(world.ecs().alive(target));
    const auto& health = world.ecs().get<HealthComponent>(target);
    CHECK(health.dead);
    CHECK(health.hp == Fixed{});
    CHECK(health.ep == Fixed{});
    CHECK(health.machineHitsRemaining == (hitFirst ? 0 : hitCount));
    CHECK(world.ecs().get<SummonComponent>(target).remainingMs == "-1"_fx);
    CHECK(health::rules::isExpiredTimedSummon(world, target));
    CHECK(world.ecs().get<RoleStateComponent>(target).state == RoleStateId::Death);
    CHECK(world.ecs().get<RoleStateComponent>(target).deathRequested);
    CHECK(world.ecs().get<RoleStateComponent>(target).deathKiller == (hitFirst ? owner : Entity{}));
    CHECK(traceCount(world, "death " + key) == 1);
    CHECK(std::none_of(world.traceLines().begin(), world.traceLines().end(),
                       [&](const std::string& line) { return line.starts_with("hp " + key + ' '); }));
    const uint64_t before = world.hash();
    for (int i = 0; i < 4; ++i)
    {
        CHECK_FALSE(health::rules::applyMachineHit(world, target, owner));
        health::rules::expireSummon(world, target);
    }
    CHECK(world.hash() == before);
    World cloned = world.clone();
    World restored = restore(world);
    for (int frame = 0; frame < 5; ++frame)
    {
        const FrameInput input{world.frame() + 1, {}, {}, {}};
        world.tick(input);
        cloned.tick(input);
        restored.tick(input);
        checkMatched(world, cloned);
        checkMatched(world, restored);
        CHECK(traceCount(world, "death " + key) == 0);
    }
}
