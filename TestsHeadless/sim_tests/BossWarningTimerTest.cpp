#include "BuffTestSupport.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/role/RoleFsmRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/battle/RoleDef.h"

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 直接装配警告期限，入口和 P10 到期切换由房间状态测试覆盖。
void setWarning(World& world, uint64_t startFrame, uint64_t durationFrames)
{
    auto& warning          = world.ecs().singleton<sim::RoomState>().warning;
    warning.phase          = BossWarningPhase::BossBlocking;
    warning.startFrame     = startFrame;
    warning.durationFrames = durationFrames;
}

// 为难以通过整帧配置触达的计时器分支指定当前权威帧。
void setCallbackFrame(World& world, uint64_t frame)
{
    world.ecs().singleton<WorldClock>().frame = frame;
}

// 带充能与两种 AI 冷却的最小技能。
SkillRuntime timerSkill()
{
    SkillRuntime skill;
    skill.configId     = 11;
    skill.cd           = "500"_fx;
    skill.coldMaxTime  = "5000"_fx;
    skill.aiLoadCd     = "400"_fx;
    skill.aiCheckCd    = "300"_fx;
    skill.releaseCount = 0;
    skill.releaseMax   = 3;
    skill.timing       = true;
    return skill;
}

// 只有特效自身的组件，归属角色不能使其成为受阻角色。
Entity spawnEffectHolder(World& world, Entity owner)
{
    const Entity effect = world.ecs().create();
    IdentityComponent identity;
    identity.kind      = SpawnKind::Effect;
    identity.owner     = owner;
    identity.rootOwner = owner;
    world.ecs().add(effect, identity);
    world.ecs().add(effect, BuffListComponent{});
    world.ecs().add(effect, AbilityListComponent{});
    world.ecs().add(effect, PauseComponent{});
    HitTrackerComponent tracker;
    tracker.hitCount    = 7;
    tracker.hitInterval = "1000"_fx;
    world.ecs().add(effect, tracker);
    return effect;
}

// 空操作能力用于独立核对周期、冷却与结束倒计时。
AbilityDef timedAbility()
{
    AbilityDef def;
    def.id          = nextAbilityId();
    def.status      = LowerStatus::Lowered;
    def.probability = "100"_fx;
    def.intervalSec = "10"_fx;
    def.endedType   = 1;
    def.endedValue  = "30"_fx;
    return def;
}
}  // namespace

