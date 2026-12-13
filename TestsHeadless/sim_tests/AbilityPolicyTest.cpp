#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/base/Rng.h"

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 显式授予隔离的合成配置；不推断真实游戏的授予入口或角色组顺序。
AbilityDef policyAbility(TriggerPoint point, int32_t hpCost)
{
    AbilityDef def;
    def.id = buff_test::nextAbilityId();
    def.ruleId = def.id;
    def.events = {point};
    def.probability = "100"_fx;
    def.intervalSec = "-1"_fx;
    def.pvpSetting = 1;
    def.presentation.spineId = -1;
    def.presentation.spineInterval = -1;
    if (hpCost != 0)
        def.ops.push_back(buff_test::resourceOp(ResourceId::Hp, buff_test::constVal(Fixed::fromInt(-hpCost))));
    return def;
}

// 观察值必须拷贝；任何分派或准入后重新查询，避免保留容器引用。
AbilityInstance abilityFact(const World& world, Entity holder, int32_t id)
{
    REQUIRE(world.ecs().alive(holder));
    const auto& rows = world.ecs().get<AbilityListComponent>(holder).instances;
    const auto found = std::find_if(rows.begin(), rows.end(), [id](const AbilityInstance& row) { return row.id == id; });
    REQUIRE(found != rows.end());
    return *found;
}

// 数量与序号共同区分刷新和真正的新实例。
size_t abilityCount(const World& world, Entity holder, int32_t id)
{
    REQUIRE(world.ecs().alive(holder));
    const auto& rows = world.ecs().get<AbilityListComponent>(holder).instances;
    return static_cast<size_t>(std::count_if(rows.begin(), rows.end(), [id](const AbilityInstance& row) { return row.id == id; }));
}

// 资源结果来自统一 HP 入口，不用事件队列在帧末之后计数。
Fixed hp(const World& world, Entity entity)
{
    REQUIRE(world.ecs().alive(entity));
    return world.ecs().get<HealthComponent>(entity).hp;
}

// 绑定使用现有正技能身份，合成配置在注册后保持不变。
int32_t skillId(size_t index)
{
    const auto& rows = conf::Config::instance().table<SkillDef>();
    REQUIRE(rows.size() > index);
    REQUIRE(rows[index].id > 0);
    return rows[index].id;
}

// 与现有降级结果相同的绑定 Buff 放置操作。
BuffOp applyBuff(int32_t id, ApplyTo to)
{
    BuffOp op;
    op.kind = BuffOpKind::Apply;
    op.to = to;
    op.ids = {id};
    return op;
}
}  // namespace

