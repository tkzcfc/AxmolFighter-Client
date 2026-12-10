#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/conf/battle/SkillDef.h"
#include "mugen/core/serialize/Hash.h"

#include <array>
#include <cstring>

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 冷却与技能簿均为受控合成输入，不声称来自自然装配或施法。
SkillRuntime cooldownInput(int32_t id, int32_t slot, Fixed remaining, Fixed maximum, bool timing = false)
{
    SkillRuntime value;
    value.configId = id;
    value.slot = slot;
    value.cd = remaining;
    value.coldMaxTime = maximum;
    value.timing = timing;
    return value;
}

// 观察身份时复制值，不能把池内引用带过准入、事件或整帧。
BuffInstance cooldownFact(World& world, Entity entity, int32_t id)
{
    const auto* instance = findBuff(world, entity, id);
    REQUIRE(instance != nullptr);
    return *instance;
}

// 打乱运行下标，并让一个条目具有就绪首段和另一个模式的后段。
void seedPredicateBook(Harness& h)
{
    auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
    book.entries = {{SkillEntryKind::Hotbar, 9}, {SkillEntryKind::Command, 11012},
                    {SkillEntryKind::Hotbar, 2}, basicActionKey(conf::EnumBasicAction::Attack),
                    {SkillEntryKind::Hotbar, 1}, {SkillEntryKind::Hotbar, 3},
                    {SkillEntryKind::Hotbar, 7}, {SkillEntryKind::Command, 99999}};
    book.skills = {cooldownInput(920001, 6, "900"_fx, "9000"_fx, true),
                   cooldownInput(920002, 2, "0"_fx, "3000"_fx, true),
                   cooldownInput(920003, 4, "0"_fx, "4000"_fx),
                   cooldownInput(920004, 5, "-1"_fx, "5000"_fx, true),
                   cooldownInput(920005, 2, "1"_fx, "6000"_fx),
                   cooldownInput(920006, 0, "0"_fx, "7000"_fx),
                   cooldownInput(920007, 1, "800"_fx, "8000"_fx, true),
                   cooldownInput(920008, 7, "0"_fx, "9000"_fx),
                   cooldownInput(920009, 3, "700"_fx, "10000"_fx, true)};
    book.skills[4].mode = 2;
    book.skills[4].link = 3;
    book.skills[4].step = 2;
    book.skills[4].stepCount = 2;
}
}  // namespace

