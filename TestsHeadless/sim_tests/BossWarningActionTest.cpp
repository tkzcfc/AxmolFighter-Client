#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/MotionPlayer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/ai/AiRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/skill/TimelineRules.h"

#include <algorithm>
#include <array>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 临时配置仅在本用例存在，且不覆盖真实行。
template <typename T>
class ScopedWarningRow
{
public:
    // 插入一条已解析的有效测试配置。
    explicit ScopedWarningRow(T row) : m_id(row.id)
    {
        auto& rows = table();
        const auto it = std::lower_bound(rows.begin(), rows.end(), m_id,
                                        [](const T& value, int32_t id) { return value.id < id; });
        REQUIRE((it == rows.end() || it->id != m_id));
        rows.insert(it, std::move(row));
    }

    // 用例结束后恢复配置表。
    ~ScopedWarningRow() { std::erase_if(table(), [this](const T& row) { return row.id == m_id; }); }
    ScopedWarningRow(const ScopedWarningRow&) = delete;
    ScopedWarningRow& operator=(const ScopedWarningRow&) = delete;

private:
    // 只修改测试进程中的配置表。
    static std::vector<T>& table()
    {
        return const_cast<std::vector<T>&>(conf::Config::instance().table<T>());
    }

    // 本实例拥有的临时行标识。
    int32_t m_id;
};

// 加载实际配置与动作资源，但不启动房间导演状态机。
World warningWorld(bool aiEnabled = false)
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.seed = 31;
    setup.mode = WorldMode::Battle;
    setup.aiEnabled = aiEnabled;
    World world;
    REQUIRE(world.init(setup));
    return world;
}

// 使用正式工厂，非玩家槽位避免引入输入缓冲测试的依赖。
Entity warningRole(World& world, EntityCamp camp = EntityCamp::Our, int32_t configId = 101,
                   SpawnStage stage = SpawnStage::Room)
{
    SpawnRequest request;
    request.kind = SpawnKind::Role;
    request.configId = configId;
    request.camp = static_cast<int32_t>(camp);
    request.level = 1;
    return life::rules::materialize(world, request, stage);
}

// 每次推进完整调度表，保留真实的碰撞、伤害与清理顺序。
void warningTick(World& world)
{
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

// 模拟 P10 刚写入的入口事实，入口帧已执行完角色更新。
void armWarning(World& world, uint64_t durationFrames)
{
    auto& warning = world.ecs().singleton<mugen::sim::RoomState>().warning;
    warning.phase = BossWarningPhase::BossBlocking;
    warning.startFrame = world.frame();
    warning.durationFrames = durationFrames;
}

// 规范序列化比较可覆盖数组、事件位与未显式列举的缓存字段。
template <typename T>
uint64_t warningStateHash(const T& value)
{
    ByteBuffer bytes;
    BinaryWriter writer(bytes);
    writer.write(value);
    writer.finish();
    REQUIRE(bytes.len() > 0);
    return xxh64(bytes.data(), bytes.len());
}

// 返回真实基础攻击在技能簿内的运行下标。
int32_t warningAttack(World& world, Entity role)
{
    const int32_t index = world.ecs().get<SkillBookComponent>(role).find(basicActionKey(conf::EnumBasicAction::Attack), 1);
    REQUIRE(index != kNoSkill);
    return index;
}

// 无限待机片段隔离其它 cue、片段退出与取消窗口。
ClipDef warningRoleClip()
{
    ClipDef clip;
    clip.id = 99091001;
    clip.motion = std::string("stand");
    clip.rate = "1"_fx;
    clip.loops = "-1"_fx;
    clip.displacementId = -1;
    return clip;
}

// 特效复用实际角色骨骼，使动作与受击几何始终有有效资源。
EffectDef warningEffectDef(int32_t id, int32_t clipId)
{
    EffectDef effect;
    effect.id = id;
    effect.clips = {clipId};
    effect.resSpineId = conf::Config::instance().get<RoleDef>(101).resSpineId;
    effect.positionType = 2;
    effect.orientationX = 2;
    effect.autoRelease = 1;
    return effect;
}

// 从正式特效入口装配，保留主人关系。
Entity warningEffect(World& world, Entity owner, int32_t configId)
{
    SpawnRequest request;
    request.kind = SpawnKind::Effect;
    request.configId = configId;
    request.owner = owner;
    request.vectorX = "1"_fx;
    request.position = world.ecs().get<TransformComponent>(owner).position;
    return life::rules::materialize(world, request, SpawnStage::RoleTimeline);
}

// 从真实动作中挑选有效攻击姿态；只用于预先建立持续接触的夹具。
void holdNativeAttackPose(World& world, Entity effect)
{
    auto& motion = world.ecs().get<MotionStateComponent>(effect);
    MotionPlayer player;
    REQUIRE(player.bind(motion.motionFile));
    REQUIRE(player.play(motion.motionName, motion.entryId, motion.loop));
    int32_t attackAtMs = -1;
    for (int32_t time = 0; time <= player.getDurationMs(); ++time)
    {
        player.seek(time);
        std::vector<const DamageBox*> attack, hurt;
        player.boxesAt(attack, hurt);
        if (!attack.empty())
        {
            attackAtMs = time;
            break;
        }
    }
    REQUIRE(attackAtMs >= 0);
    motion.timeMs = Fixed::fromInt(attackAtMs);
    motion.rate = {};
    runHitbox(world);
    REQUIRE_FALSE(world.ecs().get<HitboxesComponent>(effect).attack.empty());
}

// 查找真实碰撞阶段登记的持续接触。
bool warningContinue(const World& world, Entity attacker, Entity target)
{
    const auto& events = world.ecs().singleton<EventQueue<ContactEvent>>().items;
    return std::any_of(events.begin(), events.end(), [&](const ContactEvent& event) {
        return event.a == attacker && event.b == target && event.phase == ContactPhase::Continue;
    });
}
}  // namespace