TEST_CASE("ability policy: admission resolves one PvP hop before id dedup and preserves duplicate subtype instances")
{
    buff_test::loadAssets();
    buff_test::AbilityDefGuard definitions;
    auto rejected = policyAbility(TriggerPoint::InitAbility, 2);
    rejected.pvpSetting = 0;
    const auto kept = policyAbility(TriggerPoint::InitAbility, 3);
    auto peer = policyAbility(TriggerPoint::InitAbility, 5);
    peer.ruleId = kept.ruleId;
    peer.subType = kept.subType;
    const auto tail = policyAbility(TriggerPoint::InitAbility, 7);
    auto replacement = policyAbility(TriggerPoint::InitAbility, 11);
    replacement.pvpSetting = tail.id;
    auto alias = policyAbility(TriggerPoint::InitAbility, 13);
    alias.pvpSetting = replacement.id;
    auto secondAlias = policyAbility(TriggerPoint::InitAbility, 17);
    secondAlias.pvpSetting = replacement.id;
    auto duplicates = policyAbility(TriggerPoint::InitAbility, 19);
    duplicates.subType = -1;
    for (const auto& def : {rejected, kept, peer, tail, replacement, alias, secondAlias, duplicates})
        definitions.add(def);

    for (const bool pvp : {false, true})
    {
        INFO("pvp=" << pvp);
        WorldSetup setup;
        setup.seed = 31;
        setup.aiEnabled = false;
        setup.pvp = pvp;
        World world;
        REQUIRE(world.init(setup));
        CHECK(world.setup().pvp == pvp);
        const Entity holder = buff_test::spawnActor(world, 1, 2, 4);
        const Entity applicator = buff_test::spawnActor(world, 4, 4, 2);
        Fixed expectedHp = hp(world, holder);

        buff::rules::admitAbility(world, holder, rejected.id, applicator);
        CHECK(abilityCount(world, holder, rejected.id) == (pvp ? 0u : 1u));
        if (!pvp)
            expectedHp -= "2"_fx;
        CHECK(hp(world, holder) == expectedHp);

        buff::rules::admitAbility(world, holder, kept.id, applicator);
        expectedHp -= "3"_fx;
        const auto first = abilityFact(world, holder, kept.id);
        CHECK(first.serial != 0);
        CHECK(first.applicator == applicator);
        CHECK(first.active);
        CHECK(hp(world, holder) == expectedHp);
        buff::rules::admitAbility(world, holder, kept.id, applicator);
        CHECK(abilityCount(world, holder, kept.id) == 1);
        CHECK(abilityFact(world, holder, kept.id).serial == first.serial);
        CHECK(hp(world, holder) == expectedHp);

        buff::rules::admitAbility(world, holder, peer.id, applicator);
        expectedHp -= "5"_fx;
        CHECK(abilityCount(world, holder, kept.id) == 1);
        CHECK(abilityCount(world, holder, peer.id) == 1);
        CHECK(abilityFact(world, holder, peer.id).serial != first.serial);
        CHECK(hp(world, holder) == expectedHp);

        buff::rules::admitAbility(world, holder, alias.id, applicator);
        const int32_t resolved = pvp ? replacement.id : alias.id;
        expectedHp -= pvp ? "11"_fx : "13"_fx;
        const auto selected = abilityFact(world, holder, resolved);
        CHECK(selected.active);
        CHECK(selected.applicator == applicator);
        CHECK(abilityCount(world, holder, tail.id) == 0);
        CHECK(abilityCount(world, holder, alias.id) == (pvp ? 0u : 1u));
        CHECK(hp(world, holder) == expectedHp);
        buff::rules::admitAbility(world, holder, alias.id, applicator);
        CHECK(abilityFact(world, holder, resolved).serial == selected.serial);
        CHECK(hp(world, holder) == expectedHp);
        buff::rules::admitAbility(world, holder, secondAlias.id, applicator);
        if (!pvp)
            expectedHp -= "17"_fx;
        CHECK(abilityCount(world, holder, replacement.id) == (pvp ? 1u : 0u));
        CHECK(abilityCount(world, holder, secondAlias.id) == (pvp ? 0u : 1u));
        CHECK(abilityFact(world, holder, resolved).serial == selected.serial);
        CHECK(hp(world, holder) == expectedHp);

        buff::rules::admitAbility(world, holder, duplicates.id, applicator);
        buff::rules::admitAbility(world, holder, duplicates.id, applicator);
        expectedHp -= "38"_fx;
        CHECK(abilityCount(world, holder, duplicates.id) == 2);
        std::vector<uint32_t> serials;
        for (const auto& row : world.ecs().get<AbilityListComponent>(holder).instances)
            if (row.id == duplicates.id)
            {
                CHECK(row.active);
                serials.push_back(row.serial);
            }
        REQUIRE(serials.size() == 2);
        CHECK(serials[0] != serials[1]);
        CHECK(hp(world, holder) == expectedHp);
        CHECK(hp(world, applicator) == "10000"_fx);
    }
}

TEST_CASE("ability policy: INIT is new only and binding refresh retains nil while neutral events bypass binding")
{
    buff_test::Harness h;
    const int32_t firstSkill = skillId(0);
    const int32_t secondSkill = skillId(1);
    REQUIRE(firstSkill != secondSkill);
    auto def = policyAbility(TriggerPoint::InitAbility, 3);
    def.events = {TriggerPoint::InitAbility, TriggerPoint::AfterHit, TriggerPoint::GetUp};
    def.bindSkillType = 1;
    const int32_t id = h.addAbility(def);
    Fixed expectedHp = hp(h.world, h.self);

    buff::rules::admitAbility(h.world, h.self, id, h.other, firstSkill);
    expectedHp -= "3"_fx;
    const auto initial = abilityFact(h.world, h.self, id);
    CHECK(initial.active);
    CHECK(initial.boundSkill == firstSkill);
    CHECK(initial.target == Entity{});
    CHECK(initial.applicator == h.other);
    CHECK(hp(h.world, h.self) == expectedHp);
    // 公开入口能证明 INIT 与绑定后的中性触发；INIT 内的绑定写入时刻没有独立观察钩子。
    buff::rules::fireAbility(h.world, h.self, id, TriggerPoint::GetUp);
    expectedHp -= "3"_fx;
    CHECK(hp(h.world, h.self) == expectedHp);
    buff::rules::admitAbility(h.world, h.self, id, h.other);
    CHECK(abilityFact(h.world, h.self, id).boundSkill == firstSkill);
    CHECK(abilityFact(h.world, h.self, id).serial == initial.serial);
    CHECK(hp(h.world, h.self) == expectedHp);
    buff::rules::admitAbility(h.world, h.self, id, h.other, secondSkill);
    CHECK(abilityCount(h.world, h.self, id) == 1);
    CHECK(abilityFact(h.world, h.self, id).boundSkill == secondSkill);
    CHECK(abilityFact(h.world, h.self, id).serial == initial.serial);
    CHECK(hp(h.world, h.self) == expectedHp);
    buff::rules::admitAbility(h.world, h.self, id, h.other);
    CHECK(abilityFact(h.world, h.self, id).boundSkill == secondSkill);
    CHECK(hp(h.world, h.self) == expectedHp);

    BuffContext event;
    event.target = h.other;
    event.skillId = firstSkill;
    h.fire(TriggerPoint::AfterHit, event);
    CHECK(hp(h.world, h.self) == expectedHp);
    CHECK(abilityFact(h.world, h.self, id).target == h.other);
    event.skillId = secondSkill;
    h.fire(TriggerPoint::AfterHit, event);
    expectedHp -= "3"_fx;
    CHECK(hp(h.world, h.self) == expectedHp);
    buff::rules::fireAbility(h.world, h.self, id, TriggerPoint::AfterHit);
    expectedHp -= "3"_fx;
    CHECK(hp(h.world, h.self) == expectedHp);
    CHECK(abilityFact(h.world, h.self, id).target == Entity{});
    h.fire(TriggerPoint::GetUp);
    expectedHp -= "3"_fx;
    CHECK(hp(h.world, h.self) == expectedHp);
    CHECK(abilityFact(h.world, h.self, id).boundSkill == secondSkill);

    for (const int32_t bindingType : {0, 2})
    {
        auto unbound = policyAbility(TriggerPoint::InitAbility, 5);
        unbound.bindSkillType = bindingType;
        const int32_t unboundId = h.addAbility(unbound);
        buff::rules::admitAbility(h.world, h.self, unboundId, h.other, firstSkill);
        expectedHp -= "5"_fx;
        const auto admitted = abilityFact(h.world, h.self, unboundId);
        CHECK(admitted.active);
        CHECK(admitted.boundSkill == -1);
        CHECK(hp(h.world, h.self) == expectedHp);
        buff::rules::admitAbility(h.world, h.self, unboundId, h.other, secondSkill);
        CHECK(abilityCount(h.world, h.self, unboundId) == 1);
        CHECK(abilityFact(h.world, h.self, unboundId).serial == admitted.serial);
        CHECK(abilityFact(h.world, h.self, unboundId).boundSkill == -1);
        CHECK(hp(h.world, h.self) == expectedHp);
    }
}

