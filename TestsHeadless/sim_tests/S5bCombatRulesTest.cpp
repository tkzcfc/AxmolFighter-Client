#include "BuffTestSupport.h"
#include "InputTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/skill/SkillRules.h"

#include <algorithm>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 无房间导演的真实世界；Dodge 用例保留合法玩家装配和完整输入调度。
World combatWorld()
{
    buff_test::loadAssets();
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.seed = 31;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.camp = static_cast<int32_t>(EntityCamp::Enemy);
    player.slot = 0;
    setup.players.push_back(player);
    World world;
    REQUIRE(world.init(setup));
    return world;
}

// 只覆盖既有配置行；普通接触不携带时间轴、附带能力或不相关减益。
class ContactFixture
{
public:
    ContactFixture()
        : m_world(combatWorld()), m_role(conf::Config::instance().get<RoleDef>(21881)),
          m_effect(conf::Config::instance().get<EffectDef>(103930)),
          m_hit(conf::Config::instance().get<HitDef>(100400))
    {
        auto& role = m_role.value();
        role.aiId.clear();
        role.buffIds.clear();
        role.timeRage.clear();
        role.hitRestrain = {1, 1, 1};
        role.roleType = static_cast<int32_t>(EntityRoleType::kMonster);
        role.koEffectId = 0;
        role.deathEffectId = 0;
        role.hitDisplacementId = -1;
        m_effect.value() = EffectDef{};
        effect().id = 103930;
        effect().hitId = 100400;
        effect().hitTarget = static_cast<int32_t>(EffectHitTarget::Enemy);
        effect().autoRelease = 0;
        effect().hitExtraControl = {0, 0};
        effect().effectType = 2;
        m_hit.value() = HitDef{};
        hit().id = 100400;
        hit().hitCounts = -1;
        hit().hitInterval = -1;
        hit().hitMust = 1;
        hit().hitCondition = -1;
        hit().hurtRate = "1"_fx;
        hit().pvpHurtRate = "1"_fx;
    }
    World& world() { return m_world; }
    RoleDef& role() { return m_role.value(); }
    EffectDef& effect() { return m_effect.value(); }
    HitDef& hit() { return m_hit.value(); }

    // 工厂角色提供完整受击、技能和动作组件；大血量隔离非致命路径。
    Entity actor(EntityCamp camp, bool player = false)
    {
        SpawnRequest request;
        request.kind = SpawnKind::Role;
        request.configId = player ? m_world.setup().players.front().roleId : role().id;
        request.level = 1;
        request.camp = static_cast<int32_t>(camp);
        request.hasPlayerSlot = player;
        request.playerSlot = 0;
        request.position.x = camp == EntityCamp::Our ? "-1000"_fx : "1000"_fx;
        const Entity entity = life::rules::materialize(m_world, request, SpawnStage::Lifecycle);
        REQUIRE(m_world.ecs().alive(entity));
        auto& stats = m_world.ecs().get<StatsComponent>(entity);
        stats.base[static_cast<size_t>(StatId::Hp)] = "1000000"_fx;
        stats.base[static_cast<size_t>(StatId::Atk)] = "100"_fx;
        stats.base[static_cast<size_t>(StatId::BaseDamage)] = "100"_fx;
        stats.base[static_cast<size_t>(StatId::Def)] = {};
        stats.base[static_cast<size_t>(StatId::Hit)] = "100"_fx;
        stats.base[static_cast<size_t>(StatId::Dodge)] = {};
        auto& health = m_world.ecs().get<HealthComponent>(entity);
        health.hp = health.maxHp = stats.maxHp();
        health.prevHp = health.hp;
        return entity;
    }

    // 接触事实进入真正 CombatSystem；来源技能身份仍由工厂携带。
    Entity carrier(Entity attacker, int32_t id = 103930)
    {
        SpawnRequest request;
        request.kind = SpawnKind::Effect;
        request.configId = id;
        request.owner = attacker;
        const auto& skills = conf::Config::instance().table<SkillDef>();
        REQUIRE(skills.size() > 1);
        request.source.baseSkillId = skills.front().id;
        request.source.skillId = skills[1].id;
        const Entity entity = life::rules::materialize(m_world, request, SpawnStage::Combat);
        REQUIRE(m_world.ecs().alive(entity));
        return entity;
    }

private:
    // 所有配置借用在世界退出时恢复，不插入相同配置表。
    World m_world;
    test::ScopedConfigOverride<RoleDef> m_role;
    test::ScopedConfigOverride<EffectDef> m_effect;
    test::ScopedConfigOverride<HitDef> m_hit;
};

// 事件队列只保留当前一次接触批次，不重复消费上一批。
void contact(World& world, Entity effect, Entity target)
{
    world.ecs().singleton<EventQueue<ContactEvent>>().clear();
    world.ecs().singleton<EventQueue<ContactEvent>>().push({effect, target, ContactPhase::Began, {}});
}

