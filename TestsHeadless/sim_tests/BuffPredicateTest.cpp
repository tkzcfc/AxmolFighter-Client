#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/conf/battle/SkillDef.h"
#include "mugen/sim/role/RoleFsmRules.h"
#include "mugen/sim/skill/SkillRules.h"

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 用 Enter 上带前置谓词的 Resource 探测谓词是否为真。
bool firesWhen(Harness& h, Predicate pred)
{
    const Fixed before = h.world.ecs().get<HealthComponent>(h.self).hp;
    BuffDef def        = makeBuff(nextBuffId());
    BuffOp op          = resourceOp(ResourceId::Hp, constVal(Fixed::fromInt(-1)));
    op.when          = pred;
    def.onEnter.push_back(op);
    h.admit(h.add(def));
    return h.world.ecs().get<HealthComponent>(h.self).hp < before;
}

void addMarker(Harness& h, int32_t& id, int32_t ruleId, int32_t buffType)
{
    BuffDef mark                 = makeBuff(nextBuffId());
    mark.admission.ruleId    = ruleId;
    mark.admission.buffType  = buffType;
    id                           = h.add(mark);
    h.admit(id);
}

// 只通过准入和接受事件评价谓词；使用怒气探针避免改变 HP 消费输入。
bool firesOnEvent(Harness& h, const Predicate& pred, const BuffContext& admission = {}, const BuffContext& event = {})
{
    auto def = makeBuff(nextBuffId());
    def.admission.target = 1;
    def.lifecycle.executeType = 3;
    def.activation.beginOn = TriggerPoint::AfterHit;
    auto op = resourceOp(ResourceId::Anger, constVal("1"_fx));
    op.when = pred;
    def.onBegin.push_back(op);
    const int32_t id = h.add(def);
    const Fixed before = h.world.ecs().get<AngerComponent>(h.self).value;
    h.admit(id, admission);
    h.fire(TriggerPoint::AfterHit, event);
    const bool fired = h.world.ecs().get<AngerComponent>(h.self).value == before + "1"_fx;
    h.remove(id);
    return fired;
}

// 返回真实配置标识的值，不把表引用带过插入或覆盖。
int32_t effectWithType(int32_t type)
{
    const auto& rows = conf::Config::instance().table<EffectDef>();
    const auto found = std::find_if(rows.begin(), rows.end(), [type](const auto& row) { return row.effectType == type; });
    REQUIRE(found != rows.end());
    return found->id;
}

// 合成技能簿用于消费侧的首个配置标识别名，不模拟私有解析算法。
SkillRuntime slotRuntime(int32_t id, int32_t slot, int32_t link, int32_t step = 1, int32_t mode = 1)
{
    SkillRuntime value;
    value.configId = id;
    value.slot = slot;
    value.link = link;
    value.step = step;
    value.mode = mode;
    return value;
}
}  // namespace

TEST_CASE("buff predicate None is true")
{
    Harness h;
    Predicate pred;
    CHECK(firesWhen(h, pred));
}

TEST_CASE("buff predicate HasRule")
{
    Harness h;
    int32_t marker = 0;
    addMarker(h, marker, 88001, 1);
    Predicate pred;
    pred.kind = PredKind::HasRule;
    pred.id   = 88001;
    CHECK(firesWhen(h, pred));
    Predicate miss;
    miss.kind = PredKind::HasRule;
    miss.id   = 88002;
    CHECK_FALSE(firesWhen(h, miss));
    Predicate all;
    all.kind  = PredKind::HasRule;
    all.allOf = true;
    all.ids   = {88001, 88002};
    CHECK_FALSE(firesWhen(h, all));
    int32_t extra = 0;
    addMarker(h, extra, 88002, 1);
    CHECK(firesWhen(h, all));
}

TEST_CASE("buff predicate HasBuff")
{
    Harness h;
    int32_t marker = 0;
    addMarker(h, marker, 88100, 1);
    Predicate pred;
    pred.kind = PredKind::HasBuff;
    pred.id   = marker;
    CHECK(firesWhen(h, pred));
    Predicate miss;
    miss.kind      = PredKind::HasBuff;
    miss.id        = marker;
    miss.minStacks = 2;
    CHECK_FALSE(firesWhen(h, miss));
}

TEST_CASE("buff predicate HasBuffType")
{
    Harness h;
    int32_t marker = 0;
    addMarker(h, marker, 88200, 9);
    Predicate pred;
    pred.kind = PredKind::HasBuffType;
    pred.id   = 9;
    CHECK(firesWhen(h, pred));
    Predicate miss;
    miss.kind = PredKind::HasBuffType;
    miss.id   = 8;
    CHECK_FALSE(firesWhen(h, miss));
}

TEST_CASE("buff predicate HasFlag")
{
    Harness h;
    h.world.ecs().get<StatusFlagsComponent>(h.self).addFlag(BuffFlag::SuperArmor);
    Predicate pred;
    pred.kind = PredKind::HasFlag;
    pred.id   = static_cast<int32_t>(BuffFlag::SuperArmor);
    CHECK(firesWhen(h, pred));
    Predicate crazy;
    crazy.kind = PredKind::HasFlag;
    crazy.id   = static_cast<int32_t>(BuffFlag::Crazy);
    CHECK_FALSE(firesWhen(h, crazy));
    h.world.ecs().get<SkillCastComponent>(h.self).crazy = true;
    CHECK(firesWhen(h, crazy));
    Predicate notCrazy;
    notCrazy.kind = PredKind::HasFlag;
    notCrazy.id   = static_cast<int32_t>(BuffFlag::NotCrazy);
    CHECK_FALSE(firesWhen(h, notCrazy));
}