TEST_CASE("buff cooldown/predicate: AddBaseRatio uses raw normal and PvP bases and preserves application state")
{
    bool pvp = false;
    SUBCASE("normal raw cdMs differs from the modified recharge maximum") {}
    SUBCASE("PvP raw pvpCdMs differs from both normal and modified recharge values") { pvp = true; }

    for (const Fixed ratio : {"-0.5"_fx, "0"_fx, "0.25"_fx})
    {
        INFO("synthetic ratio=" << ratio.raw << " pvp=" << pvp);
        Harness h;
        WorldSetup setup;
        setup.seed = 31;
        setup.aiEnabled = false;
        setup.pvp = pvp;
        REQUIRE(h.world.init(setup));
        h.world.setDrawPolicy(&h.policy);
        h.self = spawnActor(h.world, 1, 2, 4);
        h.other = spawnActor(h.world, 4, 4, 2);
        CHECK(h.world.setup().pvp == pvp);

        const auto& rows = conf::Config::instance().table<SkillDef>();
        REQUIRE_FALSE(rows.empty());
        const int32_t skillId = rows.front().id;
        test::ScopedConfigOverride skill(conf::Config::instance().get<SkillDef>(skillId));
        skill.value().cdMs = 8000;
        skill.value().pvpCdMs = 12000;
        {
            auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
            book.entries = {{SkillEntryKind::Hotbar, 8}, {SkillEntryKind::Command, 11012}};
            book.skills = {cooldownInput(skillId, 1, "1000"_fx, "3000"_fx),
                           cooldownInput(skillId, 0, "1000"_fx, "19000"_fx, true),
                           cooldownInput(skillId, 0, "0"_fx, "7000"_fx)};
            book.skills[0].releaseCount = 2;
            book.skills[0].releaseMax = 3;
            book.skills[1].releaseCount = 0;
        }
        const auto before = h.world.ecs().get<SkillBookComponent>(h.self).skills;
        auto def = makeBuff(nextBuffId());
        BuffOp op;
        op.kind = BuffOpKind::Cooldown;
        op.cdTarget = CdTarget::All;
        op.cdMode = CdMode::AddBaseRatio;
        op.value = constVal(ratio);
        def.onEnter = {resourceOp(ResourceId::Anger, constVal("1"_fx)), op};
        const int32_t id = h.add(def);
        h.admit(id);
        REQUIRE(buff::rules::hasBuff(h.world, h.self, id));
        CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "1"_fx);
        const auto after = h.world.ecs().get<SkillBookComponent>(h.self).skills;
        REQUIRE(after.size() == before.size());
        const Fixed rawBase = pvp ? "12000"_fx : "8000"_fx;
        for (size_t i = 0; i < after.size(); ++i)
        {
            INFO("runtime=" << i);
            CHECK(after[i].cd == before[i].cd + rawBase * ratio);
            CHECK(after[i].coldMaxTime == before[i].coldMaxTime);
            CHECK(after[i].timing == before[i].timing);
            CHECK(after[i].releaseCount == before[i].releaseCount);
            CHECK(after[i].releaseMax == before[i].releaseMax);
        }
        if (ratio < Fixed{})
        {
            CHECK(after[0].cd < Fixed{});
            CHECK(after[1].cd < Fixed{});
            h.tickWorld();
            const auto continued = h.world.ecs().get<SkillBookComponent>(h.self).skills;
            // 非计时负值保留；已有单次计时则由普通整帧冷却流程完成。
            CHECK(continued[0].cd == after[0].cd);
            CHECK_FALSE(continued[0].timing);
            CHECK(continued[0].releaseCount == 2);
            CHECK(continued[0].releaseMax == 3);
            CHECK(continued[0].coldMaxTime == "3000"_fx);
            CHECK(continued[1].cd == Fixed{});
            CHECK_FALSE(continued[1].timing);
            CHECK(continued[1].releaseCount == 1);
            CHECK(continued[1].releaseMax == 1);
            CHECK(continued[1].coldMaxTime == "19000"_fx);
        }
    }

    // 旧 SetRatio 的正例必须继续覆盖当前周期最大值，而不是执行原始基数加法。
    Harness control;
    {
        auto& book = control.world.ecs().get<SkillBookComponent>(control.self);
        book.entries = {{SkillEntryKind::Hotbar, 1}};
        book.skills = {cooldownInput(920099, 0, "1000"_fx, "3000"_fx)};
    }
    auto overwrite = makeBuff(nextBuffId());
    BuffOp set;
    set.kind = BuffOpKind::Cooldown;
    set.cdTarget = CdTarget::All;
    set.cdMode = CdMode::SetRatio;
    set.value = constVal("0.5"_fx);
    overwrite.onEnter.push_back(set);
    control.admit(control.add(overwrite));
    const auto overwritten = control.world.ecs().get<SkillBookComponent>(control.self).skills[0];
    CHECK(overwritten.cd == "1500"_fx);
    CHECK(overwritten.coldMaxTime == "3000"_fx);
    CHECK_FALSE(overwritten.timing);
    CHECK(overwritten.releaseCount == 1);
}