TEST_CASE("boss warning action: precommitted cast and deferred role timeline resume after the last blocked frame")
{
    auto world = warningWorld();
    const Entity role = warningRole(world);
    warningTick(world);
    const int32_t attack = warningAttack(world, role);
    skill::rules::beginCast(world, role, attack, true);
    auto& state = world.ecs().get<RoleStateComponent>(role);
    state.prev = RoleStateId::Run;
    REQUIRE(world.ecs().get<ActionTimelineComponent>(role).deferAdvance);
    const auto stateHash = warningStateHash(state);
    const auto castHash = warningStateHash(world.ecs().get<SkillCastComponent>(role));
    const auto timelineHash = warningStateHash(world.ecs().get<ActionTimelineComponent>(role));
    armWarning(world, 3);
    for (int i = 0; i < 3; ++i)
    {
        warningTick(world);
        CHECK(warningStateHash(state) == stateHash);
        CHECK(warningStateHash(world.ecs().get<SkillCastComponent>(role)) == castHash);
        CHECK(warningStateHash(world.ecs().get<ActionTimelineComponent>(role)) == timelineHash);
    }
    warningTick(world);
    CHECK(state.state == RoleStateId::Attack);
    CHECK(state.prev == RoleStateId::Idle);
    CHECK_FALSE(world.ecs().get<ActionTimelineComponent>(role).deferAdvance);
}

TEST_CASE("boss warning action: queued next cast is not switched until role updates resume")
{
    auto world = warningWorld();
    const Entity role = warningRole(world);
    warningTick(world);
    const int32_t attack = warningAttack(world, role);
    skill::rules::beginCast(world, role, attack, true);
    world.ecs().get<RoleStateComponent>(role).state = RoleStateId::Attack;
    auto& cast = world.ecs().get<SkillCastComponent>(role);
    cast.nextSkill = attack;
    cast.nextCastKey = InputKey::Attack;
    cast.switched = true;
    const auto before = warningStateHash(cast);
    armWarning(world, 2);
    warningTick(world);
    warningTick(world);
    CHECK(warningStateHash(cast) == before);
    warningTick(world);
    CHECK_FALSE(cast.switched);
    CHECK(cast.nextSkill == kNoSkill);
    CHECK(cast.skill == attack);
    CHECK(cast.castKey == InputKey::Attack);
}

