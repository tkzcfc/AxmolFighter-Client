#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/SkillDef.h"
#include "mugen/sim/role/RoleFsmRules.h"
#include "mugen/sim/skill/SkillRules.h"

#include <array>

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 身份与事件载荷只复制公开准入、合并、触发后得到的事实。
BuffInstance sharedFact(Harness& h, int32_t id)
{
    const auto* instance = findBuff(h.world, h.self, id);
    REQUIRE(instance != nullptr);
    return *instance;
}

// 无条件 EP 脉冲证明 Begin 执行；怒气脉冲只取决于待测谓词。
BuffDef sharedProbe(const Predicate& predicate, TriggerPoint point = TriggerPoint::AfterHit)
{
    auto def = makeBuff(nextBuffId());
    def.admission.target = 1;
    def.lifecycle.executeType = 3;
    def.activation.beginOn = point;
    def.activation.latchOn = 0;
    auto gated = resourceOp(ResourceId::Anger, constVal("1"_fx));
    gated.when = predicate;
    def.onBegin = {resourceOp(ResourceId::Ep, constVal("-1"_fx)), gated};
    return def;
}

// 正绑定与不同事件共存时使用已支持的同规则、同子类型公开合并。
void checkSharedEvent(Harness& h, const Predicate& predicate, bool expected, const BuffContext& event = {},
                      const BuffContext& admission = {}, bool retainBinding = false,
                      TriggerPoint point = TriggerPoint::AfterHit)
{
    auto def = sharedProbe(predicate, point);
    def.admission.binding = retainBinding ? 1 : 0;
    def.admission.resetType = 4;
    def.admission.maxStacks = 2;
    const int32_t initialId = h.add(def);
    int32_t id = initialId;
    if (retainBinding)
    {
        auto unbound = def;
        unbound.id = nextBuffId();
        unbound.admission.binding = 0;
        id = h.add(unbound);
    }
    const Fixed epBefore = h.world.ecs().get<HealthComponent>(h.self).ep;
    const Fixed angerBefore = h.world.ecs().get<AngerComponent>(h.self).value;
    h.admit(initialId, admission);
    const auto admitted = sharedFact(h, initialId);
    CHECK(admitted.skillId == -1);
    CHECK(admitted.tpSpent == Fixed{});
    CHECK(admitted.frontSkillId == admission.frontSkillId);
    CHECK(admitted.boundSkill == (retainBinding ? admission.boundSkill : -1));
    if (retainBinding)
    {
        BuffContext refresh;
        refresh.frontSkillId = event.skillId;
        refresh.boundSkill = event.skillId;
        h.admit(id, refresh);
        const auto merged = sharedFact(h, id);
        CHECK(merged.serial == admitted.serial);
        CHECK(merged.initialId == initialId);
        CHECK(merged.stacks == 2);
        CHECK(merged.boundSkill == admission.boundSkill);
        CHECK(merged.frontSkillId == admission.frontSkillId);
    }
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == epBefore);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == angerBefore);
    h.fire(point, event);
    const auto accepted = sharedFact(h, id);
    CHECK(accepted.serial == admitted.serial);
    CHECK(accepted.skillId == event.skillId);
    CHECK(accepted.tpSpent == event.tpSpent);
    CHECK(accepted.eventTarget == event.target);
    CHECK(accepted.frontSkillId == admission.frontSkillId);
    CHECK(accepted.boundSkill == admitted.boundSkill);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == epBefore - "1"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == angerBefore + (expected ? "1"_fx : "0"_fx));
    h.remove(id);
}

// 合成技能簿是消费侧输入，不声称等价于自然授予或源角色分组顺序。
SkillRuntime sharedRuntime(int32_t id, int32_t slot, int32_t link, int32_t step = 1, int32_t mode = 1)
{
    SkillRuntime value;
    value.configId = id;
    value.slot = slot;
    value.link = link;
    value.step = step;
    value.stepCount = step;
    value.mode = mode;
    return value;
}
}  // namespace