TEST_CASE("buff cooldown/predicate: Demand prioritizes retained binding then accepted event then all config aliases")
{
    int scenario = 0;
    SUBCASE("positive binding selects every alias on Enter") {}
    SUBCASE("binding rejects a different event before accepting its own skill") { scenario = 1; }
    SUBCASE("public unbound merge retains binding ahead of a different accepted event") { scenario = 2; }
    SUBCASE("unbound accepted event selects every event config alias") { scenario = 3; }
    SUBCASE("unbound Enter ignores admission event and front and selects all") { scenario = 4; }
    SUBCASE("positive unresolved retained binding selects none") { scenario = 5; }
    SUBCASE("positive unresolved accepted event selects none") { scenario = 6; }
    SUBCASE("zero retained binding on Enter selects all") { scenario = 7; }
    SUBCASE("negative retained binding on Enter selects all") { scenario = 8; }
    SUBCASE("accepted zero event without retained binding selects all") { scenario = 9; }
    SUBCASE("accepted negative event without retained binding selects all") { scenario = 10; }

    Harness h;
    const auto& rows = conf::Config::instance().table<SkillDef>();
    REQUIRE(rows.size() >= 4);
    const std::array<int32_t, 4> ids{rows[0].id, rows[1].id, rows[2].id, rows[3].id};
    test::ScopedConfigOverride bound(conf::Config::instance().get<SkillDef>(ids[0]));
    test::ScopedConfigOverride eventSkill(conf::Config::instance().get<SkillDef>(ids[1]));
    test::ScopedConfigOverride front(conf::Config::instance().get<SkillDef>(ids[2]));
    bound.value().cdMs = eventSkill.value().cdMs = front.value().cdMs = 8000;
    {
        auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        book.entries = {{SkillEntryKind::Hotbar, 9}, {SkillEntryKind::Command, 11012},
                        {SkillEntryKind::Hotbar, 2}, basicActionKey(conf::EnumBasicAction::Attack),
                        {SkillEntryKind::Hotbar, 1}};
        book.skills = {cooldownInput(ids[1], 1, "4000"_fx, "15000"_fx),
                       cooldownInput(ids[0], 3, "4000"_fx, "11000"_fx, true),
                       cooldownInput(ids[2], 0, "4000"_fx, "12000"_fx),
                       cooldownInput(ids[0], 2, "4000"_fx, "13000"_fx),
                       cooldownInput(ids[0], 1, "4000"_fx, "14000"_fx),
                       cooldownInput(ids[1], 4, "4000"_fx, "16000"_fx, true)};
        book.skills[3].mode = 2;
        book.skills[4].link = 3;
        book.skills[4].step = 2;
        book.skills[4].stepCount = 2;
        book.skills[5].mode = 2;
    }
    const auto before = h.world.ecs().get<SkillBookComponent>(h.self).skills;
    const bool enters = scenario == 0 || scenario == 4 || scenario == 5 || scenario == 7 || scenario == 8;
    const bool binding = scenario <= 2 || scenario == 5 || scenario == 7 || scenario == 8;
    auto def = makeBuff(nextBuffId());
    def.admission.target = 1;
    def.admission.binding = binding ? 1 : 0;
    def.admission.resetType = 4;
    def.admission.maxStacks = 2;
    def.lifecycle.executeType = enters ? 1 : 3;
    def.activation.beginOn = TriggerPoint::AfterHit;
    def.activation.latchOn = 0;
    BuffOp op;
    op.kind = BuffOpKind::Cooldown;
    op.cdTarget = CdTarget::Demand;
    op.cdMode = CdMode::AddBaseRatio;
    op.value = constVal("-0.25"_fx);
    (enters ? def.onEnter : def.onBegin) = {resourceOp(ResourceId::Anger, constVal("1"_fx)), op};
    const int32_t initialId = h.add(def);
    int32_t currentId = initialId;
    if (scenario == 2)
    {
        auto unbound = def;
        unbound.id = nextBuffId();
        unbound.admission.binding = 0;
        currentId = h.add(unbound);
    }
    BuffContext admission;
    admission.applicator = h.other;
    admission.frontSkillId = ids[2];
    admission.boundSkill = scenario == 5 ? ids[3] : scenario == 7 ? 0 : scenario == 8 ? -1 : ids[0];
    admission.skillId = ids[1];
    h.admit(initialId, admission);
    const auto admitted = cooldownFact(h.world, h.self, initialId);
    CHECK(admitted.frontSkillId == ids[2]);
    CHECK(admitted.boundSkill == (binding ? admission.boundSkill : -1));
    CHECK(admitted.skillId == -1);
    if (!enters)
        CHECK(hashCanonical(h.world.ecs().get<SkillBookComponent>(h.self).skills) == hashCanonical(before));
    if (scenario == 2)
    {
        BuffContext refresh;
        refresh.frontSkillId = ids[1];
        refresh.boundSkill = ids[1];
        h.admit(currentId, refresh);
        const auto merged = cooldownFact(h.world, h.self, currentId);
        CHECK(merged.serial == admitted.serial);
        CHECK(merged.initialId == initialId);
        CHECK(merged.boundSkill == ids[0]);
        CHECK(merged.frontSkillId == ids[2]);
        CHECK(merged.skillId == -1);
        CHECK(merged.stacks == 2);
    }
    BuffContext event;
    event.target = h.other;
    event.skillId = scenario == 1 ? ids[0] : scenario == 6 ? ids[3] : scenario == 9 ? 0 : scenario == 10 ? -1 : ids[1];
    if (scenario == 1)
    {
        auto rejected = event;
        rejected.skillId = ids[1];
        h.fire(TriggerPoint::AfterHit, rejected);
        CHECK(hashCanonical(cooldownFact(h.world, h.self, currentId)) == hashCanonical(admitted));
        CHECK(hashCanonical(h.world.ecs().get<SkillBookComponent>(h.self).skills) == hashCanonical(before));
        CHECK(h.world.ecs().get<AngerComponent>(h.self).value == Fixed{});
    }
    if (!enters)
        h.fire(TriggerPoint::AfterHit, event);
    const auto observed = cooldownFact(h.world, h.self, currentId);
    CHECK(observed.frontSkillId == ids[2]);
    CHECK(observed.boundSkill == admitted.boundSkill);
    CHECK(observed.applicator == h.other);
    CHECK(observed.skillId == (enters ? -1 : event.skillId));
    CHECK(observed.eventTarget == (enters ? Entity{} : h.other));
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "1"_fx);

    std::vector<size_t> selected{1, 3, 4};
    if (scenario == 3) selected = {0, 5};
    if (scenario == 4 || scenario >= 7) selected = {0, 1, 2, 3, 4, 5};
    if (scenario == 5 || scenario == 6) selected.clear();
    const auto after = h.world.ecs().get<SkillBookComponent>(h.self).skills;
    REQUIRE(after.size() == before.size());
    for (size_t i = 0; i < after.size(); ++i)
    {
        INFO("runtime=" << i);
        const bool affected = std::find(selected.begin(), selected.end(), i) != selected.end();
        CHECK(after[i].cd == (affected ? "2000"_fx : "4000"_fx));
        CHECK(after[i].coldMaxTime == before[i].coldMaxTime);
        CHECK(after[i].timing == before[i].timing);
        CHECK(after[i].releaseCount == before[i].releaseCount);
        CHECK(after[i].releaseMax == before[i].releaseMax);
    }
}