TEST_CASE("buff predicate Motion")
{
    Harness h;
    auto setScale = [&](Fixed delta) {
        h.world.ecs().get<StatsComponent>(h.self).mods.clear();
        h.world.ecs().get<StatsComponent>(h.self).mods.push_back({200, delta, 0});
    };
    Predicate up;
    up.kind    = PredKind::Motion;
    up.subKind = static_cast<int32_t>(MotionCheck::SpeedUp);
    setScale("0.5"_fx);
    CHECK(firesWhen(h, up));
    Predicate down;
    down.kind    = PredKind::Motion;
    down.subKind = static_cast<int32_t>(MotionCheck::SpeedDown);
    setScale("-0.5"_fx);
    CHECK(firesWhen(h, down));
    Predicate air;
    air.kind    = PredKind::Motion;
    air.subKind = static_cast<int32_t>(MotionCheck::Air);
    CHECK_FALSE(firesWhen(h, air));
    h.world.ecs().get<TransformComponent>(h.self).position.y = Fixed::fromInt(10);
    role::rules::transition(h.world, h.self, h.world.ecs().get<RoleStateComponent>(h.self), RoleStateId::HitUp);
    CHECK(firesWhen(h, air));
    Predicate grounded;
    grounded.kind    = PredKind::Motion;
    grounded.subKind = static_cast<int32_t>(MotionCheck::NotAir);
    CHECK_FALSE(firesWhen(h, grounded));
    h.world.ecs().get<TransformComponent>(h.self).position.y = {};
    role::rules::transition(h.world, h.self, h.world.ecs().get<RoleStateComponent>(h.self), RoleStateId::Idle);
    CHECK(firesWhen(h, grounded));
}

TEST_CASE("buff predicate Ratio")
{
    Harness h;
    h.world.ecs().get<HealthComponent>(h.self).hp = Fixed::fromInt(3000);
    Predicate pred;
    pred.kind          = PredKind::Ratio;
    pred.subKind       = static_cast<int32_t>(RatioRes::Hp);
    pred.hasMin        = true;
    pred.hasMax        = true;
    pred.minInclusive  = true;
    pred.maxInclusive  = true;
    pred.min           = "0.2"_fx;
    pred.max           = "0.4"_fx;
    CHECK(firesWhen(h, pred));
    pred.min = "0.5"_fx;
    pred.max = "0.6"_fx;
    CHECK_FALSE(firesWhen(h, pred));
}

TEST_CASE("buff predicate Delta")
{
    Harness h;
    h.world.ecs().get<HealthComponent>(h.self).hp = Fixed::fromInt(4000);
    h.world.ecs().get<HealthComponent>(h.self).prevHp = Fixed::fromInt(8000);
    h.world.ecs().get<HealthComponent>(h.self).ep = Fixed::fromInt(100);
    h.world.ecs().get<HealthComponent>(h.self).prevEp = Fixed::fromInt(400);
    Predicate lost;
    lost.kind    = PredKind::Delta;
    lost.subKind = static_cast<int32_t>(DeltaCheck::LostHp);
    CHECK(firesWhen(h, lost));
    Predicate recovered;
    recovered.kind    = PredKind::Delta;
    recovered.subKind = static_cast<int32_t>(DeltaCheck::RecoveredHp);
    CHECK_FALSE(firesWhen(h, recovered));
    h.world.ecs().get<HealthComponent>(h.self).hp = Fixed::fromInt(9000);
    h.world.ecs().get<HealthComponent>(h.self).prevHp = Fixed::fromInt(4000);
    CHECK(firesWhen(h, recovered));
    Predicate lostEp;
    lostEp.kind    = PredKind::Delta;
    lostEp.subKind = static_cast<int32_t>(DeltaCheck::LostEp);
    CHECK(firesWhen(h, lostEp));
    h.world.ecs().get<HealthComponent>(h.self).ep = Fixed::fromInt(500);
    h.world.ecs().get<HealthComponent>(h.self).prevEp = Fixed::fromInt(100);
    Predicate recEp;
    recEp.kind    = PredKind::Delta;
    recEp.subKind = static_cast<int32_t>(DeltaCheck::RecoveredEp);
    CHECK(firesWhen(h, recEp));
    h.world.ecs().get<HealthComponent>(h.self).hp = Fixed::fromInt(5000);
    h.world.ecs().get<HealthComponent>(h.self).prevHp = Fixed::fromInt(10000);
    Predicate pct;
    pct.kind    = PredKind::Delta;
    pct.subKind = static_cast<int32_t>(DeltaCheck::HpChangePercent);
    pct.hasMin  = true;
    pct.min     = "-0.6"_fx;
    CHECK(firesWhen(h, pct));
}