// 调整夹具的真实随机流到所需属性闪避分支，之后再记录期望流。
void arrangePropertyDraw(World& world, bool miss, int priorDraws = 0)
{
    for (int i = 0; i < 128; ++i)
    {
        auto next = world.ecs().singleton<RngState>().random;
        for (int j = 0; j < priorDraws; ++j)
            next.randomN(0, 100);
        const int draw = next.randomN(0, 100);
        if (miss ? draw <= 50 : draw > 0)
            return;
        world.ecs().singleton<RngState>().random.randomN(0, 100);
    }
    REQUIRE_MESSAGE(false, "A bounded property-dodge draw is required");
}

// 各类战斗和准入抽样各消费一次 randomN，不使用 DrawPolicy。
void draws(Random& expected, int count)
{
    for (int i = 0; i < count; ++i)
        expected.randomN(0, 100);
}

void checkRng(const World& world, const Random& expected)
{
    CHECK(hashCanonical(world.ecs().singleton<RngState>().random) == hashCanonical(expected));
}

// 真实准入保留概率、免疫和冷却语义；只返回配置标识，不保留实例指针。
int32_t install(World& world, Entity holder, buff_test::BuffDefGuard& defs, BuffDef def)
{
    const int32_t id = defs.add(std::move(def));
    buff::rules::admit(world, holder, id);
    REQUIRE(buff_test::findBuff(world, holder, id) != nullptr);
    return id;
}

Predicate eventPredicate(EventCheck check)
{
    Predicate pred;
    pred.kind = PredKind::Event;
    pred.subKind = static_cast<int32_t>(check);
    return pred;
}

Predicate hasBuff(int32_t id, Subject subject = Subject::Self)
{
    Predicate pred;
    pred.kind = PredKind::HasBuff;
    pred.subject = subject;
    pred.id = id;
    pred.minStacks = -1;
    return pred;
}

BuffOp apply(int32_t child, ApplyTo to)
{
    BuffOp op;
    op.kind = BuffOpKind::Apply;
    op.to = to;
    op.ids = {child};
    return op;
}

BuffDef hook(TriggerPoint point, std::vector<BuffOp> ops, std::vector<Predicate> conditions = {})
{
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    def.admission.addType = 1;
    def.lifecycle.executeType = 3;
    def.activation.beginOn = point;
    def.activation.conditions = std::move(conditions);
    def.onBegin = std::move(ops);
    return def;
}

// 每个子准入的顺序本身是事实，条件依赖上一子实例以排除独立脉冲相加。
std::vector<int32_t> addedInOrder(const World& world, const std::vector<int32_t>& ids)
{
    std::vector<int32_t> added;
    for (const auto& event : world.ecs().singleton<EventQueue<BuffEvent>>().items)
        if (event.phase == BuffPhase::Added && std::find(ids.begin(), ids.end(), event.buffId) != ids.end())
            added.push_back(event.buffId);
    return added;
}

// 只检查接触判定产生的两种提示，避免混入状态漂字。
void checkContactTips(World& world, Entity target, std::string_view expected)
{
    int count = 0;
    for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
    {
        const auto* tip = std::get_if<HurtNumberTips>(&event.payload);
        if (!tip || (tip->text != "MISS" && tip->text != "DODGE"))
            continue;
        CHECK(event.entity == target);
        CHECK(tip->text == expected);
        ++count;
    }
    CHECK(count == (expected.empty() ? 0 : 1));
}

// Dodge 必须来自真实按键和技能提交；移除技能附带状态后单独控制无敌条件。
void enterDodge(World& world, Entity hero)
{
    world.tick(inputtest::frameWith(world.frame() + 1, inputtest::tapInput(0, InputKey::Dodge)));
    REQUIRE(skill::rules::isDodging(world, hero));
    std::vector<int32_t> ids;
    for (const auto& instance : world.ecs().get<BuffListComponent>(hero).instances)
        ids.push_back(instance.id);
    for (const int32_t id : ids)
        buff::rules::remove(world, hero, id);
    REQUIRE(skill::rules::isDodging(world, hero));
}
}  // namespace