TEST_CASE("buff shared condition: UseTp compares accepted spent against inclusive authored thresholds")
{
    struct Sample
    {
        Fixed threshold;
        Fixed spent;
        bool expected;
    };
    const Sample samples[] = {{"10"_fx, "9"_fx, false}, {"10"_fx, "10"_fx, true},
                              {"10"_fx, "11"_fx, true}, {"0.5"_fx, "0.49"_fx, false},
                              {"0.5"_fx, "0.5"_fx, true}, {"0.5"_fx, "0.51"_fx, true},
                              {"0"_fx, "0"_fx, true}, {"0"_fx, "0.01"_fx, true}};
    for (const auto sample : samples)
    {
        INFO("threshold=" << sample.threshold.raw << " spent=" << sample.spent.raw);
        Harness h;
        Predicate pred;
        pred.kind = PredKind::Event;
        pred.subKind = static_cast<int32_t>(EventCheck::UseTp);
        pred.sourceId = 155;
        pred.hasMin = true;
        pred.min = sample.threshold;
        BuffContext event;
        event.target = h.other;
        event.skillId = 707;
        event.tpSpent = sample.spent;
        checkSharedEvent(h, pred, sample.expected, event, {}, false, TriggerPoint::UseTp);
    }
    Harness h;
    Predicate packed;
    bool found = false;
    // 复制真实编码后的 155 谓词，避免把配置引用带过合成行插入。
    for (const auto& row : conf::Config::instance().table<BuffDef>())
    {
        for (const auto& pred : row.activation.conditions)
            if (pred.sourceId == 155 && pred.effect == OpEffect::Active && pred.hasMin && pred.min > Fixed{})
            {
                packed = pred;
                found = true;
                break;
            }
        if (found)
            break;
    }
    REQUIRE(found);
    CHECK(packed.kind == PredKind::Event);
    CHECK(packed.subKind == static_cast<int32_t>(EventCheck::UseTp));
    CHECK(packed.subject == Subject::Self);
    const Fixed quantum = Fixed::fromRaw(1);
    for (int32_t boundary : {-1, 0, 1})
    {
        INFO("packed155 boundary=" << boundary << " threshold=" << packed.min.raw);
        BuffContext event;
        event.target = h.other;
        event.tpSpent = packed.min + quantum * Fixed::fromInt(boundary);
        checkSharedEvent(h, packed, boundary >= 0, event, {}, false, TriggerPoint::UseTp);
    }
}

