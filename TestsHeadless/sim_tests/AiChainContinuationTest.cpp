#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/conf/battle/SkillDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/ai/AiRules.h"
#include "mugen/sim/combat/CombatRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/skill/SkillRules.h"

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 使用实际房间和怪物技能链，隔离其它角色的自主行为。
World makeChainWorld()
{
    buff_test::loadAssets();
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    World world;
    WorldSetup setup;
    setup.seed = 31;
    setup.roomId = 2031601;
    setup.aiEnabled = true;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.slot = 0;
    player.camp = 2;
    setup.players.push_back(player);
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

// 按配置找到第一个角色，避免依赖实体创建下标。
Entity findRole(World& world, int32_t configId)
{
    Entity result;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (result.value == 0 && identity.kind == SpawnKind::Role && identity.configId == configId)
            result = entity;
    });
    REQUIRE(result.value != 0);
    return result;
}

// 只放行普通槽 2，经 AI 选择和公共请求路径开始链首。
void startChain(World& world, Entity monster, Entity target)
{
    // 绕过出生当帧的推进门禁，再单独观察选择、提交与时间轴阶段。
    auto& clock = world.ecs().singleton<WorldClock>();
    clock.frame = 1;
    clock.elapsedMs = clock.dtMs;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.kind == SpawnKind::Role && entity != monster && entity != target)
            world.ecs().add(entity, InactiveComponent{});
    });
    ai::rules::ensureBrain(world, monster, world.ecs().get<IdentityComponent>(monster).aiDifficulty);
    auto& brain = world.ecs().get<AiBrainComponent>(monster);
    REQUIRE(brain.aiId == 111000);
    brain.alerted = true;
    brain.target = target;
    REQUIRE(brain.skillIntervalMs.size() == 3);
    brain.skillIntervalMs = {"60000"_fx, "60000"_fx, Fixed{}};
    world.ecs().get<TransformComponent>(target).position = world.ecs().get<TransformComponent>(monster).position;
    world.ecs().get<TransformComponent>(target).position.x += "80"_fx;
    auto& book = world.ecs().get<SkillBookComponent>(monster);
    const int32_t first = book.find({SkillEntryKind::Monster, 2}, 1);
    REQUIRE(first != kNoSkill);
    REQUIRE(book.skills[static_cast<size_t>(first)].configId == 110920);
    book.skills[static_cast<size_t>(first)].aiLoadCd = {};
    book.skills[static_cast<size_t>(first)].aiCheckCd = {};
    ai::rules::updateAgent(world, monster);
    REQUIRE(world.ecs().get<IntentComponent>(monster).aiCastCandidateCount == 1);
    REQUIRE(world.ecs().get<IntentComponent>(monster).aiCastCandidates[0] == first);
    runSkillRequest(world);
    runRoleFsm(world);
    REQUIRE(world.ecs().get<SkillCastComponent>(monster).skill == first);
    REQUIRE(world.ecs().get<RoleStateComponent>(monster).state == RoleStateId::Attack);
}

// 可计数的准备事件，用资源变化观察准备次数及事件后的重新查询。
void addPrepareMp(World& world, Entity monster, buff_test::BuffDefGuard& guard, Fixed amount)
{
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    def.lifecycle.executeType = 3;
    def.activation.beginOn = TriggerPoint::BeforePrepareSkill;
    def.activation.latchOn = static_cast<int32_t>(BuffHook::Begin);
    def.onBegin.push_back(buff_test::resourceOp(ResourceId::Mp, buff_test::constVal(amount)));
    BuffContext context;
    context.applicator = monster;
    context.target = monster;
    buff::rules::admit(world, monster, guard.add(std::move(def)), context);
}
}  // namespace

