#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/life/EntityFactory.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 生命规则的最小角色夹具仍走真实 Buff 准入；接触用例局部补齐受击组件。
void hpSetup(buff_test::Harness& h, Fixed current = "100"_fx)
{
    h.world.setDrawPolicy(nullptr);
    h.world.ecs().get<StatsComponent>(h.self).base[static_cast<size_t>(StatId::Hp)] = "1000"_fx;
    auto& health = h.world.ecs().get<HealthComponent>(h.self);
    health.maxHp = "1000"_fx;
    health.hp = health.prevHp = current;
    health.mp = "50"_fx;
    health.ep = {};
}

// 真实打包的条件 239，保留负阈值与当前生命分母。
Predicate packedLoss()
{
    const auto& row = conf::Config::instance().get<BuffDef>(10013220);
    const auto found = std::find_if(row.activation.conditions.begin(), row.activation.conditions.end(),
                                   [](const Predicate& pred) { return pred.sourceId == 239; });
    REQUIRE(found != row.activation.conditions.end());
    REQUIRE(found->min == "-0.12"_fx);
    return *found;
}

Predicate deltaPredicate(DeltaCheck check, Fixed threshold = {})
{
    Predicate pred;
    pred.kind = PredKind::Delta;
    pred.subKind = static_cast<int32_t>(check);
    pred.hasMin = check == DeltaCheck::HpChangePercent;
    pred.min = threshold;
    return pred;
}

BuffOp pulse(ResourceId resource, Fixed amount, Predicate pred)
{
    auto op = buff_test::resourceOp(resource, buff_test::constVal(amount));
    op.when = pred;
    return op;
}

int32_t probe(buff_test::Harness& h, TriggerPoint point, std::vector<BuffOp> ops)
{
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    def.admission.addType = 1;
    def.lifecycle.executeType = 3;
    def.activation.beginOn = point;
    def.onBegin = std::move(ops);
    const int32_t id = h.add(std::move(def));
    h.admit(id);
    REQUIRE(buff_test::findBuff(h.world, h.self, id) != nullptr);
    return id;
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
}  // namespace

TEST_CASE("S5b rules: each HP write samples its own baseline for the packed signed predicate")
{
    Fixed start = "100"_fx;
    Fixed first = "-11"_fx;
    Fixed second = "-1"_fx;
    int negativePulses = 1;
    int positivePulses = 0;
    bool zeroHp = false;
    SUBCASE("100 to 89 to 88 fires packed minus point twelve only once") {}
    SUBCASE("small heal after damage is recovery despite negative frame total")
    {
        second = "1"_fx;
    }
    SUBCASE("repeated heals sample 80 to 90 then 90 to 91")
    {
        start = "80"_fx;
        first = "10"_fx;
        second = "1"_fx;
        negativePulses = 0;
        positivePulses = 1;
    }
    SUBCASE("current denominator rejects 100 to 90 at minus point twelve")
    {
        first = "-10"_fx;
        second = "1"_fx;
        negativePulses = 0;
    }
    SUBCASE("positive current denominator rejects 90 to 100 at point one zero five")
    {
        start = "90"_fx;
        first = "10"_fx;
        second = "1"_fx;
        negativePulses = 0;
    }
    SUBCASE("zero current HP uses the frozen zero ratio convention")
    {
        first = "-100"_fx;
        second = "1"_fx;
        zeroHp = true;
        negativePulses = 0;
        positivePulses = 1;
    }
    buff_test::Harness h;
    hpSetup(h, start);
    if (zeroHp)
        h.world.ecs().get<IdentityComponent>(h.self).roleType = EntityRoleType::kMachine;
    const int32_t signedId = probe(h, TriggerPoint::HpChange,
        {pulse(ResourceId::Mp, "-1"_fx, packedLoss()),
         pulse(ResourceId::Ep, "1"_fx, deltaPredicate(DeltaCheck::HpChangePercent, "0.105"_fx)),
         pulse(ResourceId::Anger, "100"_fx, deltaPredicate(DeltaCheck::HpChangePercent))});
    auto targetLoss = packedLoss();
    targetLoss.subject = Subject::EventTarget;
    targetLoss.sourceId = 240;
    probe(h, TriggerPoint::HpChange, {pulse(ResourceId::Anger, "1"_fx, targetLoss)});
    probe(h, TriggerPoint::HpChange,
        {pulse(ResourceId::Ep, "10"_fx, deltaPredicate(DeltaCheck::RecoveredHp)),
         pulse(ResourceId::Anger, "10"_fx, deltaPredicate(DeltaCheck::LostHp))});
    const uint64_t rngBefore = hashCanonical(h.world.ecs().singleton<RngState>());
    health::rules::applyDelta(h.world, h.self, first, first < Fixed{} ? HpCause::Cost : HpCause::Heal, h.other);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).prevHp == start);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == start + first);
    health::rules::applyDelta(h.world, h.self, second, second < Fixed{} ? HpCause::Cost : HpCause::Heal, h.other);
    const auto& health = h.world.ecs().get<HealthComponent>(h.self);
    CHECK(health.hp == start + first + second);
    CHECK(health.prevHp == start + first);
    CHECK(health.mp == "50"_fx - Fixed::fromInt(negativePulses));
    const int recoveries = (first > Fixed{} ? 1 : 0) + (second > Fixed{} ? 1 : 0);
    const int losses = (first < Fixed{} ? 1 : 0) + (second < Fixed{} ? 1 : 0);
    CHECK(health.ep == Fixed::fromInt(positivePulses + 10 * recoveries));
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == Fixed::fromInt(negativePulses + 10 * losses));
    CHECK_FALSE(health.dead);
    CHECK(buff_test::findBuff(h.world, h.self, signedId)->eventTarget == h.self);
    CHECK(h.world.ecs().singleton<EventQueue<HpEvent>>().items.size() == 2);
    CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == rngBefore);
}