TEST_CASE("ability policy: AfterHit samples new abilities after the ordinary Buff callbacks")
{
    buff_test::Harness h;
    const int32_t abilityId = h.addAbility(policyAbility(TriggerPoint::AfterHit, 3));
    auto child = buff_test::makeBuff(buff_test::nextBuffId());
    child.lifecycle.executeType = 3;
    child.activation.beginOn = TriggerPoint::AfterHit;
    child.onBegin = {buff_test::resourceOp(ResourceId::Hp, buff_test::constVal("-7"_fx))};
    const int32_t childId = h.add(child);
    BuffOp grant;
    grant.kind = BuffOpKind::Ability;
    grant.i0 = abilityId;
    auto parent = buff_test::makeBuff(buff_test::nextBuffId());
    parent.lifecycle.executeType = 3;
    parent.activation.beginOn = TriggerPoint::AfterHit;
    parent.activation.oneShot = true;
    parent.onBegin = {applyBuff(childId, ApplyTo::Self), grant};
    h.admit(h.add(parent));

    // 两个实例由同一次 Begin 创建。嵌套 AddBuff 的目标是自身，外层命中目标仍是对手。
    BuffContext hit;
    hit.target = h.other;
    h.fire(TriggerPoint::AfterHit, hit);
    REQUIRE(buff_test::findBuff(h.world, h.self, childId) != nullptr);
    CHECK_FALSE(buff_test::findBuff(h.world, h.self, childId)->active);
    const auto first = abilityFact(h.world, h.self, abilityId);
    CHECK(first.active);
    CHECK(first.target == h.other);
    REQUIRE(h.world.ecs().singleton<EventQueue<HpEvent>>().items.size() == 1);
    CHECK(h.world.ecs().singleton<EventQueue<HpEvent>>().items[0].delta == "-3"_fx);
    CHECK(h.world.buffChain().depth == 0);
    CHECK(h.world.buffChain().seen.empty());

    h.fire(TriggerPoint::AfterHit, hit);
    const auto& events = h.world.ecs().singleton<EventQueue<HpEvent>>().items;
    REQUIRE(events.size() == 3);
    CHECK(events[1].delta == "-7"_fx);
    CHECK(events[2].delta == "-3"_fx);
    CHECK(abilityFact(h.world, h.self, abilityId).serial == first.serial);
    CHECK(h.world.buffChain().depth == 0);
    CHECK(h.world.buffChain().seen.empty());
}