TEST_CASE("buff predicate RoleType")
{
    Harness h;
    auto& identity = h.world.ecs().get<IdentityComponent>(h.self);
    Predicate boss;
    boss.kind    = PredKind::RoleType;
    boss.subKind = static_cast<int32_t>(RoleCheck::IsBoss);
    Predicate eq;
    eq.kind    = PredKind::RoleType;
    eq.subKind = static_cast<int32_t>(RoleCheck::TypeEq);
    eq.id      = 4;
    identity.roleType = EntityRoleType::kHero;
    CHECK_FALSE(firesWhen(h, boss));
    CHECK_FALSE(firesWhen(h, eq));
    identity.roleType = EntityRoleType::kBoss;
    CHECK(firesWhen(h, boss));
    CHECK(firesWhen(h, eq));
}

TEST_CASE("buff predicate RoleType NotBoss matches only monster and elite")
{
    Harness h;
    auto& identity = h.world.ecs().get<IdentityComponent>(h.self);
    Predicate notBoss;
    notBoss.kind    = PredKind::RoleType;
    notBoss.subKind = static_cast<int32_t>(RoleCheck::NotBoss);
    for (int32_t code = 1; code < static_cast<int32_t>(EntityRoleType::kMax); ++code)
    {
        const auto type = static_cast<EntityRoleType>(code);
        identity.roleType = type;
        const bool expected = type == EntityRoleType::kMonster || type == EntityRoleType::kElite;
        INFO("roleType " << code);
        CHECK(firesWhen(h, notBoss) == expected);
    }
}

TEST_CASE("buff predicate RoleType Sign matches any shared role tag")
{
    Harness h;
    auto& identity = h.world.ecs().get<IdentityComponent>(h.self);
    Predicate sign;
    sign.kind     = PredKind::RoleType;
    sign.subKind  = static_cast<int32_t>(RoleCheck::Sign);
    sign.roleTags = RoleTag::Human | RoleTag::Small;
    identity.roleTags = kNoRoleTag;
    CHECK_FALSE(firesWhen(h, sign));
    identity.roleTags = RoleTag::Mechanical | RoleTag::Medium;
    CHECK_FALSE(firesWhen(h, sign));
    identity.roleTags = RoleTag::Mechanical | RoleTag::Small;
    CHECK(firesWhen(h, sign));
    identity.roleTags = RoleTag::Human;
    CHECK(firesWhen(h, sign));
    // 标记与角色类型无关：首领也只按标记判定。
    identity.roleType = EntityRoleType::kBoss;
    identity.roleTags = kNoRoleTag;
    CHECK_FALSE(firesWhen(h, sign));
}

TEST_CASE("buff predicate Skill")
{
    Harness h;
    SkillRuntime a;
    a.slot      = 0;
    a.configId  = 920000;
    a.step      = 1;
    a.stepCount = 3;
    SkillRuntime f;
    f.slot     = 1;
    f.configId = 11;
    f.timing   = true;
    f.cd       = Fixed::fromInt(100);
    {
        auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        book.entries = {basicActionKey(conf::EnumBasicAction::Attack), basicActionKey(conf::EnumBasicAction::Dodge), basicActionKey(conf::EnumBasicAction::Sprint)};
        book.skills = {a, f};
    }
    h.world.ecs().get<SkillCastComponent>(h.self).skill = 0;
    h.world.ecs().get<ActionTimelineComponent>(h.self).clipId = 55;

    auto check = [&](SkillCheck kind, int32_t id = 0, std::vector<int32_t> ids = {}) {
        Predicate pred;
        pred.kind    = PredKind::Skill;
        pred.subKind = static_cast<int32_t>(kind);
        pred.id      = id;
        pred.ids     = std::move(ids);
        if (kind == SkillCheck::SlotList)
            pred.targets = {h.world.ecs().get<SkillBookComponent>(h.self).entries[0]};
        return firesWhen(h, pred);
    };

    CHECK_FALSE(check(SkillCheck::CommandAngle));
    CHECK_FALSE(check(SkillCheck::OpeningStep));
    CHECK_FALSE(check(SkillCheck::ChainFirst));
    CHECK_FALSE(check(SkillCheck::ChainLast));
    CHECK_FALSE(check(SkillCheck::ChainNotLast));
    CHECK_FALSE(check(SkillCheck::DifferentSlot));
    CHECK(check(SkillCheck::SlotList));
    CHECK(check(SkillCheck::SkillId, 920000));
    CHECK(check(SkillCheck::ActionId, 55));
    CHECK_FALSE(check(SkillCheck::OnCooldown, 11));
    h.world.ecs().get<SkillBookComponent>(h.self).skills[0].finally = true;
    CHECK_FALSE(check(SkillCheck::ChainLast));
}