TEST_CASE("S5b rules: BuffTick healing then real contact samples independently around Vitals neutralization")
{
    buff_test::Harness h;
    hpSetup(h, "100100"_fx);
    // 最小角色没有配置身份；接触和受击位移改由已打包的普通角色行解释。
    h.world.ecs().get<IdentityComponent>(h.self).configId = 21881;
    h.world.ecs().get<IdentityComponent>(h.self).roleType = EntityRoleType::kMonster;
    h.world.ecs().get<IdentityComponent>(h.other).configId = 21881;
    h.world.ecs().get<IdentityComponent>(h.other).roleType = EntityRoleType::kMonster;
    h.world.ecs().get<StatsComponent>(h.self).base[static_cast<size_t>(StatId::Hp)] = "1000000"_fx;
    h.world.ecs().get<HealthComponent>(h.self).maxHp = "1000000"_fx;
    health::rules::applyDelta(h.world, h.self, "-100"_fx, HpCause::Cost, h.other);
    REQUIRE(h.world.ecs().get<HealthComponent>(h.self).hp == "100000"_fx);
    // 准备期伤害已建立旧基线；下方只观察下一整帧的治疗与接触事实。
    h.world.ecs().singleton<EventQueue<HpEvent>>().clear();
    h.world.ecs().add(h.self, HitStateComponent{});
    h.world.ecs().get<IdentityComponent>(h.other).level = 1;
    h.world.ecs().get<StatsComponent>(h.other).base[static_cast<size_t>(StatId::Atk)] = "100"_fx;
    h.world.ecs().get<StatsComponent>(h.other).base[static_cast<size_t>(StatId::Hit)] = "1000"_fx;
    auto regen = buff_test::makeBuff(buff_test::nextBuffId());
    regen.lifecycle.times = -1;
    regen.onTick = {buff_test::resourceOp(ResourceId::Hp, buff_test::constVal("10"_fx))};
    regen.persistent = {buff_test::statOp(BuffStat::MpRecoveryScale, buff_test::constVal("-1"_fx))};
    const int32_t regenId = h.add(std::move(regen));
    h.admit(regenId);
    probe(h, TriggerPoint::HpChange,
        {pulse(ResourceId::Mp, "-1"_fx, deltaPredicate(DeltaCheck::RecoveredHp)),
         pulse(ResourceId::Anger, "1"_fx, deltaPredicate(DeltaCheck::LostHp))});
    test::ScopedConfigOverride effect(conf::Config::instance().get<EffectDef>(103930));
    test::ScopedConfigOverride hit(conf::Config::instance().get<HitDef>(100400));
    effect.value() = EffectDef{};
    effect.value().id = 103930;
    effect.value().hitId = 100400;
    effect.value().autoRelease = 0;
    effect.value().hitTarget = static_cast<int32_t>(EffectHitTarget::Enemy);
    hit.value() = HitDef{};
    hit.value().id = 100400;
    hit.value().hitCounts = -1;
    hit.value().hitInterval = -1;
    hit.value().hitMust = 1;
    hit.value().hitCondition = -1;
    hit.value().hurtRate = "1"_fx;
    SpawnRequest request;
    request.kind = SpawnKind::Effect;
    request.configId = effect.value().id;
    request.owner = h.other;
    const Entity carrier = life::rules::materialize(h.world, request, SpawnStage::Combat);
    h.world.ecs().singleton<EventQueue<ContactEvent>>().push({carrier, h.self, ContactPhase::Began, {}});
    auto expectedRng = h.world.ecs().singleton<RngState>().random;
    expectedRng.randomN(0, 100);
    expectedRng.randomN(0, 100);
    // 独立分支在 Flush 前检查真实事实；主分支仍执行完整世界帧。
    World observed = h.world.clone();
    runBuffTick(observed);
    runVitalsTick(observed);
    runPauseTick(observed);
    runCombat(observed);
    const auto& hpEvents = observed.ecs().singleton<EventQueue<HpEvent>>().items;
    REQUIRE(hpEvents.size() == 2);
    CHECK(hpEvents[0].entity == h.self);
    CHECK(hpEvents[0].cause == HpCause::Heal);
    CHECK(hpEvents[0].delta == "10"_fx);
    CHECK(hpEvents[1].entity == h.self);
    CHECK(hpEvents[1].cause == HpCause::Hit);
    CHECK(hpEvents[1].delta < Fixed{});
    CHECK(hpEvents[1].source == h.other);
    h.tickWorld();
    const auto& health = h.world.ecs().get<HealthComponent>(h.self);
    CHECK(health.hp < "100010"_fx);
    CHECK(health.prevHp == "100010"_fx);
    CHECK(health.mp == "49"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "1"_fx);
    CHECK_FALSE(health.dead);
    CHECK(health.hp == "100010"_fx + hpEvents[1].delta);
    CHECK(health.hp == observed.ecs().get<HealthComponent>(h.self).hp);
    CHECK(health.prevHp == observed.ecs().get<HealthComponent>(h.self).prevHp);
    CHECK(hashCanonical(h.world.ecs().singleton<RngState>().random) == hashCanonical(expectedRng));
    const auto& lines = h.world.traceLines();
    const auto healLine = std::find_if(lines.begin(), lines.end(), [](const std::string& line) {
        return line.starts_with("hp ") && line.ends_with(" 10 heal");
    });
    CHECK(healLine != lines.end());
    // 下一次 Vitals 仍中和帧级观察，不能为修复每次写入而移除它。
    runVitalsTick(h.world);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).prevHp == health.hp);
}