TEST_CASE("ability policy: active same rule priorities stop abort and keep equals with stop call target Buff cleanup")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    const Entity stopTarget = buff_test::spawnActor(h.world, 4, 4, 2);
    auto selfChild = buff_test::makeBuff(buff_test::nextBuffId());
    selfChild.admission.target = 1;
    auto targetChild = buff_test::makeBuff(buff_test::nextBuffId());
    targetChild.admission.target = 1;
    const auto unrelatedChild = buff_test::makeBuff(buff_test::nextBuffId());
    const int32_t selfBuff = h.add(selfChild);
    const int32_t targetBuff = h.add(targetChild);
    const int32_t unrelatedBuff = h.add(unrelatedChild);
    auto low = policyAbility(TriggerPoint::AfterHit, 3);
    low.priority = 1;
    low.cd = kLogicDtMs / "1000"_fx;
    low.ops.push_back(applyBuff(selfBuff, ApplyTo::Self));
    low.ops.push_back(applyBuff(targetBuff, ApplyTo::EventTarget));
    auto high = policyAbility(TriggerPoint::BeforeHit, 5);
    high.ruleId = low.ruleId;
    high.priority = 2;
    high.cd = "10"_fx;
    auto equal = policyAbility(TriggerPoint::AfterToBeHit, 7);
    equal.ruleId = low.ruleId;
    equal.priority = high.priority;
    equal.cd = "5"_fx;
    auto inactive = policyAbility(TriggerPoint::GetUp, 13);
    inactive.ruleId = low.ruleId;
    inactive.priority = 99;
    auto unrelated = policyAbility(TriggerPoint::BeforeCrazy, 11);
    unrelated.priority = 100;
    unrelated.cd = "10"_fx;
    for (const auto& def : {low, high, equal, inactive, unrelated})
    {
        h.addAbility(def);
        buff::rules::admitAbility(h.world, h.self, def.id, h.other);
        CHECK_FALSE(abilityFact(h.world, h.self, def.id).active);
    }
    const auto lowInitial = abilityFact(h.world, h.self, low.id);
    const auto highInitial = abilityFact(h.world, h.self, high.id);
    Fixed expectedHp = hp(h.world, h.self);
    h.fire(TriggerPoint::BeforeCrazy);
    expectedHp -= "11"_fx;
    CHECK(abilityFact(h.world, h.self, unrelated.id).active);
    CHECK(hp(h.world, h.self) == expectedHp);
    BuffContext event;
    event.target = h.other;
    h.fire(TriggerPoint::AfterHit, event);
    expectedHp -= "3"_fx;
    CHECK(hp(h.world, h.self) == expectedHp);
    CHECK(abilityFact(h.world, h.self, low.id).active);
    CHECK(abilityFact(h.world, h.self, low.id).cdLeft == low.cd);
    CHECK_FALSE(abilityFact(h.world, h.self, inactive.id).active);
    REQUIRE(buff::rules::hasBuff(h.world, h.self, selfBuff));
    REQUIRE(buff::rules::hasBuff(h.world, h.other, targetBuff));
    h.tickWorld();
    REQUIRE(abilityFact(h.world, h.self, low.id).cdLeft == Fixed{});
    h.admitTo(stopTarget, targetBuff);
    h.admitTo(stopTarget, unrelatedBuff);
    REQUIRE(buff::rules::hasBuff(h.world, stopTarget, targetBuff));
    REQUIRE(buff::rules::hasBuff(h.world, stopTarget, unrelatedBuff));

    event.target = stopTarget;
    h.fire(TriggerPoint::BeforeHit, event);
    expectedHp -= "5"_fx;
    CHECK(hp(h.world, h.self) == expectedHp);
    CHECK_FALSE(abilityFact(h.world, h.self, low.id).active);
    CHECK(abilityFact(h.world, h.self, low.id).serial == lowInitial.serial);
    CHECK(abilityFact(h.world, h.self, high.id).serial == highInitial.serial);
    CHECK(abilityFact(h.world, h.self, high.id).active);
    CHECK(abilityFact(h.world, h.self, high.id).cdLeft == high.cd);
    CHECK(abilityFact(h.world, h.self, unrelated.id).active);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, selfBuff));
    CHECK_FALSE(buff::rules::hasBuff(h.world, stopTarget, targetBuff));
    CHECK(buff::rules::hasBuff(h.world, h.other, targetBuff));
    CHECK(buff::rules::hasBuff(h.world, stopTarget, unrelatedBuff));
    // 这里只观察配置 Buff 清理；根特效归属、回收与后继不在此用例内。
    World expectedRng = h.world.clone();
    (void)rng::draw(expectedRng, rng::DrawKind::AbilityProb);
    h.fire(TriggerPoint::AfterHit, event);
    CHECK(hp(h.world, h.self) == expectedHp);
    CHECK_FALSE(abilityFact(h.world, h.self, low.id).active);
    CHECK(abilityFact(h.world, h.self, low.id).target == stopTarget);
    CHECK(abilityFact(h.world, h.self, low.id).cdLeft == Fixed{});
    CHECK(abilityFact(h.world, h.self, low.id).serial == lowInitial.serial);
    CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == hashCanonical(expectedRng.ecs().singleton<RngState>()));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, selfBuff));
    CHECK_FALSE(buff::rules::hasBuff(h.world, stopTarget, targetBuff));

    h.fire(TriggerPoint::AfterToBeHit, event);
    expectedHp -= "7"_fx;
    CHECK(hp(h.world, h.self) == expectedHp);
    CHECK(abilityFact(h.world, h.self, equal.id).active);
    CHECK(abilityFact(h.world, h.self, equal.id).cdLeft == equal.cd);
    CHECK(abilityFact(h.world, h.self, high.id).active);
    CHECK(abilityFact(h.world, h.self, high.id).cdLeft == high.cd);
    CHECK(abilityFact(h.world, h.self, unrelated.id).active);
    CHECK_FALSE(abilityFact(h.world, h.self, inactive.id).active);
    CHECK(hp(h.world, h.other) == "10000"_fx);
    CHECK(hp(h.world, stopTarget) == "10000"_fx);
}