TEST_CASE("buff cooldown/predicate: OnCooldown uses any selected typed hotbar runtime without a casting requirement")
{
    int scenario = 0;
    SUBCASE("15031451 codes 2 3 4 see a positive non-timing later variant with no active cast") {}
    SUBCASE("listed positive timing runtime is independent of an unlisted active cast") { scenario = 1; }
    SUBCASE("zero and negative listed runtimes exclude positive unlisted skills") { scenario = 2; }
    SUBCASE("15031453 operation code 16 selects positive non-timing Hotbar9") { scenario = 3; }
    SUBCASE("operation16 Hotbar9 does not select the positive Judge16 command wildcard") { scenario = 4; }
    Harness h;
    seedPredicateBook(h);
    Predicate pred;
    pred.kind = PredKind::Skill;
    pred.subKind = static_cast<int32_t>(SkillCheck::OnCooldown);
    pred.sourceId = 249;
    // 真实条件的目标含义，授予和运行数据保持合成；无需先重新打包配置。
    pred.targets = {{SkillEntryKind::Hotbar, 1}, {SkillEntryKind::Hotbar, 2}, {SkillEntryKind::Hotbar, 3}};
    if (scenario >= 3)
        pred.targets = {{SkillEntryKind::Hotbar, 9}};
    {
        auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        if (scenario == 1)
        {
            book.skills[4].cd = {};
            book.skills[2].cd = "2"_fx;
            book.skills[2].timing = true;
        }
        if (scenario == 2)
            book.skills[4].cd = {};
        if (scenario == 3)
            book.skills[5].cd = "3"_fx;
    }
    h.world.ecs().get<SkillCastComponent>(h.self).skill = scenario == 1 || scenario == 4 ? 6 : kNoSkill;
    auto def = makeBuff(nextBuffId());
    def.lifecycle.executeType = 3;
    def.activation.beginOn = TriggerPoint::AfterHit;
    auto gated = resourceOp(ResourceId::Anger, constVal("1"_fx));
    gated.when = pred;
    def.onBegin = {resourceOp(ResourceId::Ep, constVal("-1"_fx)), gated};
    const int32_t id = h.add(def);
    h.admit(id);
    REQUIRE(buff::rules::hasBuff(h.world, h.self, id));
    const Fixed epBefore = h.world.ecs().get<HealthComponent>(h.self).ep;
    BuffContext event;
    event.skillId = 920007;
    event.target = h.other;
    h.fire(TriggerPoint::AfterHit, event);
    CHECK(cooldownFact(h.world, h.self, id).skillId == event.skillId);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == epBefore - "1"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value ==
          (scenario == 0 || scenario == 1 || scenario == 3 ? "1"_fx : "0"_fx));
}