TEST_CASE("S5b rules: shield NoHeal HpLock and unchanged HP preserve changed-only sampling")
{
    int mode = 0;
    SUBCASE("shield-only reduction is not an HP write") {}
    SUBCASE("NoHeal rejection is not an HP write") { mode = 1; }
    SUBCASE("HpLock samples the first clamped write and ignores a second no-op") { mode = 2; }
    SUBCASE("zero delta leaves previous HP and HpChange untouched") { mode = 3; }
    SUBCASE("ShieldClean nested heal precedes the remaining damage write") { mode = 4; }
    buff_test::Harness h;
    hpSetup(h);
    h.world.ecs().get<HealthComponent>(h.self).prevHp = "777"_fx;
    probe(h, TriggerPoint::HpChange,
        {buff_test::resourceOp(ResourceId::Anger, buff_test::constVal("1"_fx))});
    if (mode == 1 || mode == 2)
    {
        auto mitigation = buff_test::makeBuff(buff_test::nextBuffId());
        if (mode == 1)
            mitigation.persistent = {buff_test::flagOp(BuffFlag::NoHeal)};
        else
        {
            BuffOp lock;
            lock.kind = BuffOpKind::HpLock;
            lock.value = buff_test::constVal("90"_fx);
            mitigation.persistent = {lock};
        }
        const int32_t id = h.add(std::move(mitigation));
        h.admit(id);
    }
    if (mode == 0 || mode == 4)
        h.world.ecs().get<HealthComponent>(h.self).shield = mode == 0 ? "20"_fx : "10"_fx;
    if (mode == 4)
        probe(h, TriggerPoint::ShieldClean,
            {buff_test::resourceOp(ResourceId::Hp, buff_test::constVal("10"_fx))});
    const uint64_t rng = hashCanonical(h.world.ecs().singleton<RngState>());
    health::rules::applyDelta(h.world, h.self, mode == 1 ? "10"_fx : mode == 3 ? Fixed{} : "-15"_fx,
                             mode == 1 ? HpCause::Heal : HpCause::Hit, h.other);
    if (mode == 2)
        health::rules::applyDelta(h.world, h.self, "-1"_fx, HpCause::Hit, h.other);
    const auto& health = h.world.ecs().get<HealthComponent>(h.self);
    CHECK(health.hp == (mode == 2 ? "90"_fx : mode == 4 ? "105"_fx : "100"_fx));
    CHECK(health.prevHp == (mode == 2 ? "100"_fx : mode == 4 ? "110"_fx : "777"_fx));
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == Fixed::fromInt(mode == 2 ? 1 : mode == 4 ? 2 : 0));
    const auto& events = h.world.ecs().singleton<EventQueue<HpEvent>>().items;
    CHECK(events.size() == (mode == 4 ? 3u : mode == 0 || mode == 2 ? 1u : 0u));
    if (mode == 4)
    {
        REQUIRE(events.size() == 3);
        CHECK(events[0].cause == HpCause::Shield);
        CHECK(events[0].delta == "10"_fx);
        CHECK(events[1].cause == HpCause::Heal);
        CHECK(events[1].delta == "10"_fx);
        CHECK(events[2].cause == HpCause::Hit);
        CHECK(events[2].delta == "-5"_fx);
    }
    CHECK(h.world.ecs().singleton<EventQueue<DeathRequest>>().empty());
    CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == rng);
}