TEST_CASE("S5b rules: rejected receivers consume quota dedupe and interval before the next target")
{
    RoleStateId rejected = RoleStateId::HitFloor;
    int32_t interval = -1;
    bool miss = false;
    int pause = 0;
    SUBCASE("floor condition consumes the one deduplicated quota") {}
    SUBCASE("late Wake rejection consumes the one quota") { rejected = RoleStateId::Wake; }
    SUBCASE("early GetUp rejection still records quota") { rejected = RoleStateId::GetUp; }
    SUBCASE("floor rejection commits a positive interval") { interval = 1000; }
    SUBCASE("MISS already records and commits the positive interval") { interval = 1000; miss = true; }
    SUBCASE("cached floor contact still resolves during hitstop") { pause = 1; }
    SUBCASE("cached floor contact still resolves during boss warning") { pause = 2; }
    ContactFixture f;
    auto& world = f.world();
    f.hit().hitCounts = 1;
    f.hit().hitInterval = interval;
    f.hit().hitMust = 0;
    f.hit().hitCondition = 0;
    const Entity attacker = f.actor(EntityCamp::Our);
    const Entity first = f.actor(EntityCamp::Enemy);
    const Entity second = f.actor(EntityCamp::Enemy);
    world.ecs().get<RoleStateComponent>(first).state = rejected;
    if (miss)
    {
        world.ecs().get<RoleStateComponent>(first).state = RoleStateId::Idle;
        world.ecs().get<StatsComponent>(first).base[static_cast<size_t>(StatId::Dodge)] = "1000"_fx;
    }
    buff_test::BuffDefGuard defs;
    install(world, first, defs, hook(TriggerPoint::BeforeToBeHit,
        {buff_test::resourceOp(ResourceId::Anger, buff_test::constVal("1"_fx))},
        {eventPredicate(EventCheck::DarkHit)}));
    const Entity effect = f.carrier(attacker);
    if (pause == 1)
    {
        world.ecs().get<PauseComponent>(effect).paused = true;
        world.ecs().get<PauseComponent>(effect).freezeMs = "1000"_fx;
    }
    if (pause == 2)
    {
        world.ecs().singleton<WorldClock>().frame = 1;
        auto& warning = world.ecs().singleton<mugen::sim::RoomState>().warning;
        warning.phase = BossWarningPhase::BossBlocking;
        warning.durationFrames = 10;
        REQUIRE(room::rules::bossWarningBlocking(world));
    }
    arrangePropertyDraw(world, miss);
    auto expected = world.ecs().singleton<RngState>().random;
    draws(expected, 1);
    const Fixed hp = world.ecs().get<HealthComponent>(second).hp;
    contact(world, effect, second);
    world.ecs().singleton<EventQueue<ContactEvent>>().push({effect, first, ContactPhase::Began, {}});
    runCombat(world);
    const auto& tracker = world.ecs().get<HitTrackerComponent>(effect);
    CHECK(tracker.hitCount == 1);
    CHECK(tracker.hitTargets == (interval == -1 ? std::vector<Entity>{first} : std::vector<Entity>{}));
    CHECK(tracker.hitInterval == (interval == -1 ? Fixed{} : "1000"_fx));
    CHECK(world.ecs().get<HealthComponent>(second).hp == hp);
    CHECK(world.ecs().get<AngerComponent>(first).value ==
          (!miss && rejected != RoleStateId::GetUp ? "1"_fx : Fixed{}));
    CHECK(world.ecs().get<HitStateComponent>(first).beHitEffectId ==
          (!miss && rejected != RoleStateId::GetUp ? f.effect().id : 0));
    const auto& hits = world.ecs().singleton<EventQueue<HitEvent>>().items;
    CHECK(hits.size() == (miss ? 1u : 0u));
    if (miss && !hits.empty())
        CHECK(hits.front().result == HitResult::Miss);
    checkRng(world, expected);
    runPresentation(world);
    checkContactTips(world, first, miss ? "MISS" : "");
}

TEST_CASE("S5b rules: an invincible first contact spends one of two hits before the batch interval starts")
{
    ContactFixture f;
    auto& world = f.world();
    f.hit().hitMust = 0;
    f.hit().hitCounts = 2;
    f.hit().hitInterval = 1000;
    const Entity attacker = f.actor(EntityCamp::Our);
    const Entity first = f.actor(EntityCamp::Enemy);
    const Entity second = f.actor(EntityCamp::Enemy);
    const Entity third = f.actor(EntityCamp::Enemy);
    buff_test::BuffDefGuard defs;
    auto flag = buff_test::makeBuff(buff_test::nextBuffId());
    flag.persistent = {buff_test::flagOp(BuffFlag::Invincible)};
    install(world, first, defs, std::move(flag));
    const int32_t tail = defs.add(buff_test::makeBuff(buff_test::nextBuffId()));
    f.effect().debuffId = {tail};
    const Entity effect = f.carrier(attacker);
    // 首目标只抽一次减益准入，第二目标才抽属性闪避。倒序入队以区分创建序和接触序。
    arrangePropertyDraw(world, false, 1);
    for (const Entity target : {third, second, first})
        world.ecs().singleton<EventQueue<ContactEvent>>().push({effect, target, ContactPhase::Began, {}});
    runCombat(world);

    const auto& tracker = world.ecs().get<HitTrackerComponent>(effect);
    CHECK(tracker.hitCount == 2);
    CHECK(tracker.hitInterval == "1000"_fx);
    for (const Entity target : {first, second, third})
        CHECK(buff::rules::hasBuff(world, target, tail));
    const auto& hits = world.ecs().singleton<EventQueue<HitEvent>>().items;
    REQUIRE(hits.size() == 2);
    CHECK(hits[0].target == first);
    CHECK(hits[0].result == HitResult::NoDamage);
    CHECK(hits[0].damage == Fixed{});
    CHECK(hits[1].target == second);
    CHECK(hits[1].result == HitResult::Hit);
    CHECK(hits[1].damage > Fixed{});
    const auto& changes = world.ecs().singleton<EventQueue<HpEvent>>().items;
    REQUIRE(changes.size() == 1);
    CHECK(changes.front().entity == second);
    CHECK(changes.front().delta == -hits[1].damage);
}