TEST_CASE("buff shared condition: public casts emit zero-cost UseTp and expose both deductions before the callback")
{
    int scenario = 0;
    SUBCASE("non-crazy zero MP and EP still emits exactly one UseTp") {}
    SUBCASE("scaled positive MP payload and EP are already deducted at UseTp") { scenario = 1; }
    SUBCASE("zero MP with positive EP still emits UseTp after the EP deduction") { scenario = 2; }
    SUBCASE("Crazy preserves its exemption from MP EP and UseTp") { scenario = 3; }
    Harness h;
    h.world.ecs().add(h.self, IntentComponent{});
    h.world.ecs().get<IdentityComponent>(h.self).configId = 101;
    h.world.ecs().get<IdentityComponent>(h.self).level = 1;
    const auto& skills = conf::Config::instance().table<SkillDef>();
    REQUIRE_FALSE(skills.empty());
    const int32_t skillId = skills.front().id;
    const auto& clips = conf::Config::instance().table<ClipDef>();
    REQUIRE_FALSE(clips.empty());
    const int32_t clipId = clips.front().id;
    test::ScopedConfigOverride skill(conf::Config::instance().get<SkillDef>(skillId));
    skill.value().sequences = {{clipId}};
    skill.value().costMp = scenario == 1 || scenario == 3 ? 10 : 0;
    skill.value().costEp = scenario == 0 ? 0 : 40;
    skill.value().costCrystal = 0;
    skill.value().cdMs = skill.value().pvpCdMs = 1000;
    test::ScopedConfigOverride clip(conf::Config::instance().get<ClipDef>(clipId));
    clip.value().motion = std::string("stand");
    clip.value().rate = "1"_fx;
    clip.value().loops = "-1"_fx;
    clip.value().displacementId = -1;
    clip.value().control.mode = ClipControlMode::None;
    clip.value().cues.clear();
    clip.value().clipBuffs.clear();
    {
        auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        book.entries = {{SkillEntryKind::Hotbar, 1}};
        book.skills = {sharedRuntime(skillId, 0, 1)};
    }
    {
        auto& health = h.world.ecs().get<HealthComponent>(h.self);
        health.hp = "1000"_fx;
        health.mp = "100"_fx;
        health.ep = "1000"_fx;
    }
    h.world.ecs().get<SkillCastComponent>(h.self).crazy = scenario == 3;
    auto scale = makeBuff(nextBuffId());
    scale.persistent.push_back(statOp(BuffStat::MpCostScale, constVal("0.25"_fx)));
    const int32_t scaleId = h.add(scale);
    auto observer = makeBuff(nextBuffId());
    observer.lifecycle.executeType = 3;
    observer.activation.beginOn = TriggerPoint::UseTp;
    observer.activation.latchOn = 0;
    ValueExpr currentMp;
    currentMp.kind = ValueKind::CurMul;
    currentMp.res = ResourceId::Mp;
    currentMp.a = "1"_fx;
    ValueExpr currentEp = currentMp;
    currentEp.res = ResourceId::Ep;
    const Fixed expectedSpent = scenario == 1 ? "12.5"_fx : "0"_fx;
    auto threshold = resourceOp(ResourceId::Hp, constVal("3"_fx));
    threshold.when.kind = PredKind::Event;
    threshold.when.subKind = static_cast<int32_t>(EventCheck::UseTp);
    threshold.when.sourceId = 155;
    threshold.when.hasMin = true;
    threshold.when.min = expectedSpent;
    // HP 只作采样结果容器；MP/EP 采样不会修改任一待扣资源。
    observer.onBegin = {resourceOp(ResourceId::Anger, constVal("1"_fx)),
                        resourceOp(ResourceId::Hp, currentMp), resourceOp(ResourceId::Hp, currentEp), threshold};
    const int32_t observerId = h.add(observer);
    auto epObserver = makeBuff(nextBuffId());
    epObserver.lifecycle.executeType = 3;
    epObserver.activation.beginOn = TriggerPoint::UseEp;
    epObserver.activation.latchOn = 0;
    epObserver.onBegin.push_back(resourceOp(ResourceId::Hp, constVal("2"_fx)));
    const int32_t epObserverId = h.add(epObserver);
    h.admit(scaleId);
    h.admit(observerId);
    h.admit(epObserverId);
    const auto before = sharedFact(h, observerId);
    REQUIRE(buff::rules::hasBuff(h.world, h.self, observerId));
    REQUIRE(buff::rules::hasBuff(h.world, h.self, epObserverId));
    const auto prepared = skill::rules::prepareCast(h.world, h.self, 0, CastSource::Command);
    REQUIRE(prepared.has_value());
    CHECK(sharedFact(h, observerId).skillId == -1);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == Fixed{});
    REQUIRE(skill::rules::commitCast(h.world, h.self, *prepared));
    CHECK(h.world.ecs().get<SkillCastComponent>(h.self).skill == 0);
    int32_t casts = 0;
    for (const auto& event : h.world.ecs().singleton<EventQueue<CastEvent>>().items)
        if (event.entity == h.self && event.skillId == skillId && event.phase == CastPhase::Began)
            ++casts;
    CHECK(casts == 1);
    const auto observed = sharedFact(h, observerId);
    CHECK(observed.serial == before.serial);
    CHECK(observed.skillId == (scenario == 3 ? -1 : skillId));
    CHECK(observed.eventTarget == (scenario == 3 ? Entity{} : h.self));
    CHECK(observed.tpSpent == expectedSpent);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == (scenario == 3 ? "0"_fx : "1"_fx));
    const auto health = h.world.ecs().get<HealthComponent>(h.self);
    const Fixed expectedMp = "100"_fx - expectedSpent;
    const Fixed expectedEp = scenario == 1 || scenario == 2 ? "960"_fx : "1000"_fx;
    CHECK(health.mp == expectedMp);
    CHECK(health.ep == expectedEp);
    const bool usedEp = scenario == 1 || scenario == 2;
    CHECK(sharedFact(h, epObserverId).skillId == (usedEp ? skillId : -1));
    CHECK(health.hp == (scenario == 3 ? "1000"_fx : "1000"_fx + expectedMp + expectedEp + "3"_fx) +
                       (usedEp ? "2"_fx : "0"_fx));
}