TEST_CASE("boss warning timers: whole frames freeze existing and newborn roles with identical snapshot continuation")
{
    Harness h;
    const Fixed dt      = h.world.ecs().singleton<WorldClock>().dtMs;
    const Fixed seconds = dt / "1000"_fx;
    const Fixed regen   = dt * conf::kMpIncreaseBasicValue;
    const Entity effect = spawnEffectHolder(h.world, h.self);
    h.world.ecs().get<SkillBookComponent>(h.self).skills.push_back(timerSkill());
    h.world.ecs().get<HealthComponent>(h.self).mp = "10"_fx;
    auto& pause    = h.world.ecs().get<PauseComponent>(h.self);
    pause.freezeMs = "200"_fx;
    pause.staticMs = "100"_fx;
    h.world.ecs().singleton<ScheduledActions>().add(h.self, "500"_fx, "50"_fx);

    auto timerBuff = makeBuff(nextBuffId());
    timerBuff.lifecycle.times       = -1;
    timerBuff.lifecycle.intervalSec = "10"_fx;
    timerBuff.admission.cd          = "5"_fx;
    const int32_t buffId    = h.add(timerBuff);
    const int32_t abilityId = h.addAbility(timedAbility());
    for (const Entity holder : {h.self, effect})
    {
        h.admitTo(holder, buffId);
        buff::rules::admitAbility(h.world, holder, abilityId, h.self);
        h.world.ecs().get<AbilityListComponent>(holder).instances.front().cdLeft = "3"_fx;
    }

    // S=1 仍更新，随后 S+1..S+3 阻塞，S+4 恢复。
    setWarning(h.world, 1, 3);
    h.tickWorld();
    REQUIRE(h.world.frame() == 1);
    CHECK(h.world.ecs().get<SkillBookComponent>(h.self).skills.front().cd == "500"_fx - dt);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "10"_fx + regen);
    REQUIRE(findBuff(h.world, h.self, buffId) != nullptr);
    CHECK(findBuff(h.world, h.self, buffId)->interval == seconds);
    const uint64_t frozenBook      = hashCanonical(h.world.ecs().get<SkillBookComponent>(h.self));
    const uint64_t frozenBuffs     = hashCanonical(h.world.ecs().get<BuffListComponent>(h.self));
    const uint64_t frozenAbilities = hashCanonical(h.world.ecs().get<AbilityListComponent>(h.self));
    const uint64_t frozenHealth    = hashCanonical(h.world.ecs().get<HealthComponent>(h.self));
    const uint64_t frozenPause     = hashCanonical(h.world.ecs().get<PauseComponent>(h.self));
    const uint64_t frozenActions   = hashCanonical(h.world.ecs().singleton<ScheduledActions>());

    h.world.ecs().get<HitTrackerComponent>(effect).hitCount = 9;
    h.tickWorld();
    REQUIRE(h.world.frame() == 2);
    CHECK(h.world.ecs().get<HitTrackerComponent>(effect).hitCount == 0);
    const Entity newborn = spawnActor(h.world, 2, 4, 2);
    h.world.ecs().get<IdentityComponent>(newborn).born.frame = h.world.frame();
    h.world.ecs().get<SkillBookComponent>(newborn).skills.push_back(timerSkill());
    h.world.ecs().get<HealthComponent>(newborn).mp = "10"_fx;

    World cloned = h.world.clone();
    cloned.setDrawPolicy(&h.policy);
    ByteBuffer snapshot;
    h.world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    restored.setDrawPolicy(&h.policy);
    REQUIRE(cloned.hash() == h.world.hash());
    REQUIRE(restored.hash() == h.world.hash());

    for (uint64_t frame = 2; frame <= 5; ++frame)
    {
        CAPTURE(frame);
        if (frame > 2)
        {
            FrameInput input;
            input.frame = frame;
            h.world.tick(input);
            cloned.tick(input);
            restored.tick(input);
        }
        CHECK(h.world.ecs().singleton<WorldClock>().elapsedMs == dt * Fixed::fromInt(static_cast<int64_t>(frame)));
        CHECK_FALSE(h.world.ecs().singleton<sim::RoomState>().paused);
        REQUIRE(findBuff(h.world, effect, buffId) != nullptr);
        CHECK(findBuff(h.world, effect, buffId)->interval == seconds * Fixed::fromInt(static_cast<int64_t>(frame)));
        CHECK(h.world.ecs().get<AbilityListComponent>(effect).instances.front().elapsed ==
              seconds * Fixed::fromInt(static_cast<int64_t>(frame)));
        CHECK(h.world.ecs().get<HitTrackerComponent>(effect).hitInterval ==
              "1000"_fx - dt * Fixed::fromInt(static_cast<int64_t>(frame)));
        if (frame <= 4)
        {
            CHECK(hashCanonical(h.world.ecs().get<SkillBookComponent>(h.self)) == frozenBook);
            CHECK(hashCanonical(h.world.ecs().get<BuffListComponent>(h.self)) == frozenBuffs);
            CHECK(hashCanonical(h.world.ecs().get<AbilityListComponent>(h.self)) == frozenAbilities);
            CHECK(hashCanonical(h.world.ecs().get<HealthComponent>(h.self)) == frozenHealth);
            CHECK(hashCanonical(h.world.ecs().get<PauseComponent>(h.self)) == frozenPause);
            CHECK(hashCanonical(h.world.ecs().singleton<ScheduledActions>()) == frozenActions);
            CHECK(h.world.ecs().get<SkillBookComponent>(newborn).skills.front().cd == "500"_fx);
            CHECK(h.world.ecs().get<HealthComponent>(newborn).mp == "10"_fx);
        }
        CHECK(cloned.hash() == h.world.hash());
        CHECK(restored.hash() == h.world.hash());
    }
    CHECK(h.world.ecs().get<SkillBookComponent>(h.self).skills.front().cd == "500"_fx - dt - dt);
    CHECK(h.world.ecs().get<SkillBookComponent>(newborn).skills.front().cd == "500"_fx - dt);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "10"_fx + regen + regen);
    CHECK(h.world.ecs().get<HealthComponent>(newborn).mp == "10"_fx + regen);
    CHECK(findBuff(h.world, h.self, buffId)->interval == seconds + seconds);
    CHECK(h.world.ecs().get<AbilityListComponent>(h.self).instances.front().elapsed == seconds + seconds);
    CHECK(h.world.ecs().get<PauseComponent>(h.self).freezeMs == "200"_fx - dt - dt);
    REQUIRE(h.world.ecs().singleton<ScheduledActions>().actions.size() == 1);
    CHECK(h.world.ecs().singleton<ScheduledActions>().actions.front().dueMs == "500"_fx - dt - dt);
}