TEST_CASE("boss warning action: prepared requests are preserved without consumption or casting")
{
    auto world = warningWorld();
    const Entity role = warningRole(world);
    warningTick(world);
    auto& intent = world.ecs().get<IntentComponent>(role);
    const int32_t attack = warningAttack(world, role);
    SUBCASE("prepared AI request")
    {
        intent.aiCastCandidates[0] = attack;
        intent.aiCastCandidateCount = 1;
    }
    SUBCASE("direct request") { intent.presetSkillIndex = attack; }
    const auto before = warningStateHash(intent);
    armWarning(world, 2);
    warningTick(world);
    warningTick(world);
    CHECK(warningStateHash(intent) == before);
    CHECK(world.ecs().get<SkillCastComponent>(role).skill == kNoSkill);
    warningTick(world);
    CHECK(intent.aiCastCandidateCount == 0);
    CHECK(intent.presetSkillIndex == kNoSkill);
    CHECK(world.ecs().get<SkillCastComponent>(role).skill == attack);
}

TEST_CASE("boss warning action: pending hit cannot enter the FSM even during ordinary hitstop")
{
    auto world = warningWorld();
    const Entity role = warningRole(world);
    warningTick(world);
    auto& state = world.ecs().get<RoleStateComponent>(role);
    state.prev = RoleStateId::Run;
    auto& hit = world.ecs().get<HitStateComponent>(role);
    hit.pendingHitDefId = conf::Config::instance().get<EffectDef>(980012).hitId;
    hit.pendingDisplacementId = -1;
    hit.pendingTowardX = 1;
    auto& pause = world.ecs().get<PauseComponent>(role);
    pause.freezeMs = "1000"_fx;
    pause.paused = true;
    const auto stateHash = warningStateHash(state);
    const auto hitHash = warningStateHash(hit);
    armWarning(world, 2);
    warningTick(world);
    warningTick(world);
    CHECK(warningStateHash(state) == stateHash);
    CHECK(warningStateHash(hit) == hitHash);
    warningTick(world);
    CHECK(state.state == RoleStateId::Hit);
    CHECK(hit.enterPending);
    CHECK(hit.pendingHitDefId != 0);
    pause.freezeMs = {};
    pause.paused = false;
    warningTick(world);
    CHECK_FALSE(hit.enterPending);
    CHECK(hit.pendingHitDefId == 0);
}

TEST_CASE("boss warning action: external death is accepted while its FSM transition waits through warning and hitstop")
{
    auto world = warningWorld();
    const Entity role = warningRole(world);
    warningTick(world);
    world.ecs().get<RoleStateComponent>(role).prev = RoleStateId::Run;
    world.ecs().get<PauseComponent>(role).freezeMs = "1000"_fx;
    armWarning(world, 2);
    const Fixed hp = world.ecs().get<HealthComponent>(role).hp;
    health::rules::applyDelta(world, role, -hp, HpCause::Cost, {});
    REQUIRE(world.ecs().get<HealthComponent>(role).dead);
    for (int i = 0; i < 2; ++i)
    {
        warningTick(world);
        const auto& state = world.ecs().get<RoleStateComponent>(role);
        CHECK(state.state == RoleStateId::Idle);
        CHECK(state.prev == RoleStateId::Run);
        CHECK(state.deathRequested);
        CHECK(state.deathAnnounced);
        CHECK_FALSE(world.ecs().get<HitStateComponent>(role).enterPending);
        CHECK(world.ecs().singleton<EventQueue<DeathRequest>>().items.empty());
    }
    warningTick(world);
    CHECK(world.ecs().get<RoleStateComponent>(role).state == RoleStateId::Death);
    CHECK(world.ecs().get<HitStateComponent>(role).enterPending);
}