TEST_CASE("buff shared condition: Air and NotAir follow subject role transitions despite opposing heights and states")
{
    struct Sample
    {
        RoleStateId state;
        bool air;
        bool notAir;
    };
    const Sample samples[] = {{RoleStateId::Idle, false, true}, {RoleStateId::Walk, false, true},
        {RoleStateId::Run, false, true}, {RoleStateId::Patrol, false, true}, {RoleStateId::Chase, false, true},
        {RoleStateId::Alert, false, true}, {RoleStateId::Finding, false, true}, {RoleStateId::Jostled, false, true},
        {RoleStateId::Attack, false, true}, {RoleStateId::Hit, false, true}, {RoleStateId::HitSwitch, false, true},
        {RoleStateId::HitUp, true, false}, {RoleStateId::HitDown, true, false},
        {RoleStateId::HitFloor, false, false}, {RoleStateId::GetUp, false, false},
        {RoleStateId::Wake, false, true}, {RoleStateId::Death, false, true},
        {RoleStateId::Revive, false, true}, {RoleStateId::Puppet, false, true}};
    for (const bool target : {false, true})
        for (const auto sample : samples)
            for (const bool elevated : {false, true})
            {
                INFO("target=" << target << " state=" << static_cast<int32_t>(sample.state) << " elevated=" << elevated);
                Harness h;
                const Entity subject = target ? h.other : h.self;
                const Entity opposite = target ? h.self : h.other;
                role::rules::transition(h.world, subject, h.world.ecs().get<RoleStateComponent>(subject), sample.state);
                role::rules::transition(h.world, opposite, h.world.ecs().get<RoleStateComponent>(opposite),
                                        elevated ? RoleStateId::HitUp : RoleStateId::Idle);
                h.world.ecs().get<TransformComponent>(subject).position.y = elevated ? "10"_fx : "0"_fx;
                h.world.ecs().get<TransformComponent>(opposite).position.y = elevated ? "0"_fx : "10"_fx;
                CHECK(h.world.ecs().get<RoleStateComponent>(subject).state == sample.state);
                Predicate pred;
                pred.kind = PredKind::Motion;
                pred.subject = target ? Subject::EventTarget : Subject::Self;
                pred.subKind = static_cast<int32_t>(MotionCheck::Air);
                pred.sourceId = target ? 122 : 123;
                BuffContext event;
                event.target = h.other;
                checkSharedEvent(h, pred, sample.air, event);
                pred.subKind = static_cast<int32_t>(MotionCheck::NotAir);
                pred.sourceId = target ? 242 : 241;
                checkSharedEvent(h, pred, sample.notAir, event);
            }
    for (const MotionCheck check : {MotionCheck::Air, MotionCheck::NotAir})
    {
        Harness h;
        role::rules::transition(h.world, h.self, h.world.ecs().get<RoleStateComponent>(h.self), RoleStateId::HitUp);
        h.world.ecs().get<TransformComponent>(h.self).position.y = "10"_fx;
        Predicate pred;
        pred.kind = PredKind::Motion;
        pred.subject = Subject::EventTarget;
        pred.subKind = static_cast<int32_t>(check);
        pred.sourceId = check == MotionCheck::Air ? 122 : 242;
        checkSharedEvent(h, pred, false);
    }
}