TEST_CASE("boss warning timers: cooldown charge and AI clocks defer cold-end hooks but effects keep charging")
{
    Harness h;
    h.setTickSeconds(1);
    setWarning(h.world, 0, 2);
    const Entity effect = spawnEffectHolder(h.world, h.self);
    h.world.ecs().add(effect, SkillBookComponent{});
    SkillRuntime skill = timerSkill();
    skill.cd        = "1000"_fx;
    skill.aiLoadCd  = "2000"_fx;
    skill.aiCheckCd = "3000"_fx;
    for (const Entity holder : {h.self, h.other, effect})
        h.world.ecs().get<SkillBookComponent>(holder).skills.push_back(skill);
    h.world.ecs().get<SkillBookComponent>(h.other).skills.front().releaseCount = 1;
    auto hook = makeBuff(nextBuffId());
    hook.lifecycle.executeType = 3;
    hook.activation.beginOn = TriggerPoint::SkillColdEnd;
    hook.onBegin.push_back(resourceOp(ResourceId::Hp, constVal("-7"_fx)));
    h.admit(h.add(hook));
    const Fixed hp = h.world.ecs().get<HealthComponent>(h.self).hp;
    for (uint64_t frame = 1; frame <= 2; ++frame)
    {
        setCallbackFrame(h.world, frame);
        runCooldown(h.world);
        const auto& held = h.world.ecs().get<SkillBookComponent>(h.self).skills.front();
        CHECK(held.cd == "1000"_fx);
        CHECK(held.aiLoadCd == "2000"_fx);
        CHECK(held.aiCheckCd == "3000"_fx);
        CHECK(held.releaseCount == 0);
        CHECK(held.timing);
        CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == hp);
    }
    CHECK(h.world.ecs().get<SkillBookComponent>(effect).skills.front().releaseCount == 1);
    CHECK(h.world.ecs().get<SkillBookComponent>(effect).skills.front().cd == "4000"_fx);
    setCallbackFrame(h.world, 3);
    runCooldown(h.world);
    const auto& resumed = h.world.ecs().get<SkillBookComponent>(h.self).skills.front();
    CHECK(resumed.releaseCount == 1);
    CHECK(resumed.cd == "5000"_fx);
    CHECK(resumed.aiLoadCd == "1000"_fx);
    CHECK(resumed.aiCheckCd == "2000"_fx);
    CHECK(resumed.timing);
    CHECK(h.world.ecs().get<SkillBookComponent>(h.other).skills.front().releaseCount == 2);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == hp - "7"_fx);
    runCooldown(h.world);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == hp - "7"_fx);
}

TEST_CASE("boss warning timers: buff lifetime add-CD inner-CD and state watches freeze and resume")
{
    Harness h;
    h.setTickSeconds(1);
    setWarning(h.world, 0, 2);
    h.world.ecs().get<IdentityComponent>(h.other).kind = SpawnKind::Effect;
    h.world.ecs().get<IdentityComponent>(h.other).owner = h.self;
    auto periodic = makeBuff(nextBuffId());
    periodic.lifecycle.times       = -1;
    periodic.lifecycle.intervalSec = "4"_fx;
    periodic.admission.cd          = "6"_fx;
    const int32_t periodicId = h.add(periodic);
    auto inner = makeBuff(nextBuffId());
    inner.lifecycle.times      = -1;
    inner.lifecycle.innerCdSec = "3"_fx;
    inner.onTick.push_back(resourceOp(ResourceId::Hp, constVal("-3"_fx)));
    const int32_t innerId = h.add(inner);
    auto duration = makeBuff(nextBuffId());
    duration.lifecycle.intervalSec = "1"_fx;
    const int32_t durationId = h.add(duration);
    auto child = makeBuff(nextBuffId());
    child.admission.target = 1;
    const int32_t childId = h.add(std::move(child));
    auto watch = makeBuff(nextBuffId());
    watch.lifecycle.times = -1;
    BuffOp timer;
    timer.kind  = BuffOpKind::StateTimer;
    timer.state = StateKind::GetUp;
    timer.value = constVal("1"_fx);
    timer.ids   = {childId};
    watch.watch.push_back(timer);
    const int32_t watchId = h.add(watch);
    for (const Entity holder : {h.self, h.other})
    {
        h.admitTo(holder, periodicId);
        h.admitTo(holder, innerId);
        h.admitTo(holder, durationId);
        findBuff(h.world, holder, periodicId)->interval = "1"_fx;
        findBuff(h.world, holder, innerId)->innerElapsed = {};
        findBuff(h.world, holder, durationId)->interval = "1"_fx;
    }
    h.admit(watchId);
    role::rules::transition(h.world, h.self, h.world.ecs().get<RoleStateComponent>(h.self), RoleStateId::GetUp);
    const Fixed hp = h.world.ecs().get<HealthComponent>(h.self).hp;
    const uint64_t held = hashCanonical(h.world.ecs().get<BuffListComponent>(h.self));
    for (uint64_t frame = 1; frame <= 2; ++frame)
    {
        setCallbackFrame(h.world, frame);
        h.tickBuff();
        CHECK(hashCanonical(h.world.ecs().get<BuffListComponent>(h.self)) == held);
        CHECK(findBuff(h.world, h.self, childId) == nullptr);
        CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == hp);
    }
    CHECK(findBuff(h.world, h.other, durationId) == nullptr);
    CHECK(findBuff(h.world, h.other, periodicId)->interval == "3"_fx);
    CHECK(findBuff(h.world, h.other, innerId)->innerElapsed == "2"_fx);
    CHECK(h.world.ecs().get<BuffListComponent>(h.other).cooldowns.front().left == "4"_fx);
    setCallbackFrame(h.world, 3);
    h.tickBuff();
    CHECK(findBuff(h.world, h.self, durationId) == nullptr);
    CHECK(findBuff(h.world, h.self, periodicId)->interval == "2"_fx);
    CHECK(findBuff(h.world, h.self, innerId)->innerElapsed == "1"_fx);
    CHECK(h.world.ecs().get<BuffListComponent>(h.self).cooldowns.front().left == "5"_fx);
    CHECK(findBuff(h.world, h.self, watchId)->getUpSec == Fixed{});
    CHECK_FALSE(findBuff(h.world, h.self, watchId)->getUpValid);
    CHECK(findBuff(h.world, h.self, childId) != nullptr);
    h.tickBuff(2);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == hp - "3"_fx);
}

