#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/conf/battle/SkillDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/skill/SkillRules.h"

#include <array>
#include <cstring>

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 实例只作值快照，不将池内引用带过准入、钩子、删除或整帧。
BuffInstance fact(World& world, Entity entity, int32_t id)
{
    REQUIRE(world.ecs().alive(entity));
    const auto* inst = findBuff(world, entity, id);
    REQUIRE(inst != nullptr);
    return *inst;
}

// 合成观察行只有公开 Begin 副作用，不从私有实现获取身份。
BuffDef monitor(TriggerPoint point = TriggerPoint::AfterHit, bool binding = false)
{
    auto def = makeBuff(nextBuffId());
    def.admission.target = 1;
    def.admission.binding = binding ? 1 : 0;
    def.lifecycle.executeType = 3;
    def.activation.beginOn = point;
    def.activation.latchOn = 0;
    def.onBegin.push_back(resourceOp(ResourceId::Anger, constVal("1"_fx)));
    return def;
}

// 技能簿的合成条目顺序是测试输入，不伪装成装配或自然授予。
SkillRuntime runtime(int32_t id, int32_t mode, int32_t step)
{
    SkillRuntime value;
    value.configId = id;
    value.slot = 0;
    value.link = 1;
    value.mode = mode;
    value.step = step;
    value.stepCount = 2;
    return value;
}

// 保留完整 World 调度，同时不依赖 FrameEnd 清空的事件队列。
void tick(World& world)
{
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}
}  // namespace

TEST_CASE("buff context identity: new admission and merge retain independent front bind and event facts")
{
    bool binding = true;
    SUBCASE("binding enabled captures supplied bind") {}
    SUBCASE("binding disabled discards supplied bind") { binding = false; }
    Harness h;
    CHECK(BuffContext{}.frontSkillId == 0);
    auto def = monitor(TriggerPoint::AfterHit, binding);
    def.admission.resetType = 4;
    def.admission.maxStacks = 2;
    const int32_t id = h.add(def);
    BuffContext admission;
    admission.applicator = h.other;
    admission.frontSkillId = 202;
    admission.boundSkill = 101;
    admission.skillId = 303;
    h.admit(id, admission);
    const uint32_t serial = fact(h.world, h.self, id).serial;
    CHECK(fact(h.world, h.self, id).frontSkillId == 202);
    CHECK(fact(h.world, h.self, id).boundSkill == (binding ? 101 : -1));
    CHECK(fact(h.world, h.self, id).skillId == -1);

    BuffContext event;
    event.skillId = binding ? 101 : 404;
    event.target = h.other;
    event.effectId = 17;
    h.fire(TriggerPoint::AfterHit, event);
    CHECK(fact(h.world, h.self, id).skillId == event.skillId);
    CHECK(fact(h.world, h.self, id).frontSkillId == 202);
    CHECK(fact(h.world, h.self, id).boundSkill == (binding ? 101 : -1));
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "1"_fx);
    if (binding)
    {
        const auto before = fact(h.world, h.self, id);
        event.skillId = 999;
        event.target = h.self;
        event.effectId = 18;
        h.fire(TriggerPoint::AfterHit, event);
        CHECK(hashCanonical(fact(h.world, h.self, id)) == hashCanonical(before));
        CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "1"_fx);
    }
    const auto accepted = fact(h.world, h.self, id);
    admission.frontSkillId = 707;
    admission.boundSkill = 808;
    admission.skillId = 909;
    h.admit(id, admission);
    CHECK(fact(h.world, h.self, id).serial == serial);
    CHECK(fact(h.world, h.self, id).stacks == 2);
    CHECK(fact(h.world, h.self, id).frontSkillId == 202);
    CHECK(fact(h.world, h.self, id).boundSkill == (binding ? 101 : -1));
    CHECK(fact(h.world, h.self, id).skillId == accepted.skillId);
    CHECK(fact(h.world, h.self, id).eventTarget == h.other);
}