TEST_CASE("S5b rules: real Hero Dodge requires invincibility control and honors mustHit RNG")
{
    bool dodge = true;
    bool invincible = true;
    bool controlled = true;
    bool must = false;
    bool floor = false;
    SUBCASE("conditional Dodge emits Evade without property draw") {}
    SUBCASE("invincible non-Dodge emits NoDamage") { dodge = false; }
    SUBCASE("Dodge without Invincible can be hit and receives the debuff tail") { invincible = false; }
    SUBCASE("extra control permits hitting an invincible Dodge") { controlled = false; }
    SUBCASE("mustHit bypasses conditional Dodge without property draw") { must = true; }
    SUBCASE("mustHit does not bypass a later floor condition") { must = true; floor = true; }
    ContactFixture f;
    auto& world = f.world();
    const Entity attacker = f.actor(EntityCamp::Our);
    const Entity target = f.actor(EntityCamp::Enemy, true);
    if (dodge)
    {
        enterDodge(world, target);
        checkContactTips(world, target, "");
    }
    f.hit().hitMust = must ? 1 : 0;
    f.effect().hitExtraControl = {controlled ? 0 : 1, 0};
    buff_test::BuffDefGuard defs;
    if (invincible)
    {
        auto flag = buff_test::makeBuff(buff_test::nextBuffId());
        flag.persistent = {buff_test::flagOp(BuffFlag::Invincible)};
        install(world, target, defs, std::move(flag));
    }
    install(world, target, defs, hook(TriggerPoint::EvadeSuccess,
        {buff_test::resourceOp(ResourceId::Anger, buff_test::constVal("1"_fx))}));
    auto tail = buff_test::makeBuff(buff_test::nextBuffId());
    tail.onEnter = {buff_test::resourceOp(ResourceId::Mp, buff_test::constVal("-3"_fx))};
    const int32_t tailId = defs.add(std::move(tail));
    f.effect().debuffId = {tailId};
    if (floor)
    {
        world.ecs().get<RoleStateComponent>(target).state = RoleStateId::HitFloor;
        world.ecs().get<TransformComponent>(target).position.y = {};
        f.hit().hitCondition = 0;
    }
    const Entity effect = f.carrier(attacker);
    const bool suppressed = invincible && controlled && !must;
    const bool accepted = !suppressed && !floor;
    const bool tailAdmitted = !dodge || accepted;
    arrangePropertyDraw(world, false);
    auto expected = world.ecs().singleton<RngState>().random;
    draws(expected, (!suppressed && !must ? 1 : 0) + (accepted ? 2 : 0) + (tailAdmitted ? 1 : 0));
    const Fixed hp = world.ecs().get<HealthComponent>(target).hp;
    contact(world, effect, target);
    runCombat(world);
    const auto& hits = world.ecs().singleton<EventQueue<HitEvent>>().items;
    CHECK(hits.size() == (floor ? 0u : 1u));
    if (!hits.empty())
        CHECK(hits.front().result == (suppressed ? (dodge ? HitResult::Evade : HitResult::NoDamage) : HitResult::Hit));
    CHECK((world.ecs().get<HealthComponent>(target).hp < hp) == accepted);
    CHECK(world.ecs().get<AngerComponent>(target).value == (suppressed && dodge ? "1"_fx : Fixed{}));
    CHECK((buff_test::findBuff(world, target, tailId) != nullptr) == tailAdmitted);
    CHECK(skill::rules::isDodging(world, target) == (dodge && !accepted));
    CHECK(world.ecs().get<HitTrackerComponent>(effect).hitCount == 1);
    checkRng(world, expected);
    runPresentation(world);
    checkContactTips(world, target, suppressed && dodge ? "DODGE" : "");
}