TEST_CASE("boss warning timers: dead buff links clean up while surviving role timers remain held")
{
    Harness h;
    setWarning(h.world, 0, 2);
    setCallbackFrame(h.world, 1);
    auto linked = makeBuff(nextBuffId());
    linked.admission.addType = 2;
    linked.persistent.push_back(flagOp(BuffFlag::SuperArmor));
    const int32_t linkedId = h.add(linked);
    BuffContext context;
    context.applicator = h.other;
    h.admit(linkedId, context);
    REQUIRE(hasFlag(h.world, h.self, ExtraState::SuperArmor));
    auto timed = makeBuff(nextBuffId());
    timed.lifecycle.times = -1;
    timed.lifecycle.intervalSec = "10"_fx;
    const int32_t timedId = h.add(timed);
    h.admit(timedId);
    h.world.ecs().get<HealthComponent>(h.other).dead = true;

    h.tickBuff();

    CHECK(findBuff(h.world, h.self, linkedId) == nullptr);
    CHECK_FALSE(hasFlag(h.world, h.self, ExtraState::SuperArmor));
    REQUIRE(findBuff(h.world, h.self, timedId) != nullptr);
    CHECK(findBuff(h.world, h.self, timedId)->interval == Fixed{});
    CHECK(eventCount(h.world, BuffPhase::Removed, linkedId) == 1);
}

TEST_CASE("boss warning timers: ability period cooldown expiry and resource hooks follow holder kind")
{
    Harness h;
    h.setTickSeconds(1);
    setWarning(h.world, 0, 2);
    h.world.ecs().get<IdentityComponent>(h.other).kind = SpawnKind::Effect;
    h.world.ecs().get<IdentityComponent>(h.other).owner = h.self;
    auto ability = timedAbility();
    ability.events = {TriggerPoint::AbilityTime};
    ability.intervalSec = "1"_fx;
    ability.cd          = "2"_fx;
    ability.endedValue  = "3"_fx;
    ability.ops.push_back(resourceOp(ResourceId::Hp, constVal("-5"_fx)));
    const int32_t abilityId = h.addAbility(ability);
    for (const Entity holder : {h.self, h.other})
    {
        buff::rules::admitAbility(h.world, holder, abilityId, h.self);
        h.world.ecs().get<AbilityListComponent>(holder).instances.front().cdLeft = "2"_fx;
    }
    const Fixed hp = h.world.ecs().get<HealthComponent>(h.self).hp;
    const Fixed effectHp = h.world.ecs().get<HealthComponent>(h.other).hp;
    const uint64_t held = hashCanonical(h.world.ecs().get<AbilityListComponent>(h.self));
    for (uint64_t frame = 1; frame <= 2; ++frame)
    {
        setCallbackFrame(h.world, frame);
        h.tickBuff();
        CHECK(hashCanonical(h.world.ecs().get<AbilityListComponent>(h.self)) == held);
        CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == hp);
    }
    CHECK(h.world.ecs().get<HealthComponent>(h.other).hp == effectHp - "5"_fx);
    CHECK(h.world.ecs().get<AbilityListComponent>(h.other).instances.front().endLeft == "1"_fx);
    setCallbackFrame(h.world, 3);
    h.tickBuff();
    CHECK(h.world.ecs().get<AbilityListComponent>(h.other).instances.empty());
    const auto& resumed = h.world.ecs().get<AbilityListComponent>(h.self).instances.front();
    CHECK(resumed.cdLeft == "1"_fx);
    CHECK(resumed.elapsed == Fixed{});
    CHECK(resumed.endLeft == "2"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == hp);
    h.tickBuff();
    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == hp - "5"_fx);
    CHECK(h.world.ecs().get<AbilityListComponent>(h.self).instances.front().cdLeft == "2"_fx);
    h.tickBuff();
    CHECK(h.world.ecs().get<AbilityListComponent>(h.self).instances.empty());
    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == hp - "5"_fx);
}