TEST_CASE("boss warning action: locomotion displacement logical motion and hit reaction freeze then resume")
{
    auto world = warningWorld();
    const Entity role = warningRole(world);
    warningTick(world);
    auto& state = world.ecs().get<RoleStateComponent>(role);
    auto& displacement = world.ecs().get<DisplacementComponent>(role);
    auto& motion = world.ecs().get<MotionStateComponent>(role);
    SUBCASE("locomotion")
    {
        state.state = state.prev = RoleStateId::Run;
        motion.motionName = "walk";
        auto& move = world.ecs().get<IntentComponent>(role).move;
        move.mode = MoveMode::Run;
        move.quadrant = ControlQuadrant::DownLeft;
        move.angle = 0;
        displacement.velocity.x = "40"_fx;
    }
    SUBCASE("airborne hit reaction")
    {
        REQUIRE(conf::Config::instance().get<RoleDef>(101).rigidity > 0);
        state.state = state.prev = RoleStateId::HitUp;
        world.ecs().get<HitStateComponent>(role).rigidity = {};
        displacement.noFloorBounce = false;
        displacement.brake = displacement.air = displacement.floor = displacement.lie = false;
        motion.completedLoops = 0;
        motion.completedThisFrame = false;
    }
    const auto stateHash = warningStateHash(state);
    const auto displacementHash = warningStateHash(displacement);
    const auto motionHash = warningStateHash(motion);
    const auto transform = world.ecs().get<TransformComponent>(role);
    armWarning(world, 3);
    for (int i = 0; i < 3; ++i)
    {
        warningTick(world);
        CHECK(warningStateHash(state) == stateHash);
        CHECK(warningStateHash(displacement) == displacementHash);
        CHECK(warningStateHash(motion) == motionHash);
        CHECK(warningStateHash(world.ecs().get<TransformComponent>(role)) == warningStateHash(transform));
    }
    warningTick(world);
    CHECK(displacement.elapsedMs > Fixed{});
    CHECK(warningStateHash(motion) != motionHash);
    if (state.state == RoleStateId::Run)
    {
        CHECK(world.ecs().get<TransformComponent>(role).position.x < transform.position.x);
        CHECK(world.ecs().get<TransformComponent>(role).towardX == -1);
        CHECK(displacement.velocity.x < Fixed{});
    }
    else
        CHECK(displacement.noFloorBounce);
}

TEST_CASE("boss warning action: autonomous AI waits before brain creation and agent updates")
{
    auto world = warningWorld(true);
    const Entity own = warningRole(world);
    const auto& room = conf::Config::instance().get<conf::RoomConfig>(2010101);
    const auto monsterId = std::find_if(room.monsterIds.begin(), room.monsterIds.end(), [](int32_t id) {
        const auto* row = conf::Config::instance().find<RoleDef>(id);
        return row && !row->aiId.empty() && row->roleType >= 2;
    });
    REQUIRE(monsterId != room.monsterIds.end());
    const Entity monster = warningRole(world, EntityCamp::Enemy, *monsterId);
    world.ecs().get<IdentityComponent>(own).playerSlot = 0;
    world.ecs().get<TransformComponent>(own).position.x = "10"_fx;
    SUBCASE("brain is not created") { CHECK_FALSE(world.ecs().has<AiBrainComponent>(monster)); }
    SUBCASE("existing agent does not acquire a target") { ai::rules::ensureBrain(world, monster, 1); }
    const bool hadBrain = world.ecs().has<AiBrainComponent>(monster);
    armWarning(world, 2);
    for (int i = 0; i < 2; ++i)
    {
        warningTick(world);
        CHECK(world.ecs().has<AiBrainComponent>(monster) == hadBrain);
        if (const auto* brain = world.ecs().tryGet<AiBrainComponent>(monster))
        {
            CHECK_FALSE(brain->alerted);
            CHECK(brain->target == monster);
            CHECK(brain->lastAction == ai::AiAction::Idle);
        }
        CHECK(world.ecs().get<SkillCastComponent>(monster).skill == kNoSkill);
    }
    warningTick(world);
    REQUIRE(world.ecs().has<AiBrainComponent>(monster));
    CHECK(world.ecs().get<AiBrainComponent>(monster).alerted);
    CHECK(world.ecs().get<AiBrainComponent>(monster).target == own);
}