TEST_CASE("S5b rules: dependent receiver and attacker hooks observe installed then cleared hit identity")
{
    bool lethal = false;
    SUBCASE("living receiver clears only after its AfterToBeHit") {}
    SUBCASE("lethal receiver retains the frozen hit identity") { lethal = true; }
    ContactFixture f;
    auto& world = f.world();
    const Entity attacker = f.actor(EntityCamp::Our);
    const Entity target = f.actor(EntityCamp::Enemy);
    if (lethal)
        world.ecs().get<HealthComponent>(target).hp = "1"_fx;
    buff_test::BuffDefGuard defs;
    auto marker = buff_test::makeBuff(buff_test::nextBuffId());
    marker.admission.addType = 1;
    const int32_t before = defs.add(marker);
    marker.id = buff_test::nextBuffId();
    marker.admission.ruleId = marker.id;
    const int32_t attack = defs.add(marker);
    marker.id = buff_test::nextBuffId();
    marker.admission.ruleId = marker.id;
    const int32_t after = defs.add(marker);
    marker.id = buff_test::nextBuffId();
    marker.admission.ruleId = marker.id;
    marker.onEnter = {buff_test::resourceOp(ResourceId::Anger, buff_test::constVal("10"_fx))};
    auto stale = buff_test::resourceOp(ResourceId::Anger, buff_test::constVal("1"_fx));
    stale.when = eventPredicate(EventCheck::DarkHit);
    marker.onEnter.push_back(stale);
    const int32_t ended = defs.add(marker);
    install(world, target, defs, hook(TriggerPoint::BeforeToBeHit, {apply(before, ApplyTo::Self)},
                                    {eventPredicate(EventCheck::DarkHit)}));
    install(world, attacker, defs, hook(TriggerPoint::BeforeHit, {apply(attack, ApplyTo::EventTarget)},
                                      {hasBuff(before, Subject::EventTarget)}));
    install(world, target, defs, hook(TriggerPoint::AfterToBeHit, {apply(after, ApplyTo::Self)},
                                    {hasBuff(attack), eventPredicate(EventCheck::DarkHit)}));
    install(world, attacker, defs, hook(TriggerPoint::AfterHit, {apply(ended, ApplyTo::EventTarget)},
                                      {hasBuff(lethal ? attack : after, Subject::EventTarget)}));
    const Entity effect = f.carrier(attacker);
    auto expected = world.ecs().singleton<RngState>().random;
    draws(expected, 2 + (lethal ? 3 : 4));
    contact(world, effect, target);
    runCombat(world);
    const std::vector<int32_t> all{before, attack, after, ended};
    CHECK(addedInOrder(world, all) == (lethal ? std::vector<int32_t>{before, attack, ended} : all));
    CHECK(world.ecs().get<AngerComponent>(target).value == (lethal ? "11"_fx : "10"_fx));
    CHECK(world.ecs().get<HitStateComponent>(target).beHitEffectId == (lethal ? f.effect().id : 0));
    CHECK_FALSE(world.ecs().get<AbilityListComponent>(attacker).hitCritical);
    checkRng(world, expected);
}

TEST_CASE("S5b rules: early rejects preserve prior dark identity while late and special contacts leave light stale")
{
    int boundary = 0;
    SUBCASE("early dead preserves dark") {}
    SUBCASE("early GetUp preserves dark") { boundary = 1; }
    SUBCASE("inactive receiver rejects before quota and preserves dark") { boundary = 2; }
    SUBCASE("late Death installs light") { boundary = 3; }
    SUBCASE("late GetUp under mustHit installs light") { boundary = 4; }
    SUBCASE("late Wake installs light") { boundary = 5; }
    SUBCASE("hitType minus one accepts before late Wake and spawns hit effects") { boundary = 6; }
    SUBCASE("immortal Machine installs light but spawns no hit effect") { boundary = 7; }
    ContactFixture f;
    auto& world = f.world();
    const Entity attacker = f.actor(EntityCamp::Our);
    const Entity target = f.actor(EntityCamp::Enemy);
    buff_test::BuffDefGuard defs;
    f.hit().hitCondition = 0;
    world.ecs().get<RoleStateComponent>(target).state = RoleStateId::HitFloor;
    const Entity prior = f.carrier(attacker);
    contact(world, prior, target);
    runCombat(world);
    CHECK(world.ecs().get<HitStateComponent>(target).beHitEffectId == f.effect().id);
    test::ScopedConfigOverride light(conf::Config::instance().get<EffectDef>(15001));
    const int32_t lightId = light.value().id;
    light.value() = f.effect();
    light.value().id = lightId;
    light.value().effectType = 1;
    light.value().hitEffectIds = {503800};
    f.hit().hitCondition = -1;
    f.hit().hitMust = boundary == 1 ? 0 : 1;
    world.ecs().get<RoleStateComponent>(target).state = RoleStateId::Idle;
    if (boundary == 0) world.ecs().get<HealthComponent>(target).dead = true;
    if (boundary == 1 || boundary == 4) world.ecs().get<RoleStateComponent>(target).state = RoleStateId::GetUp;
    if (boundary == 3) world.ecs().get<RoleStateComponent>(target).state = RoleStateId::Death;
    if (boundary == 5 || boundary == 6) world.ecs().get<RoleStateComponent>(target).state = RoleStateId::Wake;
    if (boundary == 6) f.hit().hitType = -1;
    if (boundary == 7)
    {
        world.ecs().get<IdentityComponent>(target).roleType = EntityRoleType::kMachine;
        world.ecs().get<HealthComponent>(target).machineHitsRemaining = -1;
    }
    install(world, target, defs, hook(TriggerPoint::BeforeToBeHit,
        {buff_test::resourceOp(ResourceId::Anger, buff_test::constVal("1"_fx))},
        {eventPredicate(EventCheck::LightHit)}));
    if (boundary == 2) world.ecs().add(target, InactiveComponent{});
    const Entity effect = f.carrier(attacker, lightId);
    arrangePropertyDraw(world, false);
    auto expected = world.ecs().singleton<RngState>().random;
    draws(expected, boundary == 1 ? 1 : 0);
    contact(world, effect, target);
    runCombat(world);
    CHECK(world.ecs().get<HitStateComponent>(target).beHitEffectId == (boundary < 3 ? f.effect().id : lightId));
    CHECK(world.ecs().get<AngerComponent>(target).value == (boundary < 3 ? Fixed{} : "1"_fx));
    CHECK(world.ecs().get<HitTrackerComponent>(effect).hitCount == (boundary == 0 || boundary == 2 ? 0 : 1));
    CHECK(world.ecs().singleton<EventQueue<HitEvent>>().empty());
    CHECK(world.ecs().singleton<EventQueue<SpawnRequest>>().items.size() == (boundary == 6 ? 1u : 0u));
    checkRng(world, expected);
    // Watch 消费真实接触留下的状态，不能用事件 effectId 替代持有者事实。
    if (boundary != 2)
    {
        auto child = buff_test::makeBuff(buff_test::nextBuffId());
        child.admission.addType = 1;
        child.admission.target = 1;
        const int32_t childId = defs.add(std::move(child));
        auto watch = buff_test::makeBuff(buff_test::nextBuffId());
        watch.admission.addType = 1;
        watch.lifecycle.times = -1;
        BuffOp op;
        op.kind = BuffOpKind::Watch;
        op.watch = WatchMode::Latched;
        op.predicates = {eventPredicate(boundary < 3 ? EventCheck::DarkHit : EventCheck::LightHit)};
        op.ids = {childId};
        watch.watch = {op};
        install(world, target, defs, std::move(watch));
        buff::rules::tick(world);
        CHECK(buff_test::findBuff(world, target, childId) != nullptr);
    }
}