TEST_CASE("buff shared condition: OpeningStep uses event first-slot aliases and only nil events use the active link")
{
    int scenario = 0;
    SUBCASE("later same-slot link3 step1 alias satisfies an earlier link1 alias") {}
    SUBCASE("positive accepted event works with no active cast") { scenario = 1; }
    SUBCASE("qualifying duplicate in another slot cannot rescue the selected first slot") { scenario = 2; }
    SUBCASE("positive event rejects link2 step2 even when that runtime is active") { scenario = 3; }
    SUBCASE("first insertion selects slot1 before a qualifying numeric slot0") { scenario = 4; }
    SUBCASE("positive unresolved event has no qualifying active fallback") { scenario = 5; }
    SUBCASE("nil event active link3 step2 passes without a step1 requirement") { scenario = 6; }
    SUBCASE("zero event active link2 step2 passes without a step1 requirement") { scenario = 7; }
    SUBCASE("nil event active link1 step1 fails") { scenario = 8; }
    SUBCASE("nil event with no active runtime fails") { scenario = 9; }
    SUBCASE("retained qualifying bound and front cannot replace a nonqualifying positive event") { scenario = 10; }
    Harness h;
    const auto& rows = conf::Config::instance().table<SkillDef>();
    REQUIRE(rows.size() >= 4);
    const std::array<int32_t, 4> ids{rows[0].id, rows[1].id, rows[2].id, rows[3].id};
    auto skills = std::vector<SkillRuntime>{sharedRuntime(ids[0], 0, 1), sharedRuntime(ids[2], 0, 2),
        sharedRuntime(ids[0], 0, 3), sharedRuntime(ids[1], 1, 1), sharedRuntime(ids[0], 1, 2)};
    int32_t active = 3;
    bool expected = true;
    BuffContext event;
    event.target = h.other;
    event.skillId = ids[0];
    BuffContext admission;
    admission.frontSkillId = ids[0];
    admission.boundSkill = ids[0];
    if (scenario == 1) active = kNoSkill;
    if (scenario == 2)
    {
        skills[2].configId = ids[2];
        active = 4;
        expected = false;
    }
    if (scenario == 3)
    {
        skills = {sharedRuntime(ids[0], 0, 1), sharedRuntime(ids[2], 0, 2),
                  sharedRuntime(ids[0], 0, 2, 2), sharedRuntime(ids[1], 1, 1), sharedRuntime(ids[0], 1, 2)};
        skills[1].stepCount = 2;
        active = 2;
        expected = false;
    }
    if (scenario == 4)
    {
        skills = {sharedRuntime(ids[0], 1, 1), sharedRuntime(ids[1], 1, 2),
                  sharedRuntime(ids[0], 0, 1), sharedRuntime(ids[0], 0, 2)};
        active = 3;
        expected = false;
    }
    if (scenario == 5)
    {
        event.skillId = ids[3];
        active = 4;
        expected = false;
    }
    if (scenario == 6 || scenario == 7)
    {
        const int32_t link = scenario == 6 ? 3 : 2;
        skills.insert(skills.begin() + (scenario == 6 ? 3 : 2), sharedRuntime(ids[0], 0, link, 2));
        active = scenario == 6 ? 3 : 2;
        skills[static_cast<size_t>(active - 1)].stepCount = 2;
        event.skillId = scenario == 6 ? -1 : 0;
    }
    if (scenario == 8 || scenario == 9)
    {
        event.skillId = -1;
        active = scenario == 8 ? 0 : kNoSkill;
        expected = false;
    }
    if (scenario == 10)
    {
        event.skillId = ids[1];
        active = 2;
        expected = false;
    }
    {
        auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        book.entries = {{SkillEntryKind::Hotbar, 9}, {SkillEntryKind::Command, 11012}};
        book.skills = skills;
    }
    h.world.ecs().get<SkillCastComponent>(h.self).skill = active;
    Predicate pred;
    pred.kind = PredKind::Skill;
    pred.subKind = static_cast<int32_t>(SkillCheck::OpeningStep);
    pred.sourceId = 9;
    checkSharedEvent(h, pred, expected, event, admission, scenario == 10);
}