TEST_CASE("boss warning action: owned effects advance follow resample and expire while their role is frozen")
{
    auto world = warningWorld();
    const Entity owner = warningRole(world);
    EffectClipDef clip;
    clip.id = 99091002;
    clip.motion = std::string("stand");
    clip.rate = "1"_fx;
    clip.loops = "-1"_fx;
    clip.displacementId = -1;
    ScopedWarningRow<EffectClipDef> clipGuard(clip);
    ScopedWarningRow<EffectDef> effectGuard(warningEffectDef(99091003, clip.id));
    const Entity moving = warningEffect(world, owner, 99091003);
    const Entity following = warningEffect(world, owner, 99091003);
    const Entity expiring = warningEffect(world, owner, 99091003);
    world.ecs().add(following, FollowComponent{owner, 1});
    world.ecs().get<TransformComponent>(following).position.x = "500"_fx;
    world.ecs().get<ActionTimelineComponent>(expiring).animationEnd = true;
    world.ecs().get<DisplacementComponent>(moving).velocity.x = "60"_fx;
    const auto ownerTransform = warningStateHash(world.ecs().get<TransformComponent>(owner));
    armWarning(world, 3);
    for (int i = 0; i < 3; ++i)
    {
        warningTick(world);
        CHECK(warningStateHash(world.ecs().get<TransformComponent>(owner)) == ownerTransform);
        CHECK(world.ecs().get<ActionTimelineComponent>(moving).clipMs > Fixed{});
        CHECK(world.ecs().get<MotionStateComponent>(moving).timeMs > Fixed{});
        CHECK(world.ecs().get<DisplacementComponent>(moving).elapsedMs > Fixed{});
        CHECK(world.ecs().get<TransformComponent>(moving).position.x > Fixed{});
        CHECK(world.ecs().get<HitboxesComponent>(moving).sampledFrame == world.frame());
        CHECK_FALSE(world.ecs().get<HitboxesComponent>(moving).damage.empty());
        CHECK(world.ecs().get<TransformComponent>(following).position.x ==
              world.ecs().get<TransformComponent>(owner).position.x);
        CHECK_FALSE(world.ecs().alive(expiring));
    }
}

TEST_CASE("boss warning action: cached attack and hurt contacts keep damaging through warning and snapshot replay")
{
    auto world = warningWorld();
    const Entity owner = warningRole(world);
    const Entity target = warningRole(world, EntityCamp::Enemy);
    warningTick(world);
    auto effectRow = conf::Config::instance().get<EffectDef>(980012);
    REQUIRE_FALSE(effectRow.clips.empty());
    auto clip = conf::Config::instance().get<EffectClipDef>(effectRow.clips.front());
    auto hit = conf::Config::instance().get<HitDef>(effectRow.hitId);
    clip.id = 99091002;
    clip.loops = "-1"_fx;
    clip.rate = "1"_fx;
    clip.cues.clear();
    clip.displacementId = -1;
    clip.displacementPolicy = {};
    clip.control = {};
    hit.id = 99091004;
    hit.hitType = 0;
    hit.hitCounts = -1;
    hit.hitInterval = 0;
    hit.hitMust = 1;
    hit.hurtRate = "1"_fx;
    hit.freezeTime = hit.freezeTimeControlEffect = hit.freezeTimeControlRole = hit.freezeTimeDelay = 0;
    hit.displacementId = hit.airDisplacementId = hit.floorDisplacementId = -1;
    effectRow.id = 99091003;
    effectRow.clips = {clip.id};
    effectRow.hitId = hit.id;
    effectRow.hitTarget = static_cast<int32_t>(EffectHitTarget::Enemy);
    effectRow.autoRelease = 1;
    effectRow.follow = 0;
    effectRow.nextEffectId = 0;
    effectRow.buffId.clear();
    effectRow.buffAllId = 0;
    effectRow.debuffId.clear();
    effectRow.hitEffectIds.clear();
    effectRow.specialabilityId = effectRow.specialabilityAllId = 0;
    ScopedWarningRow<EffectClipDef> clipGuard(clip);
    ScopedWarningRow<HitDef> hitGuard(hit);
    ScopedWarningRow<EffectDef> effectGuard(effectRow);
    const Entity effect = warningEffect(world, owner, effectRow.id);
    holdNativeAttackPose(world, effect);
    world.ecs().get<StatsComponent>(owner).base[static_cast<size_t>(StatId::BaseDamage)] = "100"_fx;
    world.ecs().get<StatsComponent>(target).base[static_cast<size_t>(StatId::Hp)] = "1000000"_fx;
    auto& health = world.ecs().get<HealthComponent>(target);
    health.hp = health.maxHp = "1000000"_fx;

    // 用实际攻击姿态建立稳定重叠，角色缓存的两种数组均必须跨警告保留。
    const auto nativeAttack = world.ecs().get<HitboxesComponent>(effect).attack;
    for (const Entity role : {owner, target})
    {
        auto& boxes = world.ecs().get<HitboxesComponent>(role);
        boxes.attack = nativeAttack;
        boxes.damage = nativeAttack;
    }
    runCollision(world);
    world.ecs().singleton<EventQueue<ContactEvent>>().clear();
    const auto ownerBoxes = warningStateHash(world.ecs().get<HitboxesComponent>(owner));
    const auto targetBoxes = warningStateHash(world.ecs().get<HitboxesComponent>(target));
    armWarning(world, 3);
    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    World cloned = world.clone();
    REQUIRE(restored.hash() == world.hash());
    REQUIRE(cloned.hash() == world.hash());
    for (int i = 0; i < 3; ++i)
    {
        const Fixed beforeHp = world.ecs().get<HealthComponent>(target).hp;
        warningTick(world);
        warningTick(restored);
        warningTick(cloned);
        CHECK(restored.hash() == world.hash());
        CHECK(cloned.hash() == world.hash());
        CHECK(world.ecs().get<HealthComponent>(target).hp < beforeHp);
        CHECK(world.ecs().get<HitStateComponent>(target).pendingHitDefId == hit.id);
        CHECK(world.ecs().get<RoleStateComponent>(target).state == RoleStateId::Idle);
        CHECK(warningStateHash(world.ecs().get<HitboxesComponent>(owner)) == ownerBoxes);
        CHECK(warningStateHash(world.ecs().get<HitboxesComponent>(target)) == targetBoxes);
        CHECK(world.ecs().get<HitboxesComponent>(effect).sampledFrame == world.frame());
        runCollision(world);
        CHECK(warningContinue(world, owner, target));
        CHECK(warningContinue(world, target, owner));
        CHECK(warningContinue(world, effect, target));
        world.ecs().singleton<EventQueue<ContactEvent>>().clear();
    }
    warningTick(world);
    warningTick(restored);
    warningTick(cloned);
    CHECK(restored.hash() == world.hash());
    CHECK(cloned.hash() == world.hash());
    CHECK(world.ecs().get<RoleStateComponent>(target).state == RoleStateId::Hit);
}