TEST_CASE("buff predicate Artifact: Active Id/Index compare event identity, NoopArtifact stays false")
{
    Harness h;
    auto probe = [&](ArtifactCheck check, OpEffect effect, std::vector<int32_t> ids,
                     const BuffContext& ctx = {}) {
        Predicate pred;
        pred.kind    = PredKind::Artifact;
        pred.subKind = static_cast<int32_t>(check);
        pred.ids     = std::move(ids);
        pred.effect  = effect;
        // 神器施放以 BeforeArtifactSkill 脉冲触发；谓词读事件写入的实例上下文。
        auto def = makeBuff(nextBuffId());
        def.lifecycle.executeType = 3;
        def.activation.beginOn    = TriggerPoint::BeforeArtifactSkill;
        auto op = resourceOp(ResourceId::Anger, constVal("1"_fx));
        op.when = pred;
        def.onBegin.push_back(op);
        const int32_t id = h.add(def);
        const Fixed before = h.world.ecs().get<AngerComponent>(h.self).value;
        h.admit(id);
        h.fire(TriggerPoint::BeforeArtifactSkill, ctx);
        const bool fired = h.world.ecs().get<AngerComponent>(h.self).value == before + "1"_fx;
        h.remove(id);
        return fired;
    };

    BuffContext cast;
    cast.artifactId    = 30010;
    cast.artifactIndex = 1;
    CHECK(probe(ArtifactCheck::Id, OpEffect::Active, {30010}, cast));
    CHECK(probe(ArtifactCheck::Index, OpEffect::Active, {1}, cast));
    // 多参数命中其一即可；0 参数永不匹配正标识/正槽位。
    CHECK(probe(ArtifactCheck::Id, OpEffect::Active, {1, 30010}, cast));
    CHECK_FALSE(probe(ArtifactCheck::Id, OpEffect::Active, {0}, cast));
    CHECK_FALSE(probe(ArtifactCheck::Index, OpEffect::Active, {0}, cast));
    CHECK_FALSE(probe(ArtifactCheck::Id, OpEffect::Active, {30011}, cast));
    CHECK_FALSE(probe(ArtifactCheck::Index, OpEffect::Active, {2}, cast));
    // 事件未携带神器上下文时两个子类都不命中。
    CHECK_FALSE(probe(ArtifactCheck::Id, OpEffect::Active, {30010}));
    CHECK_FALSE(probe(ArtifactCheck::Index, OpEffect::Active, {1}));
    // 空作用标记仍被效果门拦截。
    CHECK_FALSE(probe(ArtifactCheck::Id, OpEffect::NoopArtifact, {30010}, cast));
    CHECK_FALSE(probe(ArtifactCheck::Index, OpEffect::NoopArtifact, {1}, cast));
    // 未知子类为假。
    CHECK_FALSE(probe(ArtifactCheck::None, OpEffect::Active, {30010}, cast));
}

TEST_CASE("buff predicate Event")
{
    Harness h;
    auto fireBegin = [&](Predicate pred, BuffContext ctx) {
        const Fixed before = h.world.ecs().get<HealthComponent>(h.self).hp;
        BuffDef def        = makeBuff(nextBuffId());
        def.lifecycle.executeType = 3;
        def.activation.beginOn    = TriggerPoint::AfterHit;
        BuffOp op                     = resourceOp(ResourceId::Hp, constVal(Fixed::fromInt(-1)));
        op.when                     = pred;
        def.onBegin.push_back(op);
        h.admit(h.add(def));
        h.fire(TriggerPoint::AfterHit, ctx);
        return h.world.ecs().get<HealthComponent>(h.self).hp < before;
    };

    Predicate crit;
    crit.kind    = PredKind::Event;
    crit.subKind = static_cast<int32_t>(EventCheck::Crit);
    BuffContext ctx;
    ctx.critical = true;
    CHECK(fireBegin(crit, ctx));
    ctx.critical = false;
    CHECK_FALSE(fireBegin(crit, ctx));

    Predicate dead;
    dead.kind    = PredKind::Event;
    dead.subKind = static_cast<int32_t>(EventCheck::TargetDead);
    ctx.targetDead = true;
    CHECK(fireBegin(dead, ctx));

    Predicate tp;
    tp.kind    = PredKind::Event;
    tp.subKind = static_cast<int32_t>(EventCheck::UseTp);
    ctx          = {};
    ctx.tpSpent = Fixed::fromInt(10);
    CHECK(fireBegin(tp, ctx));

    Predicate dark;
    dark.kind    = PredKind::Event;
    dark.subKind = static_cast<int32_t>(EventCheck::DarkHit);
    ctx            = {};
    HitStateComponent hit;
    hit.beHitEffectId = effectWithType(2);
    h.world.ecs().add(h.self, hit);
    ctx.effectId = effectWithType(1);
    CHECK(fireBegin(dark, ctx));
}