TEST_CASE("buff shared condition: Chain predicates use bound demand first-slot aliases and a common link maximum")
{
    int scenario = 0;
    SUBCASE("mode2 extends the selected slot beyond the normal-mode last link") {}
    SUBCASE("later same-id last-link alias coexists with an earlier non-last alias") { scenario = 1; }
    SUBCASE("qualifying first and last aliases in another slot are excluded") { scenario = 2; }
    SUBCASE("first inserted single-link slot wins over another multi-link slot") { scenario = 3; }
    SUBCASE("single link with multiple steps and finally is not a chain") { scenario = 4; }
    SUBCASE("same id can satisfy First Last and NotLast through different mode aliases") { scenario = 5; }
    SUBCASE("last link uses neither stepCount nor finally") { scenario = 6; }
    SUBCASE("nil event without retained binding has no active-cast fallback") { scenario = 7; }
    SUBCASE("zero event without retained binding has no active-cast fallback") { scenario = 8; }
    SUBCASE("positive unresolved event has no active-cast fallback") { scenario = 9; }
    SUBCASE("retained last-link binding wins over a different accepted single-link event") { scenario = 10; }
    SUBCASE("positive unresolved retained binding excludes a valid accepted event") { scenario = 11; }
    SUBCASE("retained positive binding also works with a nil accepted event") { scenario = 12; }
    SUBCASE("nonpositive retained binding falls through to a positive accepted event") { scenario = 13; }
    SUBCASE("negative retained binding falls through to a positive accepted event") { scenario = 14; }
    SUBCASE("later mode2 first-link alias passes after a non-first alias without an active cast") { scenario = 15; }
    Harness h;
    const auto& rows = conf::Config::instance().table<SkillDef>();
    REQUIRE(rows.size() >= 5);
    const std::array<int32_t, 5> ids{rows[0].id, rows[1].id, rows[2].id, rows[3].id, rows[4].id};
    auto skills = std::vector<SkillRuntime>{sharedRuntime(ids[0], 0, 1), sharedRuntime(ids[1], 0, 2),
        sharedRuntime(ids[0], 0, 3), sharedRuntime(ids[2], 0, 1, 1, 2), sharedRuntime(ids[0], 0, 2, 1, 2),
        sharedRuntime(ids[1], 0, 3, 1, 2), sharedRuntime(ids[2], 0, 4, 1, 2), sharedRuntime(ids[3], 1, 1)};
    std::array<bool, 3> expected{true, false, true};
    int32_t active = 7;
    BuffContext admission;
    admission.frontSkillId = ids[3];
    admission.boundSkill = ids[0];
    BuffContext event;
    event.target = h.other;
    event.skillId = ids[0];
    if (scenario == 1)
    {
        skills = {sharedRuntime(ids[1], 0, 1), sharedRuntime(ids[0], 0, 2),
                  sharedRuntime(ids[2], 0, 3), sharedRuntime(ids[0], 0, 4), sharedRuntime(ids[3], 1, 1)};
        active = 4;
        expected = {false, true, true};
    }
    if (scenario == 2)
    {
        skills = {sharedRuntime(ids[1], 0, 1), sharedRuntime(ids[0], 0, 2), sharedRuntime(ids[2], 0, 3),
                  sharedRuntime(ids[0], 1, 1), sharedRuntime(ids[3], 1, 2), sharedRuntime(ids[0], 1, 3)};
        active = 5;
        expected = {false, false, true};
    }
    if (scenario == 3)
    {
        skills = {sharedRuntime(ids[0], 1, 1), sharedRuntime(ids[0], 0, 1), sharedRuntime(ids[0], 0, 2)};
        active = 2;
        expected = {false, false, false};
    }
    if (scenario == 4)
    {
        skills = {sharedRuntime(ids[0], 0, 1), sharedRuntime(ids[0], 0, 1, 2),
                  sharedRuntime(ids[3], 1, 1), sharedRuntime(ids[1], 1, 2), sharedRuntime(ids[2], 1, 3)};
        active = 1;
        skills[0].stepCount = 2;
        skills[1].finally = true;
        expected = {false, false, false};
    }
    if (scenario == 5)
    {
        skills[6].configId = ids[0];
        expected = {true, true, true};
    }
    if (scenario == 6 || scenario == 10 || scenario == 11 || scenario == 12)
    {
        skills = {sharedRuntime(ids[1], 0, 1), sharedRuntime(ids[2], 0, 2),
                  sharedRuntime(ids[0], 0, 3), sharedRuntime(ids[3], 1, 1)};
        active = 2;
        expected = {false, true, false};
    }
    if (scenario >= 7 && scenario <= 9)
    {
        event.skillId = scenario == 7 ? -1 : scenario == 8 ? 0 : ids[4];
        active = 0;
        expected = {false, false, false};
    }
    if (scenario == 10 || scenario == 11)
    {
        event.skillId = ids[3];
        if (scenario == 11)
        {
            admission.boundSkill = ids[4];
            expected = {false, false, false};
        }
    }
    if (scenario == 12) event.skillId = -1;
    if (scenario == 13) admission.boundSkill = 0;
    if (scenario == 14) admission.boundSkill = -1;
    if (scenario == 15)
    {
        skills = {sharedRuntime(ids[1], 0, 1), sharedRuntime(ids[0], 0, 2), sharedRuntime(ids[2], 0, 3),
                  sharedRuntime(ids[0], 0, 1, 1, 2), sharedRuntime(ids[2], 0, 2, 1, 2),
                  sharedRuntime(ids[2], 0, 3, 1, 2), sharedRuntime(ids[3], 1, 1)};
        active = kNoSkill;
    }
    if (scenario == 6)
        skills.insert(skills.begin() + 3, sharedRuntime(ids[0], 0, 3, 2));
    // 活跃段的步骤/末段标志是诱饵，不作为任一链条件的预期来源。
    if (active != kNoSkill && scenario != 4)
    {
        skills[static_cast<size_t>(active)].stepCount = scenario == 6 ? 2 : 1;
        skills[static_cast<size_t>(active)].finally = scenario != 6;
    }
    {
        auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        book.entries = {{SkillEntryKind::Hotbar, 9}, {SkillEntryKind::Command, 11012}};
        book.skills = skills;
    }
    h.world.ecs().get<SkillCastComponent>(h.self).skill = active;
    const std::array<SkillCheck, 3> checks{SkillCheck::ChainFirst, SkillCheck::ChainLast, SkillCheck::ChainNotLast};
    for (size_t index = 0; index < checks.size(); ++index)
    {
        INFO("chain check=" << static_cast<int32_t>(checks[index]));
        Predicate pred;
        pred.kind = PredKind::Skill;
        pred.subKind = static_cast<int32_t>(checks[index]);
        pred.sourceId = static_cast<int32_t>(11 + index);
        checkSharedEvent(h, pred, expected[index], event, admission, scenario >= 10 && scenario <= 14);
    }
}