TEST_CASE("S5b rules: exact shield depletion leaves the ShieldClean heal as the only HP write")
{
    buff_test::Harness h;
    hpSetup(h);
    h.world.ecs().get<HealthComponent>(h.self).shield = "10"_fx;
    probe(h, TriggerPoint::ShieldClean,
        {buff_test::resourceOp(ResourceId::Hp, buff_test::constVal("10"_fx))});
    probe(h, TriggerPoint::HpChange,
        {buff_test::resourceOp(ResourceId::Anger, buff_test::constVal("1"_fx))});

    health::rules::applyDelta(h.world, h.self, "-10"_fx, HpCause::Hit, h.other);
    const auto& health = h.world.ecs().get<HealthComponent>(h.self);
    CHECK(health.shield == Fixed{});
    CHECK(health.hp == "110"_fx);
    CHECK(health.prevHp == "100"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "1"_fx);
    CHECK(h.world.ecs().singleton<EventQueue<DeathRequest>>().empty());
    const auto& events = h.world.ecs().singleton<EventQueue<HpEvent>>().items;
    REQUIRE(events.size() == 2);
    CHECK(events[0].cause == HpCause::Shield);
    CHECK(events[0].source == h.other);
    CHECK(events[0].delta == "10"_fx);
    CHECK(events[1].cause == HpCause::Heal);
    CHECK(events[1].source == h.self);
    CHECK(events[1].delta == "10"_fx);
}

TEST_CASE("S5b rules: nested rescue and HpChange writes keep the last nested baseline across snapshots")
{
    bool rescue = true;
    SUBCASE("BeforeDeath rescue observes the immediately preceding zero HP write") {}
    SUBCASE("nested HpChange healing owns the final baseline") { rescue = false; }
    buff_test::Harness h;
    hpSetup(h, rescue ? "10"_fx : "100"_fx);
    probe(h, rescue ? TriggerPoint::BeforeDeath : TriggerPoint::HpChange,
        {buff_test::resourceOp(ResourceId::Hp, buff_test::constVal(rescue ? "5"_fx : "1"_fx))});
    probe(h, TriggerPoint::HpChange,
        {pulse(ResourceId::Mp, "-1"_fx, deltaPredicate(DeltaCheck::RecoveredHp)),
         pulse(ResourceId::Anger, "1"_fx, deltaPredicate(DeltaCheck::LostHp))});
    World cloned = h.world.clone();
    World restored = restore(h.world);
    const uint64_t rng = hashCanonical(h.world.ecs().singleton<RngState>());
    for (World* branch : {&h.world, &cloned, &restored})
    {
        health::rules::applyDelta(*branch, h.self, rescue ? "-10"_fx : "-11"_fx, HpCause::Hit, h.other);
        const auto& health = branch->ecs().get<HealthComponent>(h.self);
        CHECK(health.hp == (rescue ? "5"_fx : "90"_fx));
        CHECK(health.prevHp == (rescue ? Fixed{} : "89"_fx));
        CHECK(health.mp == (rescue ? "48"_fx : "49"_fx));
        CHECK(branch->ecs().get<AngerComponent>(h.self).value == Fixed{});
        CHECK_FALSE(health.dead);
        CHECK(branch->ecs().singleton<EventQueue<DeathRequest>>().empty());
        const auto& events = branch->ecs().singleton<EventQueue<HpEvent>>().items;
        REQUIRE(events.size() == 2);
        CHECK(events[0].cause == HpCause::Hit);
        CHECK(events[0].source == h.other);
        CHECK(events[0].delta == (rescue ? "-10"_fx : "-11"_fx));
        CHECK(events[1].cause == HpCause::Heal);
        CHECK(events[1].source == h.self);
        CHECK(events[1].delta == (rescue ? "5"_fx : "1"_fx));
        CHECK(hashCanonical(branch->ecs().singleton<RngState>()) == rng);
    }
    for (int frame = 0; frame < 3; ++frame)
    {
        CHECK(serialized(cloned) == serialized(h.world));
        CHECK(serialized(restored) == serialized(h.world));
        CHECK(cloned.hash() == h.world.hash());
        CHECK(restored.hash() == h.world.hash());
        const FrameInput input{h.world.frame() + 1, {}, {}, {}};
        h.world.tick(input);
        cloned.tick(input);
        restored.tick(input);
        CHECK(cloned.traceLines() == h.world.traceLines());
        CHECK(restored.traceLines() == h.world.traceLines());
    }
}