TEST_CASE("ability policy: member target and probability draw precede cooldown condition and binding rejection")
{
    for (const int32_t probability : {0, 37, 100})
    {
        INFO("probability=" << probability);
        buff_test::Harness h;
        h.world.setDrawPolicy(nullptr);
        auto def = policyAbility(TriggerPoint::AfterHit, 7);
        def.probability = Fixed::fromInt(probability);
        def.cd = "10"_fx;
        const int32_t id = h.addAbility(def);
        buff::rules::admitAbility(h.world, h.self, id, h.other);
        const auto admitted = abilityFact(h.world, h.self, id);
        REQUIRE(admitted.serial != 0);
        REQUIRE_FALSE(admitted.active);
        const Fixed beforeHp = hp(h.world, h.self);
        const auto beforeRng = hashCanonical(h.world.ecs().singleton<RngState>());
        BuffContext event;
        event.target = h.other;
        h.fire(TriggerPoint::BeforeHit, event);
        CHECK(abilityFact(h.world, h.self, id).target == Entity{});
        CHECK(hp(h.world, h.self) == beforeHp);
        CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == beforeRng);

        World expectedRng = h.world.clone();
        const Fixed draw = rng::draw(expectedRng, rng::DrawKind::AbilityProb);
        // 0 的闭区间端点也会通过；只用公开随机入口的返回值判定这一个概率边界。
        const bool accepted = draw <= def.probability;
        h.fire(TriggerPoint::AfterHit, event);
        CHECK(abilityFact(h.world, h.self, id).target == h.other);
        CHECK(abilityFact(h.world, h.self, id).serial == admitted.serial);
        CHECK(abilityFact(h.world, h.self, id).active == accepted);
        CHECK(abilityFact(h.world, h.self, id).cdLeft == (accepted ? def.cd : Fixed{}));
        CHECK(hp(h.world, h.self) == beforeHp - (accepted ? "7"_fx : Fixed{}));
        CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) != beforeRng);
        CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == hashCanonical(expectedRng.ecs().singleton<RngState>()));
        const auto retained = abilityFact(h.world, h.self, id);
        const auto retainedRng = hashCanonical(h.world.ecs().singleton<RngState>());
        const Fixed retainedHp = hp(h.world, h.self);
        event.target = h.self;
        h.fire(TriggerPoint::BeforeHit, event);
        CHECK(abilityFact(h.world, h.self, id).target == retained.target);
        CHECK(hp(h.world, h.self) == retainedHp);
        CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == retainedRng);
        CHECK(hp(h.world, h.other) == "10000"_fx);
    }

    for (const int32_t gate : {0, 1, 2, 3})
    {
        INFO("gate=" << gate << " (Combo, Crazy, binding, cooldown)");
        buff_test::Harness h;
        h.world.setDrawPolicy(nullptr);
        const Entity newTarget = buff_test::spawnActor(h.world, 4, 4, 2);
        const int32_t bound = skillId(0);
        const int32_t mismatch = skillId(1);
        REQUIRE(bound != mismatch);
        auto crazy = buff_test::makeBuff(buff_test::nextBuffId());
        BuffOp enterCrazy;
        enterCrazy.kind = BuffOpKind::EnterCrazy;
        crazy.onEnter = {enterCrazy};
        const int32_t crazyId = h.add(crazy);
        auto def = policyAbility(TriggerPoint::AfterHit, 7);
        def.cd = "10"_fx;
        if (gate == 0)
        {
            Predicate pred;
            pred.kind = PredKind::Misc;
            pred.subKind = static_cast<int32_t>(MiscCheck::ComboEval);
            pred.sourceId = 2;
            pred.hasMin = true;
            pred.min = "2"_fx;
            def.conditions = {pred};
            // 评价是受控输入；此处不声称覆盖连击生产者或目标评价的生产顺序。
            h.world.ecs().get<ComboMeterComponent>(h.self).count = 99;
            h.world.ecs().get<ComboMeterComponent>(h.other).grade = 9;
        }
        if (gate == 1)
        {
            Predicate pred;
            pred.kind = PredKind::HasFlag;
            pred.id = static_cast<int32_t>(BuffFlag::Crazy);
            pred.sourceId = 3;
            def.conditions = {pred};
            h.admitTo(h.other, crazyId);
            REQUIRE(h.world.ecs().get<SkillCastComponent>(h.other).crazy);
            REQUIRE_FALSE(h.world.ecs().get<SkillCastComponent>(h.self).crazy);
        }
        if (gate == 2)
            def.bindSkillType = 1;
        const int32_t id = h.addAbility(def);
        buff::rules::admitAbility(h.world, h.self, id, h.other, bound);
        BuffContext event;
        event.target = h.other;
        event.skillId = bound;
        Fixed beforeHp = hp(h.world, h.self);
        if (gate == 3)
        {
            h.fire(TriggerPoint::AfterHit, event);
            CHECK(hp(h.world, h.self) == beforeHp - "7"_fx);
            REQUIRE(abilityFact(h.world, h.self, id).cdLeft == def.cd);
            REQUIRE(abilityFact(h.world, h.self, id).active);
            beforeHp = hp(h.world, h.self);
        }
        const auto before = abilityFact(h.world, h.self, id);
        event.target = newTarget;
        if (gate == 2)
            event.skillId = mismatch;
        World expectedRng = h.world.clone();
        (void)rng::draw(expectedRng, rng::DrawKind::AbilityProb);
        h.fire(TriggerPoint::AfterHit, event);
        CHECK(abilityFact(h.world, h.self, id).target == newTarget);
        CHECK(abilityFact(h.world, h.self, id).serial == before.serial);
        CHECK(abilityFact(h.world, h.self, id).boundSkill == (gate == 2 ? bound : -1));
        CHECK(abilityFact(h.world, h.self, id).cdLeft == before.cdLeft);
        CHECK(abilityFact(h.world, h.self, id).active == before.active);
        CHECK(hp(h.world, h.self) == beforeHp);
        CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == hashCanonical(expectedRng.ecs().singleton<RngState>()));

        if (gate == 0)
            h.world.ecs().get<ComboMeterComponent>(h.self).grade = 2;
        if (gate == 1)
            h.admit(crazyId);
        if (gate == 2)
            event.skillId = bound;
        if (gate == 3)
        {
            h.setTickSeconds(10);
            h.tickBuff();
            REQUIRE(abilityFact(h.world, h.self, id).cdLeft == Fixed{});
        }
        event.target = h.other;
        expectedRng = h.world.clone();
        (void)rng::draw(expectedRng, rng::DrawKind::AbilityProb);
        h.fire(TriggerPoint::AfterHit, event);
        CHECK(hp(h.world, h.self) == beforeHp - "7"_fx);
        CHECK(abilityFact(h.world, h.self, id).active);
        CHECK(abilityFact(h.world, h.self, id).cdLeft == def.cd);
        CHECK(abilityFact(h.world, h.self, id).target == h.other);
        CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == hashCanonical(expectedRng.ecs().singleton<RngState>()));
        CHECK(hp(h.world, h.other) == "10000"_fx);
        CHECK(hp(h.world, newTarget) == "10000"_fx);
    }
}