TEST_CASE("S5b rules: hostile debuff tail admits and refreshes independently of rejected damage")
{
    int reason = 0;
    SUBCASE("property MISS still admits") {}
    SUBCASE("active interval still admits") { reason = 1; }
    SUBCASE("quota exhausted still admits") { reason = 2; }
    SUBCASE("deduplicated target still admits") { reason = 3; }
    SUBCASE("beHit disabled still admits") { reason = 4; }
    SUBCASE("late Wake still admits") { reason = 5; }
    SUBCASE("canonical dead target permits an addType one probe") { reason = 6; }
    SUBCASE("absent hit keeps the configured contact buff route") { reason = 7; }
    SUBCASE("inactive receiver rejects the entire route") { reason = 8; }
    SUBCASE("inactive effect rejects the entire route") { reason = 9; }
    SUBCASE("real immunity rejects the tail admission") { reason = 10; }
    SUBCASE("real add cooldown blocks the second attempt") { reason = 11; }
    ContactFixture f;
    auto& world = f.world();
    const Entity attacker = f.actor(EntityCamp::Our);
    const Entity target = f.actor(EntityCamp::Enemy);
    buff_test::BuffDefGuard defs;
    if (reason == 10)
    {
        auto immunity = buff_test::makeBuff(buff_test::nextBuffId());
        BuffOp op;
        op.kind = BuffOpKind::Immune;
        op.immune = ImmuneSel::Rules;
        op.ids = {conf::Config::instance().get<BuffDef>(25031).admission.ruleId};
        immunity.persistent = {op};
        install(world, target, defs, std::move(immunity));
    }
    test::ScopedConfigOverride debuff(conf::Config::instance().get<BuffDef>(25031));
    REQUIRE(debuff.value().admission.resetType == 2);
    const int32_t id = debuff.value().id;
    const auto admission = debuff.value().admission;
    debuff.value() = buff_test::makeBuff(id);
    debuff.value().admission.ruleId = admission.ruleId;
    debuff.value().admission.resetType = admission.resetType;
    debuff.value().admission.addType = 1;
    debuff.value().admission.cd = reason == 11 ? "100"_fx : Fixed{};
    debuff.value().lifecycle.times = 7;
    debuff.value().lifecycle.intervalSec = "10"_fx;
    debuff.value().onEnter = {buff_test::resourceOp(ResourceId::Mp, buff_test::constVal("-3"_fx))};
    f.effect().debuffId = {id};
    const Entity effect = f.carrier(attacker);
    if (reason == 0)
    {
        f.hit().hitMust = 0;
        world.ecs().get<StatsComponent>(target).base[static_cast<size_t>(StatId::Dodge)] = "1000"_fx;
    }
    if (reason == 1) world.ecs().get<HitTrackerComponent>(effect).hitInterval = "1000"_fx;
    if (reason == 2) { f.hit().hitCounts = 1; world.ecs().get<HitTrackerComponent>(effect).hitCount = 1; }
    if (reason == 3) world.ecs().get<HitTrackerComponent>(effect).hitTargets = {target};
    if (reason == 4 || reason == 10 || reason == 11) world.ecs().get<HealthComponent>(target).beHitEnabled = false;
    if (reason == 5) world.ecs().get<RoleStateComponent>(target).state = RoleStateId::Wake;
    if (reason == 6) world.ecs().get<HealthComponent>(target).dead = true;
    if (reason == 7) f.effect().hitId = -1;
    if (reason == 8) world.ecs().add(target, InactiveComponent{});
    if (reason == 9) world.ecs().add(effect, InactiveComponent{});
    arrangePropertyDraw(world, reason == 0);
    auto expected = world.ecs().singleton<RngState>().random;
    const bool admitted = reason != 8 && reason != 9 && reason != 10;
    draws(expected, (reason == 0 ? 1 : 0) + (admitted ? 1 : 0));
    const Fixed hp = world.ecs().get<HealthComponent>(target).hp;
    const Fixed mp = world.ecs().get<HealthComponent>(target).mp;
    contact(world, effect, target);
    runCombat(world);
    CHECK(world.ecs().get<HealthComponent>(target).hp == hp);
    CHECK(world.ecs().get<HealthComponent>(target).mp == mp - (admitted ? "3"_fx : Fixed{}));
    CHECK((buff_test::findBuff(world, target, id) != nullptr) == admitted);
    checkRng(world, expected);
    if (admitted && buff_test::findBuff(world, target, id))
    {
        const auto first = *buff_test::findBuff(world, target, id);
        CHECK(first.applicator == attacker);
        CHECK(first.frontSkillId == world.ecs().get<EffectInfoComponent>(effect).baseSkillId);
        CHECK(first.boundSkill == -1);
        buff_test::findBuff(world, target, id)->times = 3;
        buff_test::findBuff(world, target, id)->interval = "5"_fx;
        // 让重复接触明确停在同一伤害拒绝边界，准入自己决定刷新或冷却。
        world.ecs().get<HealthComponent>(target).beHitEnabled = false;
        auto refreshed = world.ecs().singleton<RngState>().random;
        draws(refreshed, reason == 11 ? 0 : 1);
        contact(world, effect, target);
        runCombat(world);
        const auto again = *buff_test::findBuff(world, target, id);
        CHECK(again.serial == first.serial);
        CHECK(again.times == (reason == 11 ? 3 : 0));
        CHECK(again.interval == "5"_fx);
        CHECK(world.ecs().get<HealthComponent>(target).mp == mp - "3"_fx);
        checkRng(world, refreshed);
    }
}