TEST_CASE("buff skill context: slot comparisons use first config id typed key and next link rather than step or casting entry")
{
    int scenario = 0;
    SUBCASE("same typed key next link ignores mode and step") {}
    SUBCASE("same link next step is not next link") { scenario = 1; }
    SUBCASE("different runtime slots can have the same typed key") { scenario = 2; }
    SUBCASE("equal numeric keys in different entry kinds differ") { scenario = 3; }
    SUBCASE("duplicate current id resolves before the actual casting alias") { scenario = 4; }
    SUBCASE("duplicate front id resolves its first book occurrence") { scenario = 5; }
    SUBCASE("positive event missing from book has no casting fallback") { scenario = 6; }
    SUBCASE("positive front missing from book") { scenario = 7; }
    SUBCASE("nil admission front") { scenario = 8; }
    SUBCASE("nil event does not use an active cast for slot comparison") { scenario = 9; }
    SUBCASE("same positive id is not a different slot") { scenario = 10; }
    Harness h;
    const auto& rows = conf::Config::instance().table<SkillDef>();
    REQUIRE(rows.size() >= 4);
    const int32_t front = rows[0].id;
    const int32_t current = rows[1].id;
    const int32_t decoy = rows[2].id;
    const int32_t absent = rows[3].id;
    auto entries = std::vector<SkillEntryKey>{{SkillEntryKind::Hotbar, 1}, {SkillEntryKind::Hotbar, 2}};
    auto skills = std::vector<SkillRuntime>{slotRuntime(front, 0, 1), slotRuntime(current, 0, 2, 7, 2),
                                           slotRuntime(decoy, 1, 1)};
    bool same = true;
    bool different = false;
    BuffContext admission;
    admission.frontSkillId = front;
    BuffContext event;
    event.skillId = current;
    if (scenario == 1)
    {
        skills[1].link = 1;
        skills[1].step = 2;
        same = false;
    }
    if (scenario == 2 || scenario == 3)
    {
        skills[1].slot = 1;
        entries[1] = scenario == 2 ? entries[0] : SkillEntryKey{SkillEntryKind::Command, 1};
        same = scenario == 2;
        different = scenario == 3;
    }
    if (scenario == 4)
        skills[2] = slotRuntime(current, 1, 9);
    if (scenario == 5)
    {
        skills = {slotRuntime(front, 1, 1), slotRuntime(front, 0, 1), slotRuntime(current, 0, 2)};
        same = false;
        different = true;
    }
    if (scenario >= 6)
        same = false;
    if (scenario == 6) event.skillId = absent;
    if (scenario == 7) admission.frontSkillId = absent;
    if (scenario == 8) admission.frontSkillId = 0;
    if (scenario == 9) event.skillId = -1;
    if (scenario == 10) admission.frontSkillId = current;
    {
        auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        book.entries = entries;
        book.skills = skills;
    }
    h.world.ecs().get<SkillCastComponent>(h.self).skill = 2;
    Predicate pred;
    pred.kind = PredKind::Skill;
    pred.subKind = static_cast<int32_t>(SkillCheck::SameSlotNext);
    CHECK(firesOnEvent(h, pred, admission, event) == same);
    pred.subKind = static_cast<int32_t>(SkillCheck::DifferentSlot);
    CHECK(firesOnEvent(h, pred, admission, event) == different);
}

TEST_CASE("buff skill context: positive admission binding cannot supply an unset event for slot predicates")
{
    for (const int32_t boundSlot : {0, 1})
    {
        INFO("bound slot=" << boundSlot);
        Harness h;
        const auto& rows = conf::Config::instance().table<SkillDef>();
        REQUIRE(rows.size() >= 2);
        const int32_t front = rows[0].id;
        const int32_t bound = rows[1].id;
        // 合成技能簿只验证消费语义；同槽后继与异类槽分别作为绑定诱饵。
        {
            auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
            book.entries = {{SkillEntryKind::Hotbar, 1}, {SkillEntryKind::Command, 1}};
            book.skills = {slotRuntime(front, 0, 1), slotRuntime(bound, boundSlot, 2)};
        }
        auto same = resourceOp(ResourceId::Anger, constVal("1"_fx));
        same.when.kind = PredKind::Skill;
        same.when.subKind = static_cast<int32_t>(SkillCheck::SameSlotNext);
        auto different = resourceOp(ResourceId::Mp, constVal("-1"_fx));
        different.when.kind = PredKind::Skill;
        different.when.subKind = static_cast<int32_t>(SkillCheck::DifferentSlot);
        auto def = makeBuff(nextBuffId());
        def.admission.target = 1;
        def.admission.binding = 1;
        def.onEnter = {resourceOp(ResourceId::Ep, constVal("-1"_fx)), same, different};
        const int32_t id = h.add(def);
        const Fixed mpBefore = h.world.ecs().get<HealthComponent>(h.self).mp;
        const Fixed epBefore = h.world.ecs().get<HealthComponent>(h.self).ep;
        BuffContext admission;
        admission.frontSkillId = front;
        admission.boundSkill = bound;
        h.admit(id, admission);

        REQUIRE(findBuff(h.world, h.self, id) != nullptr);
        const BuffInstance admitted = *findBuff(h.world, h.self, id);
        CHECK(admitted.frontSkillId == front);
        CHECK(admitted.boundSkill == bound);
        CHECK(admitted.skillId == -1);
        CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == epBefore - "1"_fx);
        CHECK(h.world.ecs().get<AngerComponent>(h.self).value == Fixed{});
        CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == mpBefore);
    }
}