TEST_CASE("boss warning timers: all vitals passes hold resources protection rage combo and role summon lifetime")
{
    Harness h;
    setWarning(h.world, 0, 2);
    const Fixed dtMs  = h.world.ecs().singleton<WorldClock>().dtMs;
    const Fixed dtSec = h.world.ecs().singleton<WorldClock>().dtSec;
    const auto& roles = conf::Config::instance().table<RoleDef>();
    const auto row = std::find_if(roles.begin(), roles.end(), [](const RoleDef& role) {
        return role.crazyEpDecayPerMs > Fixed{};
    });
    REQUIRE(row != roles.end());
    h.world.ecs().get<IdentityComponent>(h.self).configId = row->id;
    h.world.ecs().get<SkillCastComponent>(h.self).crazy = true;
    auto& health = h.world.ecs().get<HealthComponent>(h.self);
    health.mp     = "10"_fx;
    health.prevHp = health.hp - "1"_fx;
    health.prevEp = health.ep - "2"_fx;
    const Fixed hp = health.hp;
    const Fixed ep = health.ep;
    auto& state = h.world.ecs().get<RoleStateComponent>(h.self);
    state.movedSec    = "7"_fx;
    state.standingSec = "3"_fx;
    HitStateComponent hit;
    hit.hitProtectHp   = hp / "2"_fx;
    hit.hitProtectTime = dtMs;
    h.world.ecs().add(h.self, hit);
    const int32_t rageBuffId = h.add(makeBuff(nextBuffId()));
    TimeRageComponent rage;
    rage.remainingSec = dtSec;
    rage.buffIds      = {rageBuffId};
    h.world.ecs().add(h.self, rage);
    auto& meter = h.world.ecs().get<ComboMeterComponent>(h.self);
    meter.count   = 7;
    meter.grade   = 2;
    meter.exp     = "201"_fx;
    meter.timerMs = conf::kComboTimeMs - dtMs;
    meter.killedTargets.push_back(h.other);

    const Entity effect = spawnEffectHolder(h.world, h.self);
    HealthComponent effectHealth;
    effectHealth.maxHp = "100"_fx;
    effectHealth.hp    = effectHealth.maxHp;
    h.world.ecs().add(effect, effectHealth);
    SummonComponent roleSummon;
    roleSummon.owner       = effect;
    roleSummon.remainingMs = dtMs;
    h.world.ecs().add(h.other, roleSummon);
    SummonComponent effectSummon;
    effectSummon.owner       = h.self;
    effectSummon.remainingMs = dtMs;
    h.world.ecs().add(effect, effectSummon);
    const uint64_t heldHealth = hashCanonical(h.world.ecs().get<HealthComponent>(h.self));
    const uint64_t heldState = hashCanonical(h.world.ecs().get<RoleStateComponent>(h.self));
    const uint64_t heldMeter = hashCanonical(h.world.ecs().get<ComboMeterComponent>(h.self));
    for (uint64_t frame = 1; frame <= 2; ++frame)
    {
        setCallbackFrame(h.world, frame);
        runVitalsTick(h.world);
        CHECK(hashCanonical(h.world.ecs().get<HealthComponent>(h.self)) == heldHealth);
        CHECK(hashCanonical(h.world.ecs().get<RoleStateComponent>(h.self)) == heldState);
        CHECK(hashCanonical(h.world.ecs().get<ComboMeterComponent>(h.self)) == heldMeter);
        CHECK(h.world.ecs().get<HitStateComponent>(h.self).hitProtectTime == dtMs);
        CHECK(h.world.ecs().get<TimeRageComponent>(h.self).remainingSec == dtSec);
        CHECK_FALSE(h.world.ecs().get<TimeRageComponent>(h.self).triggered);
        CHECK(findBuff(h.world, h.self, rageBuffId) == nullptr);
        CHECK(h.world.ecs().get<SummonComponent>(h.other).remainingMs == dtMs);
        CHECK_FALSE(h.world.ecs().get<HealthComponent>(h.other).dead);
    }
    CHECK(h.world.ecs().get<HealthComponent>(effect).dead);
    CHECK(h.world.ecs().get<SummonComponent>(effect).remainingMs == "-1"_fx);
    setCallbackFrame(h.world, 3);
    runVitalsTick(h.world);
    const auto& resumedHealth = h.world.ecs().get<HealthComponent>(h.self);
    CHECK(resumedHealth.mp == "10"_fx + dtMs * conf::kMpIncreaseBasicValue);
    CHECK(resumedHealth.ep == std::clamp(ep - dtMs * row->crazyEpDecayPerMs, Fixed{}, resumedHealth.maxEp));
    CHECK(resumedHealth.prevHp == hp);
    CHECK(resumedHealth.prevEp == ep);
    CHECK(h.world.ecs().get<RoleStateComponent>(h.self).movedSec == Fixed{});
    CHECK(h.world.ecs().get<RoleStateComponent>(h.self).standingSec == "3"_fx + dtSec);
    CHECK_FALSE(h.world.ecs().get<HitStateComponent>(h.self).hitProtectHp.has_value());
    CHECK(h.world.ecs().get<HitStateComponent>(h.self).hitProtectTime == Fixed{});
    CHECK(h.world.ecs().get<TimeRageComponent>(h.self).triggered);
    CHECK(findBuff(h.world, h.self, rageBuffId) != nullptr);
    CHECK(h.world.ecs().get<ComboMeterComponent>(h.self).count == 0);
    CHECK(h.world.ecs().get<ComboMeterComponent>(h.self).timerMs == Fixed{});
    CHECK(h.world.ecs().get<ComboMeterComponent>(h.self).killedTargets.empty());
    CHECK(h.world.ecs().get<ComboMeterComponent>(h.self).exp == "201"_fx - conf::kComboStageSpeed[1]);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).dead);
    CHECK(h.world.ecs().get<SummonComponent>(h.other).remainingMs == "-1"_fx);
}