TEST_CASE("buff context identity: filter rejection writes nothing while accepted condition failure and nil write event skill")
{
    Harness h;
    auto filtered = monitor();
    filtered.activation.eventFilter = 8;
    const int32_t filteredId = h.add(filtered);
    BuffContext admission;
    admission.frontSkillId = 202;
    h.admit(filteredId, admission);
    const auto before = fact(h.world, h.self, filteredId);
    BuffContext event;
    event.target = h.other;
    event.skillId = 303;
    h.fire(TriggerPoint::AfterHit, event);
    CHECK(hashCanonical(fact(h.world, h.self, filteredId)) == hashCanonical(before));
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == Fixed{});
    h.remove(filteredId);
    auto blocked = monitor();
    Predicate never;
    never.kind = PredKind::Misc;
    never.subKind = static_cast<int32_t>(MiscCheck::Never);
    blocked.activation.conditions = {never};
    const int32_t blockedId = h.add(blocked);
    h.admit(blockedId, admission);
    h.fire(TriggerPoint::AfterHit, event);
    CHECK(fact(h.world, h.self, blockedId).skillId == 303);
    CHECK(fact(h.world, h.self, blockedId).frontSkillId == 202);
    CHECK(fact(h.world, h.self, blockedId).eventTarget == h.other);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == Fixed{});
    h.fire(TriggerPoint::AfterHit);
    CHECK(fact(h.world, h.self, blockedId).skillId == -1);
    CHECK(fact(h.world, h.self, blockedId).eventTarget == h.other);
    CHECK(fact(h.world, h.self, blockedId).frontSkillId == 202);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == Fixed{});
}

TEST_CASE("buff context identity: child front uses only the accepted parent event without binding fallback")
{
    for (const bool apply : {false, true})
        for (const bool binding : {false, true})
            for (const bool eventPresent : {false, true})
            {
                INFO("apply=" << apply << " binding=" << binding << " event=" << eventPresent);
                Harness h;
                auto child = makeBuff(nextBuffId());
                child.admission.target = 1;
                child.admission.binding = 1;
                const int32_t childId = h.add(child);
                auto parent = monitor(TriggerPoint::AfterHit, binding);
                parent.onBegin.clear();
                BuffOp op;
                op.kind = apply ? BuffOpKind::Apply : BuffOpKind::Kids;
                op.to = ApplyTo::ByChildTarget;
                op.ids = {childId};
                if (!eventPresent)
                    parent.lifecycle.executeType = 1;
                parent.activation.latchOn = static_cast<int32_t>(eventPresent ? BuffHook::Begin : BuffHook::Enter);
                if (apply)
                    (eventPresent ? parent.onBegin : parent.onEnter).push_back(op);
                else
                    parent.persistent.push_back(op);
                const int32_t parentId = h.add(parent);
                BuffContext admission;
                admission.frontSkillId = 202;
                admission.boundSkill = 101;
                h.admit(parentId, admission);
                if (eventPresent)
                {
                    BuffContext event;
                    event.skillId = binding ? 101 : 303;
                    event.target = h.other;
                    h.fire(TriggerPoint::AfterHit, event);
                }
                CHECK(fact(h.world, h.self, childId).boundSkill == (binding ? 101 : -1));
                CHECK(fact(h.world, h.self, childId).frontSkillId == (eventPresent ? binding ? 101 : 303 : 0));
                CHECK(fact(h.world, h.self, childId).skillId == -1);
                CHECK(fact(h.world, h.self, childId).eventTarget == Entity{});
                CHECK(fact(h.world, h.self, childId).applicator == h.self);
            }
}

TEST_CASE("buff context identity: effect materialization admits owner buff with base front and nil binding")
{
    bool basePresent = true;
    SUBCASE("base skill is independent of effect step skill") {}
    SUBCASE("nil base does not use the effect step skill as front") { basePresent = false; }
    Harness h;
    const auto& rows = conf::Config::instance().table<EffectDef>();
    const auto found = std::find_if(rows.begin(), rows.end(), [](const auto& row) {
        return std::any_of(row.buffId.begin(), row.buffId.end(), [](int32_t id) { return id > 0; });
    });
    REQUIRE(found != rows.end());
    const int32_t effectId = found->id;
    const auto& skills = conf::Config::instance().table<SkillDef>();
    REQUIRE(skills.size() >= 2);
    const int32_t base = basePresent ? skills[0].id : 0;
    const int32_t step = skills[1].id;
    auto probe = monitor(TriggerPoint::AfterHit, true);
    const int32_t probeId = h.add(probe);
    test::ScopedConfigOverride effect(conf::Config::instance().get<EffectDef>(effectId));
    // 隔离工厂的自身 Buff 生产路径，不把动作、能力或命中授予算作本用例证据。
    effect.value().buffId = {probeId};
    effect.value().specialabilityId = 0;
    effect.value().clips.clear();
    SpawnRequest request;
    request.kind = SpawnKind::Effect;
    request.configId = effectId;
    request.owner = h.self;
    request.source.baseSkillId = base;
    request.source.skillId = step;
    const Entity entity = life::rules::materialize(h.world, request, SpawnStage::RoleTimeline);
    REQUIRE(h.world.ecs().alive(entity));
    CHECK(h.world.ecs().get<EffectInfoComponent>(entity).baseSkillId == base);
    CHECK(fact(h.world, h.self, probeId).frontSkillId == base);
    CHECK(fact(h.world, h.self, probeId).boundSkill == -1);
    CHECK(fact(h.world, h.self, probeId).skillId == -1);
    CHECK(fact(h.world, h.self, probeId).eventTarget == Entity{});
    CHECK(fact(h.world, h.self, probeId).applicator == h.self);
}