TEST_CASE("buff skill context: accepted event overrides retained binding after a public unbound merge")
{
    for (const bool merge : {false, true})
    {
        INFO("unbound merge=" << merge);
        Harness h;
        const auto& rows = conf::Config::instance().table<SkillDef>();
        REQUIRE(rows.size() >= 3);
        const int32_t front = rows[0].id;
        const int32_t bound = rows[1].id;
        const int32_t otherSlot = rows[2].id;
        // 每个分支都是新实例且只接受一次 Begin，不依赖重复 Begin 的后续语义。
        {
            auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
            book.entries = {{SkillEntryKind::Hotbar, 1}, {SkillEntryKind::Command, 1}};
            book.skills = {slotRuntime(front, 0, 1), slotRuntime(bound, 0, 2), slotRuntime(otherSlot, 1, 1)};
        }
        auto same = resourceOp(ResourceId::Anger, constVal("1"_fx));
        same.when.kind = PredKind::Skill;
        same.when.subKind = static_cast<int32_t>(SkillCheck::SameSlotNext);
        auto different = resourceOp(ResourceId::Mp, constVal("-1"_fx));
        different.when.kind = PredKind::Skill;
        different.when.subKind = static_cast<int32_t>(SkillCheck::DifferentSlot);
        auto def = makeBuff(nextBuffId());
        def.admission.target = 1;
        def.admission.binding = 1;
        def.admission.resetType = 4;
        def.admission.maxStacks = 2;
        def.lifecycle.executeType = 3;
        def.activation.beginOn = TriggerPoint::AfterHit;
        def.activation.latchOn = 0;
        def.onBegin = {resourceOp(ResourceId::Ep, constVal("-1"_fx)), same, different};
        const int32_t initialId = h.add(def);
        const Fixed mpBefore = h.world.ecs().get<HealthComponent>(h.self).mp;
        const Fixed epBefore = h.world.ecs().get<HealthComponent>(h.self).ep;
        BuffContext admission;
        admission.frontSkillId = front;
        admission.boundSkill = bound;
        h.admit(initialId, admission);
        REQUIRE(findBuff(h.world, h.self, initialId) != nullptr);
        const BuffInstance admitted = *findBuff(h.world, h.self, initialId);
        CHECK(admitted.frontSkillId == front);
        CHECK(admitted.boundSkill == bound);
        CHECK(admitted.skillId == -1);
        int32_t currentId = initialId;
        if (merge)
        {
            auto refresh = def;
            refresh.id = nextBuffId();
            refresh.admission.binding = 0;
            currentId = h.add(refresh);
            BuffContext incoming;
            incoming.frontSkillId = otherSlot;
            incoming.boundSkill = otherSlot;
            incoming.skillId = otherSlot;
            h.admit(currentId, incoming);
        }
        REQUIRE(h.world.ecs().get<BuffListComponent>(h.self).instances.size() == 1);
        REQUIRE(findBuff(h.world, h.self, currentId) != nullptr);
        const BuffInstance ready = *findBuff(h.world, h.self, currentId);
        CHECK(ready.serial == admitted.serial);
        CHECK(ready.initialId == initialId);
        CHECK(ready.id == currentId);
        CHECK(ready.stacks == (merge ? 2 : 1));
        CHECK(ready.frontSkillId == front);
        CHECK(ready.boundSkill == bound);
        CHECK(ready.skillId == -1);
        REQUIRE(h.world.ecs().get<HealthComponent>(h.self).ep == epBefore);
        REQUIRE(h.world.ecs().get<HealthComponent>(h.self).mp == mpBefore);
        REQUIRE(h.world.ecs().get<AngerComponent>(h.self).value == Fixed{});

        BuffContext event;
        event.target = h.other;
        event.skillId = merge ? otherSlot : bound;
        h.fire(TriggerPoint::AfterHit, event);
        REQUIRE(findBuff(h.world, h.self, currentId) != nullptr);
        const BuffInstance accepted = *findBuff(h.world, h.self, currentId);
        CHECK(accepted.serial == admitted.serial);
        CHECK(accepted.frontSkillId == front);
        CHECK(accepted.boundSkill == bound);
        CHECK(accepted.skillId == event.skillId);
        CHECK(accepted.eventTarget == h.other);
        CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == epBefore - "1"_fx);
        CHECK(h.world.ecs().get<AngerComponent>(h.self).value == (merge ? Fixed{} : "1"_fx));
        CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == (merge ? mpBefore - "1"_fx : mpBefore));
    }
}

TEST_CASE("buff predicate joystick: intrinsic membership requires positive event book presence and only nil uses casting")
{
    for (const CastSource source : {CastSource::PlayerKey, CastSource::Command, CastSource::AiDirect})
        for (int scenario = 0; scenario < 10; ++scenario)
        {
            INFO("source=" << static_cast<int32_t>(source) << " scenario=" << scenario);
            Harness h;
            const auto& rows = conf::Config::instance().table<SkillDef>();
            REQUIRE(rows.size() >= 2);
            const int32_t member = rows[0].id;
            const int32_t nonmember = rows[1].id;
            const auto& aiRows = conf::Config::instance().table<AiDef>();
            REQUIRE_FALSE(aiRows.empty());
            const int32_t aiId = aiRows.front().id;
            test::ScopedConfigOverride role(conf::Config::instance().get<RoleDef>(101));
            test::ScopedConfigOverride ai(conf::Config::instance().get<AiDef>(aiId));
            role.value().aiId = {aiId};
            ai.value().joystickSkillIds = {{member}};
            h.world.ecs().get<IdentityComponent>(h.self).configId = 101;
            h.world.ecs().get<IdentityComponent>(h.self).aiDifficulty = 1;
            CHECK(skill::rules::isJoystickSkill(h.world, h.self, member));
            CHECK_FALSE(skill::rules::isJoystickSkill(h.world, h.self, nonmember));
            IntentComponent intent;
            intent.castSource = source;
            h.world.ecs().add(h.self, intent);
            {
                auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
                book.entries = {source == CastSource::PlayerKey ? basicActionKey(conf::EnumBasicAction::Attack)
                    : source == CastSource::Command ? SkillEntryKey{SkillEntryKind::Command, 1}
                                                    : SkillEntryKey{SkillEntryKind::Hotbar, 1}};
                book.skills = {slotRuntime(member, 0, 1), slotRuntime(nonmember, 0, 1)};
            }
            BuffContext event;
            event.skillId = member;
            int32_t active = 1;
            bool expected = true;
            if (scenario == 1)
            {
                h.world.ecs().get<SkillBookComponent>(h.self).skills = {slotRuntime(nonmember, 0, 1)};
                active = 0;
                expected = false;
            }
            if (scenario == 2 || scenario == 3)
            {
                event.skillId = scenario == 2 ? nonmember : 999999999;
                active = 0;
                expected = false;
            }
            if (scenario >= 4 && scenario <= 7)
            {
                event.skillId = scenario == 5 ? 0 : -1;
                active = scenario == 6 ? 1 : scenario == 7 ? kNoSkill : 0;
                expected = scenario == 4 || scenario == 5;
            }
            if (scenario == 8) active = kNoSkill;
            if (scenario == 9)
            {
                h.world.ecs().get<IdentityComponent>(h.self).configId = 999999999;
                expected = false;
            }
            h.world.ecs().get<SkillCastComponent>(h.self).skill = active;
            Predicate pred;
            pred.kind = PredKind::Skill;
            pred.subKind = static_cast<int32_t>(SkillCheck::CommandAngle);
            CHECK(firesOnEvent(h, pred, {}, event) == expected);
        }
}