TEST_SUITE("AiChainContinuation")
{
TEST_CASE("ai continues current monster slot from 110920 to 110900")
{
    auto world = makeChainWorld();
    DrawPolicy policy;
    world.setDrawPolicy(&policy);
    const Entity monster = findRole(world, 20330);
    const Entity target = findRole(world, 101);
    startChain(world, monster, target);
    const auto& book = world.ecs().get<SkillBookComponent>(monster);
    const int32_t first = book.find({SkillEntryKind::Monster, 2}, 1);
    const int32_t next = book.find({SkillEntryKind::Monster, 2}, 2);
    REQUIRE(next != kNoSkill);
    REQUIRE(book.skills[static_cast<size_t>(next)].configId == 110900);
    REQUIRE(skill::rules::resolveCastSkill(world, monster, {SkillEntryKind::Monster, 2}) == next);
    auto& cast = world.ecs().get<SkillCastComponent>(monster);
    REQUIRE_FALSE(cast.allowInterrupt);
    REQUIRE_FALSE(cast.allowExtraInterrupt);
    const auto& clip = conf::Config::instance().getById<ClipDef>(world.ecs().get<ActionTimelineComponent>(monster).clipId);
    REQUIRE(clip.cancel.normalFrame == -1);
    REQUIRE(clip.cancel.extraFrame == -1);

    ai::rules::updateAgent(world, monster);
    const auto& intent = world.ecs().get<IntentComponent>(monster);
    REQUIRE(intent.aiCastCandidateCount == 1);
    CHECK(intent.aiCastCandidates[0] == next);
    CHECK(intent.castSource == CastSource::AiDirect);
    CHECK(cast.skill == first);
    CHECK(cast.nextSkill == kNoSkill);
    runSkillRequest(world);
    REQUIRE(cast.nextSkill == next);
    CHECK(cast.skill == first);
    CHECK_FALSE(cast.switched);
    CHECK(intent.aiCastCandidateCount == 0);
    const auto queuedBook = hashCanonical(book);
    ai::rules::updateAgent(world, monster);
    CHECK(intent.aiCastCandidateCount == 0);
    CHECK(hashCanonical(book) == queuedBook);

    World cloned = world.clone();
    cloned.setDrawPolicy(&policy);
    bool continued = false;
    for (int frame = 0; frame < 600; ++frame)
    {
        FrameInput input;
        input.frame = world.frame() + 1;
        world.tick(input);
        cloned.tick(input);
        REQUIRE(cloned.hash() == world.hash());
        if (world.ecs().get<SkillCastComponent>(monster).skill == next)
        {
            continued = true;
            break;
        }
    }
    REQUIRE(continued);
    CHECK(world.ecs().get<RoleStateComponent>(monster).state == RoleStateId::Attack);
    CHECK(world.ecs().get<SkillCastComponent>(monster).nextSkill == kNoSkill);
}

TEST_CASE("ai continuation prepares once and spends resources only when the next attack starts")
{
    auto world = makeChainWorld();
    DrawPolicy policy;
    world.setDrawPolicy(&policy);
    auto& config = conf::Config::instance();
    test::ScopedConfigOverride firstOverride(config.getById<SkillDef>(110920));
    test::ScopedConfigOverride nextOverride(config.getById<SkillDef>(110900));
    firstOverride.value().costMp = 7;
    firstOverride.value().costEp = 11;
    firstOverride.value().charges = 1;
    nextOverride.value().costMp = 13;
    nextOverride.value().costEp = 17;
    nextOverride.value().charges = 2;
    test::ScopedConfigOverride gateOverride(config.getById<SkillAiDef>(110920));
    auto& gate = gateOverride.value();
    gate.mustAll = {-1};
    gate.mustAny = {-1};
    gate.prob = 100;
    gate.checkCd = 123;
    const Entity monster = findRole(world, 20330);
    const Entity target = findRole(world, 101);
    auto& health = world.ecs().get<HealthComponent>(monster);
    health.mp = "100"_fx;
    health.ep = "100"_fx;
    auto& stats = world.ecs().get<StatsComponent>(monster);
    REQUIRE(stats.finalStat(BuffStat::MpCostScale) == "1"_fx);
    REQUIRE(stats.finalStat(BuffStat::EpCostScale) == "1"_fx);
    // 本用例只观察施法扣费，关闭与施法无关的自动 MP 回复。
    stats.mods.push_back({static_cast<int32_t>(BuffStat::MpRecoveryScale), "-1"_fx, 0, false});
    REQUIRE(stats.finalStat(BuffStat::MpRecoveryScale) == Fixed{});
    startChain(world, monster, target);
    REQUIRE(health.mp == "93"_fx);
    REQUIRE(health.ep == "89"_fx);
    auto& book = world.ecs().get<SkillBookComponent>(monster);
    const int32_t first = book.find({SkillEntryKind::Monster, 2}, 1);
    const int32_t next = book.find({SkillEntryKind::Monster, 2}, 2);
    REQUIRE(next != kNoSkill);
    auto& nextRuntime = book.skills[static_cast<size_t>(next)];
    nextRuntime.aiConfigId = gate.id;
    nextRuntime.aiUseCount = 3;
    nextRuntime.aiLoadCd = {};
    nextRuntime.aiCheckCd = {};
    REQUIRE(nextRuntime.releaseCount == 2);
    buff_test::BuffDefGuard prepareBuff;
    addPrepareMp(world, monster, prepareBuff, "3"_fx);
    const uint64_t beforeQuery = world.hash();
    REQUIRE(skill::rules::queryCastAvailability(world, monster, next, CastSource::AiDirect) == skill::rules::CastAvailability::Ok);
    CHECK(world.hash() == beforeQuery);
    auto& brain = world.ecs().get<AiBrainComponent>(monster);
    auto expectedIntervals = brain.skillIntervalMs;
    const Fixed dt = world.ecs().singleton<WorldClock>().dtMs;
    auto& intent = world.ecs().get<IntentComponent>(monster);
    Fixed expectedChangeTargetMs = brain.changeTargetMs;
    SUBCASE("without taunt the target timer advances")
    {
        expectedChangeTargetMs += dt;
    }
    SUBCASE("taunt restores a lost target before continuation and freezes the target timer")
    {
        // 以自身表示尚无目标，续招必须先取得嘲讽施加者。
        brain.target = monster;
        intent.target = monster;
        world.ecs().get<TauntTableComponent>(monster).entries.push_back({target, "1"_fx});
    }

    ai::rules::updateAgent(world, monster);
    REQUIRE(world.ecs().get<IntentComponent>(monster).aiCastCandidateCount == 1);
    CHECK(intent.aiCastCandidates[0] == next);
    CHECK(intent.target == target);
    CHECK(brain.target == target);
    CHECK(brain.changeTargetMs == expectedChangeTargetMs);
    CHECK(health.mp == "96"_fx);
    CHECK(health.ep == "89"_fx);
    CHECK(nextRuntime.releaseCount == 2);
    CHECK(nextRuntime.aiUseCount == 2);
    CHECK(nextRuntime.aiCheckCd == "123"_fx);
    for (auto& interval : expectedIntervals)
        interval -= dt;
    CHECK(brain.skillIntervalMs == expectedIntervals);
    runSkillRequest(world);
    REQUIRE(world.ecs().get<SkillCastComponent>(monster).nextSkill == next);
    CHECK(intent.aiCastCandidateCount == 0);
    CHECK(intent.aiCastCandidates[0] == 0);
    runSkillRequest(world);
    CHECK(health.mp == "96"_fx);
    CHECK(health.ep == "89"_fx);
    CHECK(nextRuntime.releaseCount == 2);
    CHECK(nextRuntime.aiUseCount == 2);
    ai::rules::updateAgent(world, monster);
    CHECK(world.ecs().get<IntentComponent>(monster).aiCastCandidateCount == 0);
    CHECK(health.mp == "96"_fx);
    CHECK(nextRuntime.aiUseCount == 2);
    for (auto& interval : expectedIntervals)
        interval -= dt;
    CHECK(brain.skillIntervalMs == expectedIntervals);

    bool continued = false;
    for (int frame = 0; frame < 600; ++frame)
    {
        world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
        REQUIRE(nextRuntime.aiUseCount == 2);
        if (world.ecs().get<SkillCastComponent>(monster).skill == next)
        {
            continued = true;
            break;
        }
        REQUIRE(health.mp == "96"_fx);
        REQUIRE(health.ep == "89"_fx);
        REQUIRE(nextRuntime.releaseCount == 2);
    }
    REQUIRE(continued);
    CHECK(health.mp == "83"_fx);
    CHECK(health.ep == "72"_fx);
    CHECK(nextRuntime.releaseCount == 1);
    CHECK(book.skills[static_cast<size_t>(first)].releaseCount == 0);
}

TEST_CASE("ai continuation preserves hit warning and cast-state gates")
{
    auto world = makeChainWorld();
    DrawPolicy policy;
    world.setDrawPolicy(&policy);
    const Entity monster = findRole(world, 20330);
    const Entity target = findRole(world, 101);
    startChain(world, monster, target);
    auto& cast = world.ecs().get<SkillCastComponent>(monster);
    const auto& book = world.ecs().get<SkillBookComponent>(monster);
    const int32_t first = cast.skill;
    const int32_t next = book.find({SkillEntryKind::Monster, 2}, 2);
    REQUIRE(next != kNoSkill);
    auto& intent = world.ecs().get<IntentComponent>(monster);
    const auto& hits = conf::Config::instance().table<HitDef>();
    const auto hit = std::find_if(hits.begin(), hits.end(), [](const HitDef& row) { return row.hitType == 1; });
    REQUIRE(hit != hits.end());

    SUBCASE("a pending hit consumes the prepared request without committing")
    {
        ai::rules::updateAgent(world, monster);
        REQUIRE(intent.aiCastCandidateCount == 1);
        world.ecs().get<HitStateComponent>(monster).pendingHitDefId = hit->id;
        runSkillRequest(world);
        CHECK(intent.aiCastCandidateCount == 0);
        CHECK(cast.nextSkill == kNoSkill);
        CHECK(cast.skill == first);
    }
    SUBCASE("a forced hit interruption clears the queued continuation")
    {
        ai::rules::updateAgent(world, monster);
        runSkillRequest(world);
        REQUIRE(cast.nextSkill == next);
        combat::rules::HitContext context;
        context.effect = target;
        context.attacker = target;
        context.target = monster;
        context.hit = &*hit;
        combat::rules::requestHitReaction(world, context);
        runRoleFsm(world);
        REQUIRE(world.ecs().get<RoleStateComponent>(monster).state == RoleStateId::Hit);
        ai::rules::updateAgent(world, monster);
        runSkillRequest(world);
        CHECK(cast.skill == kNoSkill);
        CHECK(cast.nextSkill == kNoSkill);
        CHECK(intent.aiCastCandidateCount == 0);
    }
    SUBCASE("boss warning blocks continuation preparation and commit until resume")
    {
        world.ecs().singleton<WorldClock>().frame = 1;
        auto& warning = world.ecs().singleton<sim::RoomState>().warning;
        warning.phase = BossWarningPhase::BossBlocking;
        warning.startFrame = 0;
        warning.durationFrames = 10;
        REQUIRE(room::rules::roleUpdatesBlocked(world, monster));
        const auto beforeBrain = hashCanonical(world.ecs().get<AiBrainComponent>(monster));
        const auto beforeBook = hashCanonical(book);
        runAi(world);
        runSkillRequest(world);
        runRoleFsm(world);
        runTimelineRoles(world);
        CHECK(hashCanonical(world.ecs().get<AiBrainComponent>(monster)) == beforeBrain);
        CHECK(hashCanonical(book) == beforeBook);
        CHECK(intent.aiCastCandidateCount == 0);
        CHECK(cast.skill == first);
        CHECK(cast.nextSkill == kNoSkill);
        warning.phase = BossWarningPhase::Inactive;
        runAi(world);
        REQUIRE(intent.aiCastCandidateCount == 1);
        runSkillRequest(world);
        CHECK(cast.nextSkill == next);
    }
    SUBCASE("hitstop permits one buffer but freezes attack switching and timeline")
    {
        world.ecs().get<PauseComponent>(monster).paused = true;
        ai::rules::updateAgent(world, monster);
        runSkillRequest(world);
        REQUIRE(cast.nextSkill == next);
        const auto timeline = hashCanonical(world.ecs().get<ActionTimelineComponent>(monster));
        runRoleFsm(world);
        runTimelineRoles(world);
        ai::rules::updateAgent(world, monster);
        CHECK(intent.aiCastCandidateCount == 0);
        CHECK(cast.skill == first);
        CHECK(cast.nextSkill == next);
        CHECK(hashCanonical(world.ecs().get<ActionTimelineComponent>(monster)) == timeline);
    }
    SUBCASE("a switched cast cannot prepare another continuation")
    {
        cast.switched = true;
        ai::rules::updateAgent(world, monster);
        CHECK(intent.aiCastCandidateCount == 0);
        CHECK(cast.nextSkill == kNoSkill);
    }
    SUBCASE("an existing cancel window switches through the FSM and defers the first clip")
    {
        cast.allowInterrupt = true;
        ai::rules::updateAgent(world, monster);
        REQUIRE(intent.aiCastCandidateCount == 1);
        runSkillRequest(world);
        REQUIRE(cast.nextSkill == next);
        REQUIRE(cast.switched);
        runRoleFsm(world);
        REQUIRE(cast.skill == next);
        CHECK(cast.nextSkill == kNoSkill);
        auto& timeline = world.ecs().get<ActionTimelineComponent>(monster);
        REQUIRE(timeline.deferAdvance);
        CHECK(timeline.clipMs == Fixed{});
        runTimelineRoles(world);
        CHECK_FALSE(timeline.deferAdvance);
        CHECK(timeline.clipMs == Fixed{});
    }
    SUBCASE("an attack without a live skill cannot prepare a continuation")
    {
        cast.skill = kNoSkill;
        ai::rules::updateAgent(world, monster);
        CHECK(intent.aiCastCandidateCount == 0);
    }
    SUBCASE("an unavailable next step cannot prepare or select another slot")
    {
        auto& nextRuntime = world.ecs().get<SkillBookComponent>(monster).skills[static_cast<size_t>(next)];
        nextRuntime.releaseCount = 0;
        nextRuntime.cd = "1000"_fx;
        const auto beforeBook = hashCanonical(book);
        ai::rules::updateAgent(world, monster);
        CHECK(intent.aiCastCandidateCount == 0);
        CHECK(cast.nextSkill == kNoSkill);
        CHECK(hashCanonical(book) == beforeBook);
    }
    SUBCASE("a SkillAi load cooldown blocks continuation without consuming an attempt")
    {
        auto& nextRuntime = world.ecs().get<SkillBookComponent>(monster).skills[static_cast<size_t>(next)];
        nextRuntime.aiConfigId = 110920;
        nextRuntime.aiLoadCd = "1000"_fx;
        nextRuntime.aiUseCount = 3;
        const auto beforeBook = hashCanonical(book);
        ai::rules::updateAgent(world, monster);
        CHECK(intent.aiCastCandidateCount == 0);
        CHECK(cast.nextSkill == kNoSkill);
        CHECK(hashCanonical(book) == beforeBook);
    }
    SUBCASE("no valid opponent cannot prepare a continuation")
    {
        world.ecs().get<HealthComponent>(target).dead = true;
        ai::rules::updateAgent(world, monster);
        CHECK(intent.aiCastCandidateCount == 0);
        CHECK(cast.nextSkill == kNoSkill);
    }
}

TEST_CASE("ai continuation rechecks availability after BeforePrepareSkill before consuming an AI attempt")
{
    auto world = makeChainWorld();
    DrawPolicy policy;
    world.setDrawPolicy(&policy);
    const Entity monster = findRole(world, 20330);
    const Entity target = findRole(world, 101);
    startChain(world, monster, target);
    auto& config = conf::Config::instance();
    test::ScopedConfigOverride nextOverride(config.getById<SkillDef>(110900));
    nextOverride.value().costMp = 10;
    test::ScopedConfigOverride gateOverride(config.getById<SkillAiDef>(110920));
    gateOverride.value().mustAll = {-1};
    gateOverride.value().mustAny = {-1};
    gateOverride.value().prob = 100;
    gateOverride.value().checkCd = 123;
    auto& book = world.ecs().get<SkillBookComponent>(monster);
    const int32_t next = book.find({SkillEntryKind::Monster, 2}, 2);
    REQUIRE(next != kNoSkill);
    auto& runtime = book.skills[static_cast<size_t>(next)];
    runtime.aiConfigId = gateOverride.value().id;
    runtime.aiUseCount = 3;
    auto& health = world.ecs().get<HealthComponent>(monster);
    health.mp = "40"_fx;
    buff_test::BuffDefGuard prepareBuff;
    addPrepareMp(world, monster, prepareBuff, "-40"_fx);
    REQUIRE(skill::rules::queryCastAvailability(world, monster, next, CastSource::AiDirect) == skill::rules::CastAvailability::Ok);
    ai::rules::updateAgent(world, monster);
    CHECK(health.mp == Fixed{});
    CHECK(runtime.aiUseCount == 3);
    CHECK(runtime.aiCheckCd == Fixed{});
    CHECK(world.ecs().get<IntentComponent>(monster).aiCastCandidateCount == 0);
    CHECK(world.ecs().get<SkillCastComponent>(monster).nextSkill == kNoSkill);
}
}