TEST_CASE("buff context identity: public combat contact admits target buff with base front and nil bind while observers receive base event")
{
    Harness h;
    h.policy.dodge = "100"_fx;
    const auto& skills = conf::Config::instance().table<SkillDef>();
    REQUIRE(skills.size() >= 2);
    const int32_t base = skills[0].id;
    const int32_t step = skills[1].id;
    REQUIRE(base > 0);
    REQUIRE(base != step);
    const auto& effects = conf::Config::instance().table<EffectDef>();
    const auto found = std::find_if(effects.begin(), effects.end(), [base, step](const auto& row) {
        const auto* hit = conf::Config::instance().find<HitDef>(row.hitId);
        return row.id != base && row.id != step && hit && hit->hitType == 0 && hit->hitCondition == 0 &&
               hit->hurtRate >= "1"_fx && (hit->hitCounts == -1 || hit->hitCounts > 0) &&
               row.hitTarget == static_cast<int32_t>(EffectHitTarget::Enemy);
    });
    REQUIRE(found != effects.end());
    const int32_t effectId = found->id;

    auto applied = makeBuff(nextBuffId());
    applied.admission.target = 1;
    applied.admission.binding = 1;
    applied.onEnter.push_back(resourceOp(ResourceId::Anger, constVal("4"_fx)));
    const int32_t appliedId = h.add(applied);
    const int32_t observerId = h.add(monitor(TriggerPoint::AfterToBeHit));
    h.admitTo(h.other, observerId);
    const uint32_t observerSerial = fact(h.world, h.other, observerId).serial;
    REQUIRE_FALSE(buff::rules::hasBuff(h.world, h.other, appliedId));
    REQUIRE(h.world.ecs().get<AngerComponent>(h.other).value == Fixed{});

    test::ScopedConfigOverride effect(conf::Config::instance().get<EffectDef>(effectId));
    effect.value().buffId.clear();
    effect.value().buffAllId = 0;
    effect.value().debuffId = {appliedId};
    effect.value().specialabilityId = 0;
    effect.value().specialabilityAllId = 0;
    effect.value().hitEffectIds.clear();
    h.world.ecs().add(h.other, HitStateComponent{});

    // 接触使用公开事实队列；载体没有动作或碰撞框，目标 Buff 只能由战斗命中授予。
    const Entity carrier = h.world.ecs().create();
    IdentityComponent identity;
    identity.kind = SpawnKind::Effect;
    identity.configId = effectId;
    identity.owner = h.self;
    identity.camp = EntityCamp::Our;
    identity.hostileMask = EntityCamp::Enemy;
    identity.ordinal = h.world.ecs().singleton<SpawnRegistry>().next(effectId);
    h.world.ecs().add(carrier, identity);
    EffectInfoComponent info;
    info.configId = effectId;
    info.owner = h.self;
    info.baseSkillId = base;
    info.skillId = step;
    h.world.ecs().add(carrier, info);
    h.world.ecs().add(carrier, TransformComponent{});
    h.world.ecs().add(carrier, HitTrackerComponent{});
    h.world.ecs().add(carrier, PauseComponent{});
    const Fixed hpBefore = h.world.ecs().get<HealthComponent>(h.other).hp;
    h.world.ecs().singleton<EventQueue<ContactEvent>>().push({carrier, h.other, ContactPhase::Began, {}});
    tick(h.world);

    REQUIRE(h.world.ecs().alive(carrier));
    REQUIRE(h.world.ecs().alive(h.other));
    REQUIRE(h.world.ecs().get<HitTrackerComponent>(carrier).hitCount == 1);
    REQUIRE_FALSE(h.world.ecs().get<HealthComponent>(h.other).dead);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).hp < hpBefore);
    CHECK(h.world.ecs().get<EffectInfoComponent>(carrier).baseSkillId == base);
    CHECK(h.world.ecs().get<EffectInfoComponent>(carrier).skillId == step);
    const auto admitted = fact(h.world, h.other, appliedId);
    CHECK(admitted.frontSkillId == base);
    CHECK(admitted.boundSkill == -1);
    CHECK(admitted.applicator == h.self);
    const auto observed = fact(h.world, h.other, observerId);
    CHECK(observed.serial == observerSerial);
    CHECK(observed.skillId == base);
    CHECK(observed.effectId == effectId);
    CHECK(observed.damage > Fixed{});
    CHECK(observed.boundSkill == -1);
    CHECK(observed.frontSkillId == 0);
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == "5"_fx);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, appliedId));
}