TEST_CASE("buff predicate dark/light: holder hit effect type overrides conflicting event effect identity")
{
    for (const int32_t type : {0, 1, 2, 7, -1, -2})
    {
        INFO("hit effect type=" << type);
        Harness h;
        const int32_t dark = effectWithType(2);
        const int32_t light = effectWithType(1);
        const auto& effects = conf::Config::instance().table<EffectDef>();
        const auto independent = std::find_if(effects.begin(), effects.end(), [dark, light](const auto& row) {
            return row.id != dark && row.id != light;
        });
        REQUIRE(independent != effects.end());
        const int32_t neutral = independent->id;
        test::ScopedConfigOverride other(conf::Config::instance().get<EffectDef>(neutral));
        other.value().effectType = type == 7 ? 7 : 0;
        if (type != -2)
        {
            HitStateComponent hit;
            hit.beHitEffectId = type == 2 ? dark : type == 1 ? light : type >= 0 ? neutral : 0;
            h.world.ecs().add(h.self, hit);
        }
        HitStateComponent targetHit;
        targetHit.beHitEffectId = dark;
        h.world.ecs().add(h.other, targetHit);
        BuffContext event;
        event.target = h.other;
        event.effectId = type == 2 ? light : dark;
        Predicate pred;
        pred.kind = PredKind::Event;
        pred.subKind = static_cast<int32_t>(EventCheck::DarkHit);
        CHECK(firesOnEvent(h, pred, {}, event) == (type == 2));
        pred.subKind = static_cast<int32_t>(EventCheck::LightHit);
        CHECK(firesOnEvent(h, pred, {}, event) == (type == 1));
    }
}

TEST_CASE("buff predicate signed HP: real packed negative row uses current denominator at a decision boundary")
{
    Harness h;
    const auto row = conf::Config::instance().get<BuffDef>(10013220);
    const auto found = std::find_if(row.activation.conditions.begin(), row.activation.conditions.end(), [](const auto& pred) {
        return pred.sourceId == 239;
    });
    REQUIRE(found != row.activation.conditions.end());
    const Predicate pred = *found;
    CHECK(pred.hasMin);
    CHECK(pred.min == "-0.12"_fx);
    CHECK_FALSE(pred.hasMax);
    h.world.ecs().get<HealthComponent>(h.self).prevHp = "100"_fx;
    h.world.ecs().get<HealthComponent>(h.self).hp = "89"_fx;
    CHECK(firesOnEvent(h, pred));
    h.world.ecs().get<HealthComponent>(h.self).hp = "90"_fx;
    CHECK_FALSE(firesOnEvent(h, pred));
    h.world.ecs().get<HealthComponent>(h.self).hp = {};
    CHECK_FALSE(firesOnEvent(h, pred));
}

TEST_CASE("buff predicate signed HP: synthetic signed zero equality and target240 consumers use current HP")
{
    struct Sample
    {
        Fixed previous;
        Fixed current;
        Fixed threshold;
        bool expected;
    };
    const Sample samples[] = {{"100"_fx, "89"_fx, "-0.12"_fx, true},
        {"100"_fx, "90"_fx, "-0.12"_fx, false}, {"90"_fx, "80"_fx, "-0.125"_fx, true},
        {"90"_fx, "100"_fx, "0.105"_fx, false}, {"80"_fx, "100"_fx, "0.125"_fx, true},
        {"70"_fx, "80"_fx, "0.125"_fx, true}, {"0"_fx, "100"_fx, "0.105"_fx, true},
        {"100"_fx, "0"_fx, "-0.12"_fx, false}, {"100"_fx, "89"_fx, "0"_fx, false},
        {"90"_fx, "100"_fx, "0"_fx, false}};
    for (const bool target : {false, true})
        for (const auto sample : samples)
        {
            INFO("target=" << target << " previous=" << sample.previous.raw << " current=" << sample.current.raw
                            << " threshold=" << sample.threshold.raw);
            Harness h;
            const Entity subject = target ? h.other : h.self;
            const Entity opposite = target ? h.self : h.other;
            h.world.ecs().get<HealthComponent>(subject).prevHp = sample.previous;
            h.world.ecs().get<HealthComponent>(subject).hp = sample.current;
            h.world.ecs().get<HealthComponent>(opposite).prevHp = "100"_fx;
            h.world.ecs().get<HealthComponent>(opposite).hp = "100"_fx;
            Predicate pred;
            pred.kind = PredKind::Delta;
            pred.subKind = static_cast<int32_t>(DeltaCheck::HpChangePercent);
            pred.subject = target ? Subject::EventTarget : Subject::Self;
            pred.sourceId = target ? 240 : 239;
            pred.hasMin = true;
            pred.min = sample.threshold;
            BuffContext event;
            event.target = h.other;
            CHECK(firesOnEvent(h, pred, {}, event) == sample.expected);
        }
}