TEST_CASE("S5b rules: Machine contacts decrement finite counts and continue ordinary damage and kill facts")
{
    int32_t count = 2;
    bool machine = true;
    bool minusOne = false;
    SUBCASE("two positive counts bypass floor condition and retain terminal credit") {}
    SUBCASE("immortal Machine stops before damage") { count = -1; }
    SUBCASE("ordinary receiver still applies the floor condition") { machine = false; }
    SUBCASE("hitType minus one accepts before Machine without consuming its count") { minusOne = true; }
    ContactFixture f;
    auto& world = f.world();
    const Entity attacker = f.actor(EntityCamp::Our);
    f.role().roleType = static_cast<int32_t>(machine ? EntityRoleType::kMachine : EntityRoleType::kMonster);
    f.role().hitCount = count;
    const Entity target = f.actor(EntityCamp::Enemy);
    world.ecs().get<StatsComponent>(attacker).base[static_cast<size_t>(StatId::Crit)] = "1000"_fx;
    world.ecs().get<StatsComponent>(target).base[static_cast<size_t>(StatId::CritResist)] = {};
    REQUIRE(world.ecs().get<HealthComponent>(target).machineHitsRemaining == (machine ? count : 0));
    f.hit().hitCondition = 2;
    f.hit().hitType = minusOne ? -1 : 0;
    world.ecs().get<RoleStateComponent>(target).state = RoleStateId::HitFloor;
    world.ecs().get<TransformComponent>(target).position.y = {};
    buff_test::BuffDefGuard defs;
    install(world, target, defs, hook(TriggerPoint::BeforeToBeHit,
        {buff_test::resourceOp(ResourceId::Anger, buff_test::constVal("1"_fx))},
        {eventPredicate(EventCheck::DarkHit)}));
    install(world, target, defs, hook(TriggerPoint::AfterToBeHit,
        {buff_test::resourceOp(ResourceId::Anger, buff_test::constVal("2"_fx))}));
    auto heal = buff_test::makeBuff(buff_test::nextBuffId());
    heal.admission.addType = 1;
    heal.admission.subType = -1;
    heal.onEnter = {buff_test::resourceOp(ResourceId::Hp, buff_test::constVal("1"_fx))};
    const int32_t healId = defs.add(std::move(heal));
    install(world, attacker, defs, hook(TriggerPoint::AfterHit, {apply(healId, ApplyTo::EventTarget)}));
    auto criticalPulse = buff_test::resourceOp(ResourceId::Anger, buff_test::constVal("1"_fx));
    criticalPulse.when = eventPredicate(EventCheck::Crit);
    install(world, attacker, defs, hook(TriggerPoint::AfterHit, {criticalPulse}));
    const bool accepted = machine && count > 0 && !minusOne;
    const Fixed initialHp = world.ecs().get<HealthComponent>(target).hp;
    for (int index = 0; index < (accepted ? 2 : 1); ++index)
    {
        const Entity effect = f.carrier(attacker);
        const Fixed hp = world.ecs().get<HealthComponent>(target).hp;
        auto expected = world.ecs().singleton<RngState>().random;
        draws(expected, accepted ? 3 : 0);
        contact(world, effect, target);
        world.ecs().singleton<EventQueue<HitEvent>>().clear();
        runCombat(world);
        const auto& health = world.ecs().get<HealthComponent>(target);
        CHECK(health.machineHitsRemaining == (machine ? (accepted ? 1 - index : count) : 0));
        CHECK(health.dead == (accepted && index == 1));
        CHECK(world.ecs().get<HitTrackerComponent>(effect).hitCount == 1);
        const auto& hits = world.ecs().singleton<EventQueue<HitEvent>>().items;
        CHECK(hits.size() == (accepted ? 1u : 0u));
        if (accepted && !hits.empty())
        {
            CHECK(hits.front().damage > "1"_fx);
            CHECK(hits.front().critical);
            CHECK(health.hp == hp - hits.front().damage + "1"_fx);
            CHECK(hits.front().killed == (index == 1));
            CHECK(health.hp > Fixed{});
        }
        CHECK(world.ecs().get<AngerComponent>(target).value ==
              (accepted ? Fixed::fromInt(index == 0 ? 3 : 4) : "1"_fx));
        checkRng(world, expected);
    }
    const auto& requests = world.ecs().singleton<EventQueue<DeathRequest>>().items;
    CHECK(requests.size() == (accepted ? 1u : 0u));
    if (accepted && !requests.empty())
    {
        CHECK(requests.front().killer == attacker);
        CHECK(requests.front().entity == target);
        CHECK(world.ecs().get<EffectInfoComponent>(requests.front().effect).owner == attacker);
    }
    CHECK(world.ecs().get<ComboMeterComponent>(attacker).count == (accepted ? 2 : 0));
    CHECK(world.ecs().get<AngerComponent>(attacker).value == (accepted ? "2"_fx : Fixed{}));
    CHECK_FALSE(world.ecs().get<AbilityListComponent>(attacker).hitCritical);
    CHECK(world.ecs().get<ComboMeterComponent>(attacker).killedTargets ==
          (accepted ? std::vector<Entity>{target} : std::vector<Entity>{}));
    if (!accepted)
        CHECK(world.ecs().get<HealthComponent>(target).hp == initialHp);
}