TEST_CASE("buff cooldown/predicate: OnCooldown command wildcard empty and raw-id controls use entry targets only")
{
    int scenario = 0;
    SUBCASE("Command0 matches a later positive non-timing command with no cast") {}
    SUBCASE("Command0 ignores positive hotbars when both command entries are nonpositive") { scenario = 1; }
    SUBCASE("empty targets are false despite a positive active cast and matching raw config ids") { scenario = 2; }
    SUBCASE("unlisted positive config id cannot override typed hotbar targets") { scenario = 3; }
    Harness h;
    seedPredicateBook(h);
    {
        auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        book.skills[6].cd = {};
        book.skills[7].cd = scenario == 0 ? "1"_fx : "-1"_fx;
        book.skills[7].mode = 2;
        book.skills[7].step = 2;
        if (scenario == 3)
            book.skills[4].cd = {};
    }
    h.world.ecs().get<SkillCastComponent>(h.self).skill = scenario >= 2 ? 0 : kNoSkill;
    Predicate pred;
    pred.kind = PredKind::Skill;
    pred.subKind = static_cast<int32_t>(SkillCheck::OnCooldown);
    pred.sourceId = 249;
    pred.targets = {{SkillEntryKind::Command, 0}};
    if (scenario == 2)
        pred.targets.clear();
    if (scenario == 3)
        pred.targets = {{SkillEntryKind::Hotbar, 1}, {SkillEntryKind::Hotbar, 2}, {SkillEntryKind::Hotbar, 3}};
    if (scenario >= 2)
    {
        pred.id = 920001;
        pred.ids = {920001};
    }
    auto def = makeBuff(nextBuffId());
    def.lifecycle.executeType = 3;
    def.activation.beginOn = TriggerPoint::AfterHit;
    auto gated = resourceOp(ResourceId::Anger, constVal("1"_fx));
    gated.when = pred;
    def.onBegin = {resourceOp(ResourceId::Ep, constVal("-1"_fx)), gated};
    const int32_t id = h.add(def);
    h.admit(id);
    REQUIRE(buff::rules::hasBuff(h.world, h.self, id));
    const Fixed epBefore = h.world.ecs().get<HealthComponent>(h.self).ep;
    BuffContext event;
    event.skillId = 920001;
    h.fire(TriggerPoint::AfterHit, event);
    CHECK(cooldownFact(h.world, h.self, id).skillId == 920001);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == epBefore - "1"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == (scenario == 0 ? "1"_fx : "0"_fx));
}