TEST_CASE("buff predicate signed HP: public HP change control samples one change per World tick")
{
    Harness h;
    const auto row = conf::Config::instance().get<BuffDef>(10013220);
    const auto found = std::find_if(row.activation.conditions.begin(), row.activation.conditions.end(), [](const auto& pred) {
        return pred.sourceId == 239;
    });
    REQUIRE(found != row.activation.conditions.end());
    auto probe = makeBuff(nextBuffId());
    probe.lifecycle.executeType = 3;
    probe.activation.beginOn = TriggerPoint::HpChange;
    auto op = resourceOp(ResourceId::Anger, constVal("1"_fx));
    op.when = *found;
    probe.onBegin.push_back(op);
    const int32_t id = h.add(probe);
    h.admit(id);
    h.world.ecs().get<HealthComponent>(h.self).hp = "100"_fx;
    h.tickWorld();
    health::rules::applyDelta(h.world, h.self, "-11"_fx, HpCause::Cost, h.other);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == "89"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "1"_fx);
    h.tickWorld();
    health::rules::applyDelta(h.world, h.self, "11"_fx, HpCause::Heal, h.self);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == "100"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "1"_fx);
}

TEST_CASE("buff predicate Timer")
{
    Harness h;
    auto& state = h.world.ecs().get<RoleStateComponent>(h.self);
    state.movedSec    = Fixed::fromInt(3);
    state.standingSec = Fixed::fromInt(1);
    Predicate moved;
    moved.kind    = PredKind::Timer;
    moved.subKind = static_cast<int32_t>(TimerCheck::Moved);
    moved.min     = Fixed::fromInt(2);
    CHECK(firesWhen(h, moved));
    Predicate standing;
    standing.kind    = PredKind::Timer;
    standing.subKind = static_cast<int32_t>(TimerCheck::Standing);
    standing.min     = Fixed::fromInt(2);
    CHECK_FALSE(firesWhen(h, standing));
    Predicate moving;
    moving.kind    = PredKind::Timer;
    moving.subKind = static_cast<int32_t>(TimerCheck::Moving);
    moving.min     = Fixed::fromInt(0);
    CHECK(firesWhen(h, moving));
}

TEST_CASE("buff predicate Misc")
{
    Harness h;
    Predicate mp;
    mp.kind    = PredKind::Misc;
    mp.subKind = static_cast<int32_t>(MiscCheck::MpEnough);
    mp.min     = Fixed::fromInt(50);
    CHECK(firesWhen(h, mp));
    h.world.ecs().get<HealthComponent>(h.self).mp = Fixed::fromInt(10);
    CHECK_FALSE(firesWhen(h, mp));

    Predicate crystal;
    crystal.kind    = PredKind::Misc;
    crystal.subKind = static_cast<int32_t>(MiscCheck::CrystalEnough);
    CHECK_FALSE(firesWhen(h, crystal));

    Predicate combo;
    combo.kind    = PredKind::Misc;
    combo.subKind = static_cast<int32_t>(MiscCheck::ComboEval);
    combo.id      = 2;
    CHECK_FALSE(firesWhen(h, combo));
    h.world.ecs().get<ComboMeterComponent>(h.self).grade = 3;
    CHECK(firesWhen(h, combo));

    Predicate never;
    never.kind    = PredKind::Misc;
    never.subKind = static_cast<int32_t>(MiscCheck::Never);
    CHECK_FALSE(firesWhen(h, never));
}

TEST_CASE("buff predicate EventTarget subject")
{
    Harness h;
    h.world.ecs().get<StatusFlagsComponent>(h.other).addFlag(BuffFlag::Stun);
    Predicate pred;
    pred.kind    = PredKind::HasFlag;
    pred.subject = Subject::EventTarget;
    pred.id      = static_cast<int32_t>(BuffFlag::Stun);
    BuffDef def    = makeBuff(nextBuffId());
    def.lifecycle.executeType = 3;
    def.activation.beginOn    = TriggerPoint::AfterHit;
    BuffOp op                     = resourceOp(ResourceId::Hp, constVal(Fixed::fromInt(-1)));
    op.when                     = pred;
    def.onBegin.push_back(op);
    const Fixed before = h.world.ecs().get<HealthComponent>(h.self).hp;
    h.admit(h.add(def));
    BuffContext ctx;
    ctx.target = h.other;
    h.fire(TriggerPoint::AfterHit, ctx);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp < before);
}