TEST_CASE("boss warning action: newborn role geometry stays empty until its first eligible resumed pass")
{
    auto world = warningWorld();
    armWarning(world, 3);
    warningTick(world);
    const Entity newborn = warningRole(world);
    const auto& boxes = world.ecs().get<HitboxesComponent>(newborn);
    REQUIRE(boxes.attack.empty());
    REQUIRE(boxes.damage.empty());
    for (int i = 0; i < 2; ++i)
    {
        warningTick(world);
        CHECK(boxes.attack.empty());
        CHECK(boxes.damage.empty());
        CHECK(boxes.sampledFrame == 0);
    }
    warningTick(world);
    CHECK_FALSE(boxes.damage.empty());
    CHECK(boxes.sampledFrame == world.frame());

    // 警告已到期，但生命周期阶段新生的角色仍不能在出生帧提前采样。
    const Entity late = warningRole(world, EntityCamp::Our, 101, SpawnStage::Lifecycle);
    runHitbox(world);
    CHECK(world.ecs().get<HitboxesComponent>(late).damage.empty());
    CHECK(world.ecs().get<HitboxesComponent>(late).sampledFrame == 0);
    warningTick(world);
    CHECK_FALSE(world.ecs().get<HitboxesComponent>(late).damage.empty());
    CHECK(world.ecs().get<HitboxesComponent>(late).sampledFrame == world.frame());
}