TEST_CASE("boss warning timers: crazy depletion and its synchronous end hook wait for the first resumed update")
{
    Harness h;
    setWarning(h.world, 0, 2);
    const auto& roles = conf::Config::instance().table<RoleDef>();
    const auto row = std::find_if(roles.begin(), roles.end(), [](const RoleDef& role) {
        return role.crazyEpDecayPerMs > Fixed{};
    });
    REQUIRE(row != roles.end());
    h.world.ecs().get<IdentityComponent>(h.self).configId = row->id;
    h.world.ecs().get<SkillCastComponent>(h.self).crazy = true;
    const Fixed dt = h.world.ecs().singleton<WorldClock>().dtMs;
    const Fixed drain = dt * row->crazyEpDecayPerMs;
    REQUIRE(drain > Fixed{});
    auto& health = h.world.ecs().get<HealthComponent>(h.self);
    health.ep    = drain;
    health.maxEp = drain + "1"_fx;
    health.mp    = "10"_fx;
    auto hook = makeBuff(nextBuffId());
    hook.lifecycle.executeType = 3;
    hook.activation.beginOn = TriggerPoint::AfterCrazy;
    hook.onBegin.push_back(resourceOp(ResourceId::Mp, constVal("4"_fx)));
    h.admit(h.add(hook));
    for (uint64_t frame = 1; frame <= 2; ++frame)
    {
        setCallbackFrame(h.world, frame);
        runVitalsTick(h.world);
        CHECK(h.world.ecs().get<SkillCastComponent>(h.self).crazy);
        CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == drain);
        CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "10"_fx);
    }
    setCallbackFrame(h.world, 3);
    runVitalsTick(h.world);
    CHECK_FALSE(h.world.ecs().get<SkillCastComponent>(h.self).crazy);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).ep == Fixed{});
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "14"_fx + dt * conf::kMpIncreaseBasicValue);
    runVitalsTick(h.world);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp ==
          "14"_fx + dt * conf::kMpIncreaseBasicValue + dt * conf::kMpIncreaseBasicValue);
}