TEST_CASE("buff cooldown/predicate: public bound event and cooldown state survives clone bytes and identical World continuation")
{
    Harness h;
    const auto& rows = conf::Config::instance().table<SkillDef>();
    REQUIRE(rows.size() >= 3);
    const std::array<int32_t, 3> ids{rows[0].id, rows[1].id, rows[2].id};
    test::ScopedConfigOverride bound(conf::Config::instance().get<SkillDef>(ids[0]));
    test::ScopedConfigOverride other(conf::Config::instance().get<SkillDef>(ids[1]));
    bound.value().cdMs = 8000;
    other.value().cdMs = 16000;
    {
        auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        book.entries = {{SkillEntryKind::Hotbar, 9}, {SkillEntryKind::Command, 11012}};
        book.skills = {cooldownInput(ids[1], 0, "6000"_fx, "17000"_fx, true),
                       cooldownInput(ids[0], 1, "3500"_fx, "19000"_fx),
                       cooldownInput(ids[0], 0, "3500"_fx, "21000"_fx)};
        book.skills[1].releaseCount = 2;
        book.skills[1].releaseMax = 3;
        book.skills[2].mode = 2;
        book.skills[2].step = 2;
    }
    // 合成授予通过公开合并保留绑定，再接受不同技能事件；不写实例身份字段。
    auto initial = makeBuff(nextBuffId());
    initial.admission.binding = 1;
    initial.admission.resetType = 4;
    initial.admission.maxStacks = 2;
    initial.lifecycle.executeType = 3;
    initial.activation.beginOn = TriggerPoint::AfterHit;
    initial.activation.latchOn = 0;
    BuffOp adjust;
    adjust.kind = BuffOpKind::Cooldown;
    adjust.cdTarget = CdTarget::Demand;
    adjust.cdMode = CdMode::AddBaseRatio;
    adjust.value = constVal("-0.125"_fx);
    auto gated = resourceOp(ResourceId::Anger, constVal("1"_fx));
    gated.when.kind = PredKind::Skill;
    gated.when.subKind = static_cast<int32_t>(SkillCheck::OnCooldown);
    gated.when.sourceId = 249;
    gated.when.targets = {{SkillEntryKind::Command, 0}};
    initial.onBegin = {adjust, gated};
    auto unbound = initial;
    unbound.id = nextBuffId();
    unbound.admission.binding = 0;
    const int32_t initialId = h.add(initial);
    const int32_t id = h.add(unbound);
    auto randomGrant = makeBuff(nextBuffId());
    randomGrant.admission.subType = -1;
    randomGrant.admission.probability = "50"_fx;
    randomGrant.onEnter.push_back(resourceOp(ResourceId::Mp, constVal("-1"_fx)));
    const int32_t randomGrantId = h.add(randomGrant);
    BuffContext admission;
    admission.applicator = h.other;
    admission.frontSkillId = ids[2];
    admission.boundSkill = ids[0];
    h.admit(initialId, admission);
    h.admit(id);
    BuffContext accepted;
    accepted.skillId = ids[1];
    accepted.target = h.other;
    h.fire(TriggerPoint::AfterHit, accepted);
    const auto saved = cooldownFact(h.world, h.self, id);
    CHECK(saved.initialId == initialId);
    CHECK(saved.frontSkillId == ids[2]);
    CHECK(saved.boundSkill == ids[0]);
    CHECK(saved.skillId == ids[1]);
    CHECK(saved.eventTarget == h.other);
    CHECK(saved.stacks == 2);
    CHECK(h.world.ecs().get<SkillBookComponent>(h.self).skills[0].cd == "6000"_fx);
    CHECK(h.world.ecs().get<SkillBookComponent>(h.self).skills[1].cd == "2500"_fx);
    CHECK(h.world.ecs().get<SkillBookComponent>(h.self).skills[2].cd == "2500"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "1"_fx);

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
    const uint64_t rngBefore = hashCanonical(h.world.ecs().singleton<RngState>());
    for (int step = 0; step < 4; ++step)
    {
        FrameInput input;
        input.frame = h.world.frame() + 1;
        for (World* world : {&h.world, &cloned, &restored})
        {
            buff::rules::admit(*world, h.self, randomGrantId);
            BuffContext event = accepted;
            event.skillId = step == 0 ? ids[1] : step == 1 ? 0 : step == 2 ? ids[0] : -1;
            buff::rules::fire(*world, h.self, TriggerPoint::AfterHit, event);
            world->tick(input);
            const auto fact = cooldownFact(*world, h.self, id);
            CHECK(fact.serial == saved.serial);
            CHECK(fact.frontSkillId == ids[2]);
            CHECK(fact.boundSkill == ids[0]);
            CHECK(fact.skillId == event.skillId);
            CHECK(fact.eventTarget == h.other);
            CHECK(world->frame() == input.frame);
            const auto skills = world->ecs().get<SkillBookComponent>(h.self).skills;
            CHECK(skills[1].cd == Fixed::fromInt(1500 - step * 1000));
            CHECK(skills[2].cd == skills[1].cd);
            CHECK_FALSE(skills[1].timing);
            CHECK(skills[1].coldMaxTime == "19000"_fx);
            CHECK(skills[1].releaseCount == 2);
            CHECK(skills[1].releaseMax == 3);
            CHECK(world->ecs().get<AngerComponent>(h.self).value == (step == 0 ? "2"_fx : "3"_fx));
        }
        CHECK(cloned.hash() == h.world.hash());
        CHECK(restored.hash() == h.world.hash());
        CHECK(hashCanonical(cloned.ecs().singleton<RngState>()) == hashCanonical(h.world.ecs().singleton<RngState>()));
        CHECK(hashCanonical(restored.ecs().singleton<RngState>()) == hashCanonical(h.world.ecs().singleton<RngState>()));
    }
    CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) != rngBefore);
}