TEST_CASE("ability policy: periodic execution needs positive interval and TIME membership and retains excess once per update")
{
    const Fixed seconds = kLogicDtMs / "1000"_fx;
    const Fixed period = seconds / "4"_fx;
    for (const int32_t mode : {0, 1, 2, 3})
    {
        INFO("mode=" << mode << " (TIME, no TIME, zero interval, negative interval)");
        buff_test::Harness h;
        h.world.setDrawPolicy(nullptr);
        auto def = policyAbility(TriggerPoint::GetUp, 5);
        if (mode != 1)
            def.events.push_back(TriggerPoint::AbilityTime);
        def.intervalSec = mode < 2 ? period : mode == 2 ? Fixed{} : "-1"_fx;
        def.bindSkillType = 1;
        const int32_t id = h.addAbility(def);
        const int32_t bound = skillId(0);
        buff::rules::admitAbility(h.world, h.self, id, h.other, bound);
        REQUIRE(abilityCount(h.world, h.self, id) == 1);
        CHECK(abilityFact(h.world, h.self, id).boundSkill == bound);
        Fixed expectedHp = hp(h.world, h.self);
        for (int32_t update = 1; update <= 2; ++update)
        {
            World expectedRng = h.world.clone();
            if (mode == 0)
                (void)rng::draw(expectedRng, rng::DrawKind::AbilityProb);
            h.tickWorld();
            if (mode == 0)
                expectedHp -= "5"_fx;
            CHECK(hp(h.world, h.self) == expectedHp);
            const auto observed = abilityFact(h.world, h.self, id);
            CHECK(observed.active == (mode == 0));
            CHECK(observed.boundSkill == bound);
            CHECK(observed.target == Entity{});
            CHECK(observed.cdLeft == Fixed{});
            CHECK(observed.elapsed == (mode < 2 ? (seconds - period) * Fixed::fromInt(update) : Fixed{}));
            if (mode < 2)
                CHECK(observed.elapsed > period);
            CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == hashCanonical(expectedRng.ecs().singleton<RngState>()));
        }
        World expectedRng = h.world.clone();
        (void)rng::draw(expectedRng, rng::DrawKind::AbilityProb);
        buff::rules::fireAbility(h.world, h.self, id, TriggerPoint::GetUp);
        expectedHp -= "5"_fx;
        CHECK(hp(h.world, h.self) == expectedHp);
        CHECK(abilityFact(h.world, h.self, id).active);
        CHECK(abilityFact(h.world, h.self, id).boundSkill == bound);
        CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == hashCanonical(expectedRng.ecs().singleton<RngState>()));

        if (mode == 0)
        {
            // 受控的持有者死亡事实只验证当前规范门控，不模拟显示采样或死亡生产者。
            const auto before = abilityFact(h.world, h.self, id);
            const auto beforeRng = hashCanonical(h.world.ecs().singleton<RngState>());
            h.world.ecs().get<HealthComponent>(h.self).dead = true;
            h.tickWorld();
            CHECK(hp(h.world, h.self) == expectedHp);
            CHECK(abilityFact(h.world, h.self, id).elapsed == before.elapsed);
            CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == beforeRng);
            h.world.ecs().get<HealthComponent>(h.self).dead = false;
            h.tickWorld();
            CHECK(hp(h.world, h.self) == expectedHp - "5"_fx);
            CHECK(abilityFact(h.world, h.self, id).elapsed == before.elapsed + seconds - period);
        }
        CHECK(hp(h.world, h.other) == "10000"_fx);
    }
}