TEST_CASE("boss warning timers: role pause recomputation and trackers hold while owned effect trackers progress")
{
    Harness h;
    setWarning(h.world, 0, 2);
    const Fixed dt = h.world.ecs().singleton<WorldClock>().dtMs;
    auto& rolePause = h.world.ecs().get<PauseComponent>(h.self);
    rolePause.freezeMs = dt;
    rolePause.staticMs = dt + dt;
    rolePause.paused   = false;
    h.world.ecs().get<PauseComponent>(h.other).paused = true;
    HitTrackerComponent tracker;
    tracker.hitCount    = 4;
    tracker.hitInterval = dt + dt;
    tracker.hitTargets  = {h.other};
    h.world.ecs().add(h.self, tracker);
    const Entity effect = spawnEffectHolder(h.world, h.self);
    h.world.ecs().get<HitTrackerComponent>(effect) = tracker;
    const Entity stoppedEffect = spawnEffectHolder(h.world, h.self);
    h.world.ecs().get<PauseComponent>(stoppedEffect).freezeMs = dt + dt;
    const uint64_t heldPause = hashCanonical(h.world.ecs().get<PauseComponent>(h.self));
    const uint64_t heldTracker = hashCanonical(tracker);
    for (uint64_t frame = 1; frame <= 2; ++frame)
    {
        setCallbackFrame(h.world, frame);
        runPauseTick(h.world);
        CHECK(hashCanonical(h.world.ecs().get<PauseComponent>(h.self)) == heldPause);
        CHECK(hashCanonical(h.world.ecs().get<HitTrackerComponent>(h.self)) == heldTracker);
        CHECK(h.world.ecs().get<PauseComponent>(h.other).paused);
        CHECK(h.world.ecs().get<HitTrackerComponent>(effect).hitCount == 0);
        CHECK(h.world.ecs().get<HitTrackerComponent>(effect).hitInterval ==
              dt + dt - dt * Fixed::fromInt(static_cast<int64_t>(frame)));
        CHECK(h.world.ecs().get<HitTrackerComponent>(effect).hitTargets == tracker.hitTargets);
    }
    CHECK(h.world.ecs().get<HitTrackerComponent>(stoppedEffect).hitCount == 0);
    CHECK(h.world.ecs().get<HitTrackerComponent>(stoppedEffect).hitInterval == "1000"_fx - dt);
    CHECK_FALSE(h.world.ecs().get<PauseComponent>(stoppedEffect).paused);
    setCallbackFrame(h.world, 3);
    runPauseTick(h.world);
    CHECK(h.world.ecs().get<PauseComponent>(h.self).freezeMs == Fixed{});
    CHECK(h.world.ecs().get<PauseComponent>(h.self).staticMs == dt);
    CHECK(h.world.ecs().get<PauseComponent>(h.self).paused);
    CHECK_FALSE(h.world.ecs().get<PauseComponent>(h.other).paused);
    CHECK(h.world.ecs().get<HitTrackerComponent>(h.self).hitCount == 0);
    CHECK(h.world.ecs().get<HitTrackerComponent>(h.self).hitInterval == dt + dt);
    runPauseTick(h.world);
    CHECK_FALSE(h.world.ecs().get<PauseComponent>(h.self).paused);
    CHECK(h.world.ecs().get<HitTrackerComponent>(h.self).hitInterval == dt);
}