TEST_CASE("buff context identity: public cast clip and cooldown producers distinguish Crazy link first from actual step")
{
    bool secondStep = true;
    SUBCASE("Crazy mode2 step2 with earlier mode1 step1") {}
    SUBCASE("Crazy mode2 step1 BeforeNext retains actual step") { secondStep = false; }
    Harness h;
    h.world.ecs().add(h.self, IntentComponent{});
    h.world.ecs().get<IdentityComponent>(h.self).configId = 101;
    h.world.ecs().get<IdentityComponent>(h.self).level = 1;
    const auto& skills = conf::Config::instance().table<SkillDef>();
    REQUIRE(skills.size() >= 3);
    const std::array<int32_t, 3> ids{skills[0].id, skills[1].id, skills[2].id};
    const auto& clips = conf::Config::instance().table<ClipDef>();
    REQUIRE_FALSE(clips.empty());
    const int32_t clipId = clips.front().id;
    auto clipBuff = monitor(TriggerPoint::AfterHit, true);
    const int32_t clipBuffId = h.add(clipBuff);
    test::ScopedConfigOverride first(conf::Config::instance().get<SkillDef>(ids[0]));
    test::ScopedConfigOverride crazyFirst(conf::Config::instance().get<SkillDef>(ids[1]));
    test::ScopedConfigOverride crazyNext(conf::Config::instance().get<SkillDef>(ids[2]));
    for (auto* row : {&first.value(), &crazyFirst.value(), &crazyNext.value()})
    {
        row->sequences = {{clipId}};
        row->costMp = row->costEp = 0;
        row->cdMs = row->pvpCdMs = 1;
    }
    test::ScopedConfigOverride clip(conf::Config::instance().get<ClipDef>(clipId));
    clip.value().motion = std::string("stand");
    clip.value().rate = "1"_fx;
    clip.value().loops = "-1"_fx;
    clip.value().displacementId = -1;
    clip.value().control.mode = ClipControlMode::None;
    clip.value().cues.clear();
    clip.value().clipBuffs = {clipBuffId};
    {
        auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        book.entries = {basicActionKey(conf::EnumBasicAction::Attack)};
        book.skills = {runtime(ids[0], 1, 1), runtime(ids[1], 2, 1), runtime(ids[2], 2, 2)};
    }
    h.world.ecs().get<SkillCastComponent>(h.self).crazy = true;
    const std::array<TriggerPoint, 8> points{TriggerPoint::BeforePrepareSkill, TriggerPoint::BeforeCastSkill,
        TriggerPoint::AfterCastSkill, TriggerPoint::SkillColdStart, TriggerPoint::BeforeNextSkill,
        TriggerPoint::BeforeRoleSkillAction, TriggerPoint::AfterRoleSkillAction, TriggerPoint::SkillColdEnd};
    std::array<int32_t, 8> probes{};
    for (size_t i = 0; i < points.size(); ++i)
    {
        auto def = monitor(points[i]);
        if (i == 5 || i == 6)
            def.activation.endOn = TriggerPoint::BeforeToBeHit;
        probes[i] = h.add(def);
        h.admit(probes[i]);
    }
    BuffContext seed;
    seed.skillId = 777;
    h.fire(TriggerPoint::BeforeToBeHit, seed);
    const int32_t selected = secondStep ? 2 : 1;
    const int32_t actualId = ids[static_cast<size_t>(selected)];
    const auto prepared = skill::rules::prepareCast(h.world, h.self, selected, CastSource::Command);
    REQUIRE(prepared.has_value());
    REQUIRE(skill::rules::commitCast(h.world, h.self, *prepared));
    CHECK(h.world.ecs().get<SkillCastComponent>(h.self).skill == selected);
    CHECK(fact(h.world, h.self, probes[0]).skillId == actualId);
    CHECK(fact(h.world, h.self, probes[1]).skillId == ids[1]);
    CHECK(fact(h.world, h.self, probes[3]).skillId == actualId);
    CHECK(fact(h.world, h.self, probes[4]).skillId == (secondStep ? -1 : actualId));
    CHECK(fact(h.world, h.self, probes[5]).skillId == -1);
    CHECK(fact(h.world, h.self, clipBuffId).boundSkill == ids[1]);
    CHECK(fact(h.world, h.self, clipBuffId).frontSkillId == 0);
    CHECK(fact(h.world, h.self, clipBuffId).skillId == -1);
    skill::rules::endCast(h.world, h.self);
    CHECK(fact(h.world, h.self, probes[2]).skillId == ids[1]);
    CHECK(fact(h.world, h.self, probes[6]).skillId == -1);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, clipBuffId));
    tick(h.world);
    CHECK(fact(h.world, h.self, probes[7]).skillId == actualId);
}