TEST_CASE("ability policy: effect types distinguish holder placement target placement self reset and missing target cooldown")
{
    buff_test::loadAssets();
    const auto& rows = conf::Config::instance().table<EffectDef>();
    REQUIRE_FALSE(rows.empty());
    const auto original = rows.front();
    test::ScopedConfigOverride effect(conf::Config::instance().get<EffectDef>(original.id));
    EffectDef isolated;
    isolated.id = original.id;
    isolated.resSpineId = original.resSpineId;
    isolated.positionType = 2;
    isolated.relativePosition = {"7"_fx, Fixed{}, "5"_fx};
    isolated.orientationX = -1;
    isolated.autoRelease = 2;
    effect.value() = isolated;
    // 空时间轴隔离出生与放置；无碰撞、授予、后继或跨角色组顺序推断。
    for (const int32_t type : {1, 2, 3})
        for (const int32_t targetKind : {0, 1, 2})
        {
            INFO("type=" << type << " target=" << targetKind << " (missing, self, other)");
            buff_test::Harness h;
            h.world.ecs().get<TransformComponent>(h.self).position = {"100"_fx, Fixed{}, "300"_fx};
            h.world.ecs().get<TransformComponent>(h.self).towardX = -1;
            h.world.ecs().get<TransformComponent>(h.self).vectorX = "-1"_fx;
            h.world.ecs().get<TransformComponent>(h.other).position = {"-200"_fx, Fixed{}, "-400"_fx};
            h.world.ecs().get<TransformComponent>(h.other).towardX = 1;
            h.world.ecs().get<TransformComponent>(h.other).vectorX = "1"_fx;
            auto def = policyAbility(TriggerPoint::AfterHit, 3);
            def.cd = "5"_fx;
            BuffOp spawn;
            spawn.kind = BuffOpKind::SpawnEffect;
            spawn.ids = {isolated.id};
            spawn.i0 = type;
            spawn.i1 = 1;
            def.ops.push_back(spawn);
            const int32_t id = h.addAbility(def);
            buff::rules::admitAbility(h.world, h.self, id, h.other);
            const Fixed beforeHp = hp(h.world, h.self);
            BuffContext event;
            event.target = targetKind == 0 ? Entity{} : targetKind == 1 ? h.self : h.other;
            h.fire(TriggerPoint::AfterHit, event);
            const bool createsEffect = type == 1 || (type == 3 && targetKind == 2);
            const bool resetsCd = type == 3 && targetKind == 1;
            CHECK(hp(h.world, h.self) == beforeHp - "3"_fx);
            CHECK(abilityFact(h.world, h.self, id).active);
            CHECK(abilityFact(h.world, h.self, id).target == event.target);
            CHECK(abilityFact(h.world, h.self, id).cdLeft == (resetsCd ? Fixed{} : def.cd));
            const FixedVec3 expectedPosition = type == 3 ? FixedVec3{"-193"_fx, Fixed{}, "-396"_fx}
                                                       : FixedVec3{"93"_fx, Fixed{}, "304"_fx};
            const auto requests = h.world.ecs().singleton<EventQueue<SpawnRequest>>().items;
            CHECK(requests.size() == (createsEffect ? 1u : 0u));
            if (createsEffect && !requests.empty())
            {
                CHECK(requests.front().kind == SpawnKind::Effect);
                CHECK(requests.front().configId == isolated.id);
                CHECK(requests.front().owner == h.self);
                CHECK(requests.front().position.x == expectedPosition.x);
                CHECK(requests.front().position.y == expectedPosition.y);
                CHECK(requests.front().position.z == expectedPosition.z);
                CHECK(requests.front().towardX == (type == 3 ? 1 : -1));
            }
            // 出生事实先由正常帧消费；帧末之后只查询真实存活实体，不累计已清空的事实。
            h.tickWorld();
            std::vector<Entity> effects;
            h.world.ecs().each<EffectInfoComponent>([&](Entity entity, const EffectInfoComponent& info) {
                if (info.configId == isolated.id)
                    effects.push_back(entity);
            });
            CHECK(effects.size() == (createsEffect ? 1u : 0u));
            for (const Entity entity : effects)
            {
                REQUIRE(h.world.ecs().alive(entity));
                CHECK(h.world.ecs().get<EffectInfoComponent>(entity).owner == h.self);
                const auto transform = h.world.ecs().get<TransformComponent>(entity);
                CHECK(transform.position.x == expectedPosition.x);
                CHECK(transform.position.y == expectedPosition.y);
                CHECK(transform.position.z == expectedPosition.z);
                CHECK(h.world.ecs().get<TransformComponent>(entity).towardX == (type == 3 ? 1 : -1));
                const auto identity = h.world.ecs().get<IdentityComponent>(entity);
                CHECK(identity.born.frame == h.world.frame());
                CHECK(identity.born.stage == SpawnStage::RoleTimeline);
            }
            CHECK(abilityFact(h.world, h.self, id).cdLeft ==
                  (resetsCd ? Fixed{} : def.cd - kLogicDtMs / "1000"_fx));
            CHECK(hp(h.world, h.other) == "10000"_fx);
        }
}