TEST_CASE("boss warning timers: scheduled role countdown and application hold without blocking destroyed-owner cleanup")
{
    Harness h;
    setWarning(h.world, 0, 2);
    const Fixed dt = h.world.ecs().singleton<WorldClock>().dtMs;
    const Entity effect = spawnEffectHolder(h.world, h.self);
    const Entity destroyed = spawnActor(h.world, 2, 4, 2);
    auto& actions = h.world.ecs().singleton<ScheduledActions>();
    REQUIRE(actions.actions.empty());
    const uint64_t countdownId = actions.add(h.self, dt + dt, "70"_fx);
    const uint64_t readyId = actions.add(h.other, Fixed{}, "80"_fx);
    const uint64_t effectId = actions.add(effect, dt + dt, "90"_fx);
    const uint64_t destroyedId = actions.add(destroyed, dt, "100"_fx);
    h.world.ecs().destroy(destroyed);
    // destroy 只标记；帧末回收后，下一次 P0 才会看到真正失效的主人句柄。
    REQUIRE(h.world.ecs().alive(destroyed));
    h.world.ecs().flushDestroyed();
    REQUIRE_FALSE(h.world.ecs().alive(destroyed));
    REQUIRE(actions.actions.size() == 4);
    for (uint64_t frame = 1; frame <= 2; ++frame)
    {
        CAPTURE(frame);
        setCallbackFrame(h.world, frame);
        runScheduledAction(h.world);
        // 真正死亡的主人在首个到期帧取消，且不会产生顿帧事实。
        CHECK(std::none_of(actions.actions.begin(), actions.actions.end(), [destroyedId](const ScheduledAction& action) {
            return action.id == destroyedId;
        }));
        const auto& events = h.world.ecs().singleton<EventQueue<HitStopEvent>>().items;
        CHECK(std::none_of(events.begin(), events.end(), [destroyed](const HitStopEvent& event) {
            return event.entity == destroyed;
        }));
        if (frame == 1)
        {
            REQUIRE(actions.actions.size() == 3);
            CHECK(actions.actions[2].id == effectId);
            CHECK(actions.actions[2].owner == effect);
            CHECK(actions.actions[2].dueMs == dt);
            CHECK(h.world.ecs().get<PauseComponent>(effect).freezeMs == Fixed{});
            CHECK(events.empty());
        }
        else
        {
            REQUIRE(actions.actions.size() == 2);
            CHECK(std::none_of(actions.actions.begin(), actions.actions.end(), [effectId](const ScheduledAction& action) {
                return action.id == effectId;
            }));
            CHECK(h.world.ecs().get<PauseComponent>(effect).freezeMs == "90"_fx);
            REQUIRE(events.size() == 1);
            CHECK(events.front().entity == effect);
            CHECK(events.front().freezeMs == "90"_fx);
        }
        CHECK(actions.actions[0].id == countdownId);
        CHECK(actions.actions[0].owner == h.self);
        CHECK(actions.actions[0].dueMs == dt + dt);
        CHECK(actions.actions[1].id == readyId);
        CHECK(actions.actions[1].owner == h.other);
        CHECK(actions.actions[1].dueMs == Fixed{});
        CHECK(h.world.ecs().get<PauseComponent>(h.self).freezeMs == Fixed{});
        CHECK(h.world.ecs().get<PauseComponent>(h.other).freezeMs == Fixed{});
    }
    setCallbackFrame(h.world, 3);
    runScheduledAction(h.world);
    REQUIRE(actions.actions.size() == 1);
    CHECK(actions.actions.front().id == countdownId);
    CHECK(actions.actions.front().owner == h.self);
    CHECK(actions.actions.front().dueMs == dt);
    CHECK(h.world.ecs().get<PauseComponent>(h.self).freezeMs == Fixed{});
    CHECK(h.world.ecs().get<PauseComponent>(h.other).freezeMs == "80"_fx);
    REQUIRE(h.world.ecs().singleton<EventQueue<HitStopEvent>>().items.size() == 2);
    CHECK(h.world.ecs().singleton<EventQueue<HitStopEvent>>().items[1].entity == h.other);
    CHECK(h.world.ecs().singleton<EventQueue<HitStopEvent>>().items[1].freezeMs == "80"_fx);
    setCallbackFrame(h.world, 4);
    runScheduledAction(h.world);
    CHECK(actions.actions.empty());
    CHECK(h.world.ecs().get<PauseComponent>(h.self).freezeMs == "70"_fx);
    REQUIRE(h.world.ecs().singleton<EventQueue<HitStopEvent>>().items.size() == 3);
    CHECK(h.world.ecs().singleton<EventQueue<HitStopEvent>>().items[2].entity == h.self);
    CHECK(h.world.ecs().singleton<EventQueue<HitStopEvent>>().items[2].freezeMs == "70"_fx);
    setCallbackFrame(h.world, 5);
    runScheduledAction(h.world);
    CHECK(actions.actions.empty());
    const auto& finalEvents = h.world.ecs().singleton<EventQueue<HitStopEvent>>().items;
    CHECK(finalEvents.size() == 3);
    for (const Entity owner : {h.self, h.other, effect})
        CHECK(std::count_if(finalEvents.begin(), finalEvents.end(), [owner](const HitStopEvent& event) {
            return event.entity == owner;
        }) == 1);
    CHECK(std::none_of(finalEvents.begin(), finalEvents.end(), [destroyed](const HitStopEvent& event) {
        return event.entity == destroyed;
    }));
}

TEST_CASE("boss warning timers: synchronous damage buff admission ability admission and resource writes remain active")
{
    Harness h;
    setWarning(h.world, 0, 2);
    setCallbackFrame(h.world, 1);
    auto& health = h.world.ecs().get<HealthComponent>(h.self);
    health.mp = "10"_fx;
    const Fixed hp = health.hp;
    health::rules::applyDelta(h.world, h.self, "-17"_fx, HpCause::Hit, h.other);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == hp - "17"_fx);
    auto admitted = makeBuff(nextBuffId());
    admitted.onEnter.push_back(resourceOp(ResourceId::Mp, constVal("9"_fx)));
    admitted.persistent.push_back(flagOp(BuffFlag::SuperArmor));
    const int32_t admittedId = h.add(admitted);
    h.admit(admittedId);
    CHECK(findBuff(h.world, h.self, admittedId) != nullptr);
    CHECK(hasFlag(h.world, h.self, ExtraState::SuperArmor));
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "19"_fx);
    auto triggered = makeBuff(nextBuffId());
    triggered.lifecycle.executeType = 3;
    triggered.activation.beginOn = TriggerPoint::AfterHit;
    triggered.onBegin.push_back(resourceOp(ResourceId::Mp, constVal("4"_fx)));
    h.admit(h.add(triggered));
    h.fire(TriggerPoint::AfterHit);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "23"_fx);
    auto ability = timedAbility();
    ability.events = {TriggerPoint::InitAbility};
    ability.ops.push_back(resourceOp(ResourceId::Mp, constVal("6"_fx)));
    const int32_t abilityId = h.addAbility(ability);
    buff::rules::admitAbility(h.world, h.self, abilityId, h.other);
    REQUIRE(h.world.ecs().get<AbilityListComponent>(h.self).instances.size() == 1);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "29"_fx);
    h.tickBuff();
    runVitalsTick(h.world);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).mp == "29"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.self).hp == hp - "17"_fx);
}