TEST_CASE("buff context identity: clone snapshot and public continuation preserve admission identities")
{
    bool binding = true;
    SUBCASE("retained binding and distinct front") {}
    SUBCASE("unbound admission and independent accepted event") { binding = false; }
    Harness h;
    auto def = monitor(TriggerPoint::AfterHit, binding);
    def.admission.resetType = 4;
    const int32_t id = h.add(def);
    BuffContext admission;
    admission.frontSkillId = 202;
    admission.boundSkill = 101;
    h.admit(id, admission);
    BuffContext event;
    event.skillId = binding ? 101 : 303;
    event.target = h.other;
    h.fire(TriggerPoint::AfterHit, event);
    h.world.setDrawPolicy(nullptr);
    World cloned = h.world.clone();
    ByteBuffer bytes;
    h.world.serialize(bytes);
    bytes.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(bytes));
    for (World* world : {&cloned, &restored})
    {
        CHECK(world->hash() == h.world.hash());
        ByteBuffer roundtrip;
        world->serialize(roundtrip);
        REQUIRE(roundtrip.len() == bytes.len());
        CHECK(std::memcmp(roundtrip.data(), bytes.data(), bytes.len()) == 0);
    }
    for (int step = 0; step < 4; ++step)
    {
        for (World* world : {&h.world, &cloned, &restored})
        {
            BuffContext use = event;
            if (step == 1)
                use.skillId = binding ? 999 : 404;
            if (step == 2)
            {
                use.target = {};
                use.skillId = binding ? 101 : -1;
            }
            if (step == 3)
            {
                BuffContext refresh;
                refresh.frontSkillId = 909;
                refresh.boundSkill = 808;
                refresh.skillId = 707;
                buff::rules::admit(*world, h.self, id, refresh);
            }
            else
                buff::rules::fire(*world, h.self, TriggerPoint::AfterHit, use);
            tick(*world);
            CHECK(fact(*world, h.self, id).frontSkillId == 202);
            CHECK(fact(*world, h.self, id).boundSkill == (binding ? 101 : -1));
            CHECK(fact(*world, h.self, id).skillId == (binding ? 101 : step >= 2 ? -1 : use.skillId));
            CHECK(fact(*world, h.self, id).eventTarget == h.other);
        }
        CHECK(cloned.hash() == h.world.hash());
        CHECK(restored.hash() == h.world.hash());
        CHECK(hashCanonical(cloned.ecs().singleton<RngState>()) == hashCanonical(h.world.ecs().singleton<RngState>()));
        CHECK(hashCanonical(restored.ecs().singleton<RngState>()) == hashCanonical(h.world.ecs().singleton<RngState>()));
    }
}