TEST_CASE("boss warning action: armed absolute deadlines retain signed remaining time including zero and overdue")
{
    // 绝对零、已到期与未武装零必须按武装位区分，不能用截止值当哨兵。
    enum class DeadlineKind
    {
        Positive,  // 武装且尚有剩余时长。
        Zero,      // 武装且绝对截止点为零。
        Overdue,   // 武装且截止点早于当前时钟。
        Unarmed,   // 未武装，零值不得被平移。
    };
    for (const bool ordinaryHitstop : {false, true})
        for (const auto kind : {DeadlineKind::Positive, DeadlineKind::Zero, DeadlineKind::Overdue, DeadlineKind::Unarmed})
        {
            CAPTURE(ordinaryHitstop);
            CAPTURE(static_cast<int>(kind));
            auto world = warningWorld();
            const Entity role = warningRole(world);
            warningTick(world);
            ScopedWarningRow<ClipDef> roleClipGuard(warningRoleClip());
            skill::rules::beginCast(world, role, warningAttack(world, role), true);
            auto& state = world.ecs().get<RoleStateComponent>(role);
            state.state = state.prev = RoleStateId::Attack;
            auto& timeline = world.ecs().get<ActionTimelineComponent>(role);
            timeline.clips = {99091001};
            timeline.index = 0;
            REQUIRE(timeline::rules::enterClip(world, role, 99091001, false, false));
            const auto& clock = world.ecs().singleton<WorldClock>();
            timeline.timeStopOn = kind != DeadlineKind::Unarmed;
            timeline.timeStopResetAtMs = kind == DeadlineKind::Positive ? clock.elapsedMs + "37"_fx : Fixed{};
            if (kind == DeadlineKind::Overdue)
                timeline.timeStopResetAtMs = clock.elapsedMs - clock.dtMs * "2"_fx;
            auto& pause = world.ecs().get<PauseComponent>(role);
            pause.staticResetAtMs = "9000"_fx;
            if (ordinaryHitstop)
                pause.freezeMs = "1000"_fx;
            const Fixed remaining = timeline.timeStopResetAtMs - clock.elapsedMs;
            armWarning(world, 3);
            for (int i = 0; i < 3; ++i)
            {
                const Fixed deadline = timeline.timeStopResetAtMs;
                const Fixed elapsed = clock.elapsedMs;
                warningTick(world);
                if (kind == DeadlineKind::Unarmed)
                    CHECK(timeline.timeStopResetAtMs == Fixed{});
                else
                {
                    CHECK(timeline.timeStopOn);
                    CHECK(timeline.timeStopResetAtMs - deadline == clock.elapsedMs - elapsed);
                    CHECK(timeline.timeStopResetAtMs - clock.elapsedMs == remaining);
                }
                CHECK(pause.staticResetAtMs == "9000"_fx);
            }
        }
}

TEST_CASE("boss warning action: deadline compensation precedes role timeline early returns and never shifts effects")
{
    auto world = warningWorld();
    std::array<Entity, 4> roles;
    for (Entity& role : roles)
        role = warningRole(world);
    for (const Entity role : {roles[2], roles[3]})
    {
        skill::rules::beginCast(world, role, warningAttack(world, role), true);
        world.ecs().get<RoleStateComponent>(role).state = RoleStateId::Attack;
    }
    for (const Entity role : roles)
    {
        auto& timeline = world.ecs().get<ActionTimelineComponent>(role);
        timeline.timeStopOn = true;
        timeline.timeStopResetAtMs = {};
    }
    world.ecs().get<RoleStateComponent>(roles[1]).state = RoleStateId::Attack;
    world.ecs().get<ActionTimelineComponent>(roles[2]).finished = true;
    world.ecs().get<ActionTimelineComponent>(roles[3]).deferAdvance = true;
    EffectClipDef clip;
    clip.id = 99091002;
    clip.motion = std::string("stand");
    clip.rate = "1"_fx;
    clip.loops = "-1"_fx;
    clip.displacementId = -1;
    ScopedWarningRow<EffectClipDef> clipGuard(clip);
    ScopedWarningRow<EffectDef> effectGuard(warningEffectDef(99091003, clip.id));
    const Entity effect = warningEffect(world, roles[0], 99091003);
    auto& effectTimeline = world.ecs().get<ActionTimelineComponent>(effect);
    effectTimeline.timeStopOn = true;
    effectTimeline.timeStopResetAtMs = "500"_fx;
    armWarning(world, 2);
    warningTick(world);
    const auto& clock = world.ecs().singleton<WorldClock>();
    for (const Entity role : roles)
    {
        CHECK(world.ecs().get<ActionTimelineComponent>(role).timeStopResetAtMs == clock.dtMs);
        CHECK(world.ecs().get<ActionTimelineComponent>(role).timeStopOn);
    }
    CHECK(world.ecs().get<ActionTimelineComponent>(roles[3]).deferAdvance);
    CHECK(effectTimeline.timeStopResetAtMs == "500"_fx);
    CHECK(effectTimeline.timeStopResetAtMs - clock.elapsedMs == "500"_fx - clock.dtMs);
    effectTimeline.timeStopResetAtMs = {};
    warningTick(world);
    CHECK_FALSE(effectTimeline.timeStopOn);
    CHECK(effectTimeline.timeStopResetAtMs == Fixed{});
}