TEST_CASE("ability policy: public nondefault policy state continues identically after clone and snapshot")
{
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    auto def = policyAbility(TriggerPoint::AfterHit, 3);
    def.events = {TriggerPoint::AfterHit, TriggerPoint::GetUp, TriggerPoint::AbilityTime};
    def.bindSkillType = 1;
    def.cd = "0.2"_fx;
    def.intervalSec = "0.1"_fx;
    const int32_t id = h.addAbility(def);
    const int32_t bound = skillId(0);
    buff::rules::admitAbility(h.world, h.self, id, h.other, bound);
    BuffContext event;
    event.target = h.other;
    event.skillId = bound;
    const Fixed beforeHp = hp(h.world, h.self);
    h.fire(TriggerPoint::AfterHit, event);
    CHECK(hp(h.world, h.self) == beforeHp - "3"_fx);
    h.tickWorld();
    const auto nondefault = abilityFact(h.world, h.self, id);
    REQUIRE(nondefault.active);
    REQUIRE(nondefault.boundSkill == bound);
    REQUIRE(nondefault.target == h.other);
    REQUIRE(nondefault.elapsed > Fixed{});
    REQUIRE(nondefault.elapsed < def.intervalSec);
    REQUIRE(nondefault.cdLeft > Fixed{});
    REQUIRE(nondefault.cdLeft < def.cd);
    World cloned = h.world.clone();
    ByteBuffer snapshot;
    h.world.serialize(snapshot);
    CHECK(xxh64(snapshot.data(), snapshot.len()) == h.world.hash());
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    ByteBuffer roundtrip;
    restored.serialize(roundtrip);
    REQUIRE(roundtrip.len() == snapshot.len());
    CHECK(std::equal(snapshot.data(), snapshot.data() + snapshot.len(), roundtrip.data()));
    CHECK(cloned.hash() == h.world.hash());
    CHECK(restored.hash() == h.world.hash());
    const Fixed continuationHp = hp(h.world, h.self);
    for (int32_t step = 0; step < 8; ++step)
    {
        FrameInput input;
        input.frame = h.world.frame() + 1;
        for (World* world : {&h.world, &cloned, &restored})
        {
            if (step == 2)
                buff::rules::fireAbility(*world, h.self, id, TriggerPoint::GetUp);
            world->tick(input);
        }
        CHECK(cloned.frame() == h.world.frame());
        CHECK(restored.frame() == h.world.frame());
        CHECK(cloned.hash() == h.world.hash());
        CHECK(restored.hash() == h.world.hash());
        CHECK(hashCanonical(cloned.ecs().singleton<RngState>()) == hashCanonical(h.world.ecs().singleton<RngState>()));
        CHECK(hashCanonical(restored.ecs().singleton<RngState>()) == hashCanonical(h.world.ecs().singleton<RngState>()));
    }
    CHECK(hp(h.world, h.self) < continuationHp);
    CHECK(abilityFact(h.world, h.self, id).boundSkill == bound);
    CHECK(abilityFact(h.world, h.self, id).active);
}