TEST_CASE("S5b rules: stale identity count one and HP baseline continue across clone and snapshot")
{
    ContactFixture f;
    auto& world = f.world();
    const Entity attacker = f.actor(EntityCamp::Our);
    f.role().roleType = static_cast<int32_t>(EntityRoleType::kMachine);
    f.role().hitCount = 2;
    const Entity target = f.actor(EntityCamp::Enemy);
    Entity effect = f.carrier(attacker);
    contact(world, effect, target);
    runCombat(world);
    CHECK(world.ecs().get<HealthComponent>(target).machineHitsRemaining == 1);
    f.hit().hitType = -1;
    effect = f.carrier(attacker);
    contact(world, effect, target);
    runCombat(world);
    CHECK(world.ecs().get<HitStateComponent>(target).beHitEffectId == f.effect().id);
    const Fixed previous = world.ecs().get<HealthComponent>(target).hp;
    health::rules::applyDelta(world, target, "-3"_fx, HpCause::Cost, attacker);
    CHECK(world.ecs().get<HealthComponent>(target).prevHp == previous);
    f.hit().hitType = 0;
    effect = f.carrier(attacker);
    contact(world, effect, target);
    World cloned = world.clone();
    ByteBuffer bytes;
    world.serialize(bytes);
    bytes.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(bytes));
    for (World* branch : {&world, &cloned, &restored})
    {
        auto expected = branch->ecs().singleton<RngState>().random;
        draws(expected, 2);
        runCombat(*branch);
        CHECK(branch->ecs().get<HealthComponent>(target).machineHitsRemaining == 0);
        CHECK(branch->ecs().get<HealthComponent>(target).dead);
        CHECK(branch->ecs().get<HitStateComponent>(target).beHitEffectId == f.effect().id);
        const auto& hits = branch->ecs().singleton<EventQueue<HitEvent>>().items;
        REQUIRE_FALSE(hits.empty());
        CHECK(hits.back().killed);
        checkRng(*branch, expected);
    }
    for (int frame = 0; frame < 6; ++frame)
    {
        for (const World* branch : {&cloned, &restored})
        {
            ByteBuffer actual, expected;
            branch->serialize(actual);
            world.serialize(expected);
            CHECK(std::vector<uint8_t>(actual.data(), actual.data() + actual.len()) ==
                  std::vector<uint8_t>(expected.data(), expected.data() + expected.len()));
            CHECK(branch->hash() == world.hash());
            CHECK(hashCanonical(branch->ecs().singleton<RngState>()) == hashCanonical(world.ecs().singleton<RngState>()));
            CHECK(branch->traceLines() == world.traceLines());
        }
        const FrameInput input{world.frame() + 1, {}, {}, {}};
        world.tick(input);
        cloned.tick(input);
        restored.tick(input);
    }
}
