#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/sim/skill/timeline/ClipPlaybackQuery.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/motion/DisplacementRules.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/core/math/FixedMath.h"
#include <algorithm>
#include <string>
#include <variant>
#include <vector>

namespace mugen::sim::timeline::rules
{
namespace
{
using detail::ClipCommon;
using detail::clipInterval;
using detail::clipMotionName;
using detail::loadClip;

// 召唤和变身同时检查实体存活、死亡标记和死亡状态。
bool roleAlive(World& world, Entity entity)
{
    if (!world.ecs().alive(entity))
        return false;
    if (world.ecs().has<HealthComponent>(entity) && world.ecs().get<HealthComponent>(entity).dead)
        return false;
    if (world.ecs().has<RoleStateComponent>(entity) &&
        world.ecs().get<RoleStateComponent>(entity).state == RoleStateId::Death)
        return false;
    return true;
}

// 角色片段生成的特效以当前招式作为来源。
SourceContext sourceFromCast(World& world, Entity entity)
{
    SourceContext source;
    if (const auto* cast = world.ecs().tryGet<SkillCastComponent>(entity))
    {
        const auto& book = world.ecs().get<SkillBookComponent>(entity);
        if (cast->skill != kNoSkill)
            source.skillId = book.skills[static_cast<size_t>(cast->skill)].configId;
        source.baseSkillId = source.skillId;
        source.slot        = 0;
    }
    return source;
}

// 召唤机会在检查主人前用掉。召唤物从特效位置出生，阵营和等级取自主人。
void fireSummon(World& world, Entity entity, const conf::battle::ClipCue& cue, ActionTimelineComponent& timeline)
{
    if (timeline.summoned || cue.summonId <= 0)
        return;
    timeline.summoned = true;
    if (!world.ecs().has<EffectInfoComponent>(entity))
        return;
    const Entity owner = world.ecs().get<EffectInfoComponent>(entity).owner;
    if (!roleAlive(world, owner))
        return;
    const auto& ownerId   = world.ecs().get<IdentityComponent>(owner);
    const auto& transform = world.ecs().get<TransformComponent>(entity);
    SpawnRequest request;
    request.kind        = SpawnKind::Role;
    request.configId    = cue.summonId;
    request.owner       = owner;
    request.position    = transform.position;
    request.towardX     = transform.towardX;
    request.vectorX     = transform.vectorX;
    request.vectorZ     = transform.vectorZ;
    request.lifetimeMs  = cue.summonTime > 0 ? static_cast<int32_t>(cue.summonTime) : 0;
    request.level       = ownerId.level;
    request.camp        = static_cast<int32_t>(ownerId.camp);
    request.isAi        = true;
    // 主人的 AI 难度为零时也原样继承。
    request.aiDifficulty = ownerId.aiDifficulty;
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(request);
}

// 每个片段只尝试一次变身，只有存活角色能发出请求。
void fireTransform(World& world, Entity entity, const conf::battle::ClipCue& cue, ActionTimelineComponent& timeline)
{
    if (timeline.transformFired || cue.transformId <= 0)
        return;
    timeline.transformFired = true;
    if (world.ecs().has<EffectInfoComponent>(entity) || !roleAlive(world, entity))
        return;
    TransformRequest request;
    request.entity       = entity;
    request.targetRoleId = cue.transformId;
    request.type         = cue.transformType;
    request.actionId     = timeline.clipId;
    world.ecs().singleton<EventQueue<TransformRequest>>().push(request);
}

// 敌方阵营受定身影响，staticTarget 非零时也作用于自身。值为 2 时按演出帧数换算毫秒。
void fireTimeStop(World& world, Entity entity, const conf::battle::ClipCue& cue, ActionTimelineComponent& timeline)
{
    if (timeline.timeStopOn)
        return;
    const Fixed duration = cue.staticTarget == 2
                               ? Fixed::fromInt(cue.displaySpineFrameCount) * kLogicDtSec * "1000"_fx
                               : Fixed::fromInt(cue.staticTime);
    world.ecs().each<IdentityComponent, PauseComponent>(
        [&](Entity target, const IdentityComponent& identity, PauseComponent& pause) {
            if (world.ecs().has<DespawningComponent>(target) || world.ecs().has<InactiveComponent>(target))
                return;
            if (identity.kind != SpawnKind::Role)
                return;
            const bool self = target == entity && cue.staticTarget != 0;
            const bool enemy = identity.camp == EntityCamp::Enemy || identity.camp == EntityCamp::EnemyFriend;
            if (!self && !enemy)
                return;
            if (duration > pause.staticMs)
                pause.staticMs = duration;
        });
    timeline.timeStopOn        = true;
    timeline.timeStopResetAtMs = world.ecs().singleton<WorldClock>().elapsedMs + Fixed::fromInt(cue.staticResetTime);
}

// 先推进游标，再派发本次到期的提示，恰好到达触发帧也算到期。
std::vector<int32_t> takeDueCues(const ClipCommon& row, ActionTimelineComponent& timeline, Fixed interval)
{
    std::vector<int32_t> due;
    int32_t i = timeline.nextCue;
    for (; i < static_cast<int32_t>(row.cues.size()); ++i)
    {
        const auto& cue = row.cues[static_cast<size_t>(i)];
        if (timeline.clipMs < interval * Fixed::fromInt(cue.frame))
            break;
        due.push_back(i);
    }
    timeline.nextCue = i;
    return due;
}

// 单帧提示保留配置顺序。一次跨过多个提示帧时，优先按特效编号生成特效，其余按原顺序派发。
void orderDueCues(const ClipCommon& row, std::vector<int32_t>& due)
{
    if (due.size() <= 1)
        return;
    bool mixed = false;
    for (size_t n = 1; n < due.size(); ++n)
        if (row.cues[static_cast<size_t>(due[n])].frame != row.cues[static_cast<size_t>(due[0])].frame)
            mixed = true;
    if (mixed)
        std::stable_sort(due.begin(), due.end(), [&](int32_t a, int32_t b) {
            const auto& ca = row.cues[static_cast<size_t>(a)];
            const auto& cb = row.cues[static_cast<size_t>(b)];
            const bool spawnA = ca.kind == conf::battle::ClipCueKind::SpawnEffect;
            const bool spawnB = cb.kind == conf::battle::ClipCueKind::SpawnEffect;
            if (spawnA != spawnB)
                return spawnA;
            if (spawnA && ca.effectId != cb.effectId)
                return ca.effectId < cb.effectId;
            return a < b;
        });
}

// 特效产生的子特效继承主人，角色产生的特效取当前施法来源。表现提示只写事实队列。
void fireCue(World& world, Entity entity, const conf::battle::ClipCue& cue, ActionTimelineComponent& timeline)
{
    auto& ecs = world.ecs();
    if (cue.kind == conf::battle::ClipCueKind::SpawnEffect && cue.effectId != 0)
    {
        if (ecs.has<EffectInfoComponent>(entity))
            effect::rules::spawnChild(world, entity, cue.effectId);
        else
            effect::rules::spawnFromRole(world, entity, cue.effectId, sourceFromCast(world, entity));
    }
    else if (cue.kind == conf::battle::ClipCueKind::Summon)
        fireSummon(world, entity, cue, timeline);
    else if (cue.kind == conf::battle::ClipCueKind::Transform)
        fireTransform(world, entity, cue, timeline);
    else if (cue.kind == conf::battle::ClipCueKind::Sound && !cue.soundIds.empty())
    {
        CueEvent event;
        event.entity     = entity;
        event.kind       = CueKind::Sound;
        event.param      = timeline.clipId;
        event.candidates = cue.soundIds;
        ecs.singleton<EventQueue<CueEvent>>().push(event);
    }
    else if (cue.kind == conf::battle::ClipCueKind::CameraShake && cue.cameraId > 0)
    {
        CueEvent event;
        event.entity = entity;
        event.kind   = CueKind::ShakeScreen;
        event.id     = cue.cameraId;
        ecs.singleton<EventQueue<CueEvent>>().push(event);
    }
    else if (cue.kind == conf::battle::ClipCueKind::Tips && cue.value > 0)
    {
        CueEvent event;
        event.entity = entity;
        event.kind   = CueKind::FightTip;
        event.id     = cue.value;
        ecs.singleton<EventQueue<CueEvent>>().push(event);
    }
    else if (cue.kind == conf::battle::ClipCueKind::Dialog && cue.value > 0)
    {
        CueEvent event;
        event.entity = entity;
        event.kind   = CueKind::Dialogue;
        event.id     = cue.value;
        ecs.singleton<EventQueue<CueEvent>>().push(event);
    }
    else if (cue.kind == conf::battle::ClipCueKind::DisplaySpine && !cue.displaySpineGroups.empty())
    {
        CueEvent event;
        event.entity = entity;
        event.kind   = CueKind::FullScreen;
        event.groups = cue.displaySpineGroups;
        ecs.singleton<EventQueue<CueEvent>>().push(event);
    }
}

// 定身独立于提示游标。世界时间到达复位点时，本次推进即可重新触发首个到期的定身。
void updateTimeStop(World& world, Entity entity, const ClipCommon& row, ActionTimelineComponent& timeline, Fixed interval)
{
    const Fixed now = world.ecs().singleton<WorldClock>().elapsedMs;
    if (timeline.timeStopOn && now >= timeline.timeStopResetAtMs)
        timeline.timeStopOn = false;
    if (timeline.timeStopOn)
        return;
    for (const auto& cue : row.cues)
    {
        if (cue.kind != conf::battle::ClipCueKind::TimeStop)
            continue;
        if (timeline.clipMs < interval * Fixed::fromInt(cue.frame))
            break;
        fireTimeStop(world, entity, cue, timeline);
        break;
    }
}

// 普通提示全部派发后才检查定身，即使没有新提示也要检查复位时间。
void fireCues(World& world, Entity entity, const ClipCommon& row, ActionTimelineComponent& timeline, Fixed interval)
{
    auto due = takeDueCues(row, timeline, interval);
    orderDueCues(row, due);
    for (const int32_t index : due)
        fireCue(world, entity, row.cues[static_cast<size_t>(index)], timeline);
    updateTimeStop(world, entity, row, timeline, interval);
}

// 把摇杆方向写到目标变换。facing 为 true 时同步 towardX。
void applyStickFacing(World& world, Entity stick, Entity target, bool facing)
{
    if (!world.ecs().has<IntentComponent>(stick))
        return;
    const auto& move = world.ecs().get<IntentComponent>(stick).move;
    if (move.quadrant == ControlQuadrant::None)
        return;
    auto& transform = world.ecs().get<TransformComponent>(target);
    if (hasHorizontal(move.angle))
    {
        transform.vectorX = Fixed::fromInt(vectorX(move.quadrant));
        if (facing)
            transform.towardX = static_cast<int32_t>(transform.vectorX.toInt());
    }
    if (hasVertical(move.angle))
        transform.vectorZ = Fixed::fromInt(vectorZ(move.quadrant));
}

// 先安装动作与片段时钟，进入回调才能读到新片段。推迟推进不影响进入回调。
void startPlayback(World& world, Entity entity, int32_t clipId, const ClipCommon& row, bool deferAdvance)
{
    auto& timeline = world.ecs().get<ActionTimelineComponent>(entity);
    auto& motion   = world.ecs().get<MotionStateComponent>(entity);
    motion.motionName     = clipMotionName(row.motion);
    motion.timeMs         = {};
    motion.completedLoops = 0;
    motion.loop           = row.loops == "-1"_fx || row.loops > "1"_fx;
    motion.rate           = row.rate;
    motion.playing        = true;
    timeline.clipId       = clipId;
    timeline.loops        = row.loops;
    timeline.tailMs       = row.tailDelayMs;
    timeline.clipMs       = {};
    timeline.animationEnd = false;
    timeline.nextCue      = 0;
    timeline.spawnedEffects.clear();
    timeline.deferAdvance     = deferAdvance;
    timeline.finished         = false;
    timeline.transformFired   = false;
    timeline.summoned         = false;
    timeline.timeStopOn       = false;
    timeline.timeStopResetAtMs = {};
}

// 片段 Buff 绑定连携首段，角色动作事件本身不携带事件技能。
void applyClipBuffs(World& world, Entity entity, const ClipCommon& row, bool effect)
{
    BuffContext clipCtx;
    clipCtx.applicator = entity;
    clipCtx.target     = entity;
    if (world.ecs().has<SkillCastComponent>(entity) && world.ecs().has<SkillBookComponent>(entity))
    {
        const auto& cast = world.ecs().get<SkillCastComponent>(entity);
        if (cast.skill != kNoSkill)
            clipCtx.boundSkill = skill::rules::linkFirstSkillId(world, entity, cast.skill);
    }
    for (const int32_t id : row.clipBuffs)
        if (id != -1)
            buff::rules::admit(world, entity, id, clipCtx);
    if (!effect)
        buff::rules::fire(world, entity, conf::battle::TriggerPoint::BeforeRoleSkillAction, clipCtx);
}

// 进入时先转向，位移曲线才能沿新朝向推进。上一片段的碰撞事件不带入新片段。
void startClipDisplacement(World& world, Entity entity, const ClipCommon& row, bool effect)
{
    if (!effect && row.control == conf::battle::ClipControlMode::SteerAtEnter)
        applyStickFacing(world, entity, entity, true);
    if (row.displacementId != -1)
        displacement::rules::set(world, entity, row.displacementId);
    else
        displacement::rules::reset(world, entity);
    auto& disp          = world.ecs().get<DisplacementComponent>(entity);
    disp.floorPolicy  = static_cast<int32_t>(row.floorPolicy);
    disp.wallPolicy   = static_cast<int32_t>(row.wallPolicy);
    disp.endOnBrake   = row.endOnBrake;
    disp.brake = disp.air = disp.floor = disp.lie = disp.wall = false;
}

// 残影随片段进入生效，提示值为零也启用。
void emitClipBegin(World& world, Entity entity, int32_t clipId, const ClipCommon& row)
{
    if (std::any_of(row.cues.begin(), row.cues.end(), [](const conf::battle::ClipCue& cue) {
            return cue.kind == conf::battle::ClipCueKind::Ghost;
        }))
    {
        CueEvent event;
        event.entity = entity;
        event.kind   = CueKind::AfterImage;
        event.param  = 1;
        world.ecs().singleton<EventQueue<CueEvent>>().push(event);
    }
    ActionEvent began;
    began.entity   = entity;
    began.actionId = clipId;
    began.phase    = ActionPhase::Begin;
    world.ecs().singleton<EventQueue<ActionEvent>>().push(began);
}

// 按片段配置停止残影和循环音效，即使本片段尚未推进。
void stopClipCues(World& world, Entity entity, const ClipCommon& row, const ActionTimelineComponent& timeline)
{
    bool stopGhost = false;
    bool stopSound = false;
    for (const auto& cue : row.cues)
    {
        if (cue.kind == conf::battle::ClipCueKind::Ghost)
            stopGhost = true;
        if (cue.kind == conf::battle::ClipCueKind::Sound)
            stopSound = true;
    }
    if (stopGhost)
    {
        CueEvent event;
        event.entity = entity;
        event.kind   = CueKind::AfterImage;
        event.param  = 0;
        world.ecs().singleton<EventQueue<CueEvent>>().push(event);
    }
    if (stopSound)
    {
        CueEvent event;
        event.entity   = entity;
        event.kind     = CueKind::Sound;
        event.param    = timeline.clipId;
        event.stopLoop = true;
        world.ecs().singleton<EventQueue<CueEvent>>().push(event);
    }
}

// 退出回调仍能看到片段 Buff。按配置顺序移除后，再收集该角色需要随片段回收的特效。
void exitRoleClip(World& world, Entity entity, const ActionTimelineComponent& timeline)
{
    if (const auto* row = conf::Config::instance().find<conf::battle::ClipDef>(timeline.clipId))
    {
        BuffContext clipCtx;
        clipCtx.target = entity;
        buff::rules::fire(world, entity, conf::battle::TriggerPoint::AfterRoleSkillAction, clipCtx);
        for (const int32_t id : row->clipBuffs)
            if (id != -1)
                buff::rules::remove(world, entity, id);
    }
    std::vector<Entity> clipFx;
    world.ecs().each<EffectInfoComponent, LifetimeComponent>(
        [&](Entity effect, const EffectInfoComponent& info, const LifetimeComponent& life) {
            if (info.owner == entity && life.autoRelease == 0 &&
                !world.ecs().has<DespawningComponent>(effect))
                clipFx.push_back(effect);
        });
    for (const Entity effect : clipFx)
        life::rules::despawn(world, effect, DespawnReason::ClipEnd);
}

// 自由移动使用摇杆角度和片段速度。没有控制意图时仅清水平和纵深速度。
void applyControlVelocity(World& world, Entity stick, Entity entity, const ClipCommon& row)
{
    auto& velocity = world.ecs().get<DisplacementComponent>(entity).velocity;
    if (!world.ecs().has<IntentComponent>(stick))
    {
        velocity.x = {};
        velocity.z = {};
        return;
    }
    const auto& move  = world.ecs().get<IntentComponent>(stick).move;
    const auto& t     = world.ecs().get<TransformComponent>(entity);
    const Fixed angle = Fixed::ratio(move.angle, 1000);
    velocity.x        = move.quadrant == ControlQuadrant::None
                            ? Fixed{}
                            : FixedMath::cosDeg(angle) * row.controlVelocity * t.vectorX;
    velocity.z        = move.quadrant == ControlQuadrant::None
                            ? Fixed{}
                            : FixedMath::sinDeg(angle) * row.controlVelocity * t.vectorZ;
}
}  // namespace

// 配置缺失时不改动当前片段。进入成功后才发布动作开始事实。
bool enterClip(World& world, Entity entity, int32_t clipId, bool effect, bool deferAdvance)
{
    ClipCommon row;
    if (!loadClip(clipId, effect, row))
        return false;
    startPlayback(world, entity, clipId, row, deferAdvance);
    applyClipBuffs(world, entity, row, effect);
    startClipDisplacement(world, entity, row, effect);
    emitClipBegin(world, entity, clipId, row);
    return true;
}

// 动作结束事实先于退出回调。回调和特效回收请求完成后才清除片段身份。
void exitClip(World& world, Entity entity)
{
    auto& timeline = world.ecs().get<ActionTimelineComponent>(entity);
    if (timeline.clipId == 0)
        return;
    ActionEvent ended;
    ended.entity   = entity;
    ended.actionId = timeline.clipId;
    ended.phase    = ActionPhase::End;
    world.ecs().singleton<EventQueue<ActionEvent>>().push(ended);
    const bool effect = world.ecs().has<EffectInfoComponent>(entity);
    ClipCommon row;
    if (loadClip(timeline.clipId, effect, row))
        stopClipCues(world, entity, row, timeline);
    if (!effect)
        exitRoleClip(world, entity, timeline);
    timeline.clipId = 0;
    // 退出清速度，空中保留位移曲线直到落地。
    displacement::rules::reset(world, entity, false);
    auto& disp         = world.ecs().get<DisplacementComponent>(entity);
    disp.floorPolicy = 0;
    disp.wallPolicy  = 0;
    disp.endOnBrake  = false;
}

// 达到动作循环数时清零片段时钟，本帧缩放时间计入尾延时。提示派发后才判断尾段是否到期。
bool advanceClip(World& world, Entity entity)
{
    auto& timeline = world.ecs().get<ActionTimelineComponent>(entity);
    auto& motion   = world.ecs().get<MotionStateComponent>(entity);
    const bool effect = world.ecs().has<EffectInfoComponent>(entity);
    ClipCommon row;
    if (!loadClip(timeline.clipId, effect, row))
        return true;
    const Fixed actionScale = world.ecs().has<StatsComponent>(entity)
                                  ? world.ecs().get<StatsComponent>(entity).finalStat(conf::battle::BuffStat::ActionScale)
                                  : Fixed::fromInt(1);
    const Fixed dtMs     = world.ecs().singleton<WorldClock>().dtMs * actionScale;
    const Fixed interval = clipInterval(row.rate);
    if (!timeline.animationEnd && row.loops != "-1"_fx && Fixed::fromInt(motion.completedLoops) >= row.loops)
    {
        timeline.animationEnd = true;
        timeline.clipMs       = {};
    }
    timeline.clipMs += dtMs;
    fireCues(world, entity, row, timeline, interval);
    return timeline.animationEnd && timeline.clipMs >= Fixed::fromInt(timeline.tailMs);
}

// 特效读取主人的摇杆。只转向模式需要位移曲线，自由移动则只在没有曲线时写速度。
void applyClipControl(World& world, Entity entity)
{
    auto& timeline = world.ecs().get<ActionTimelineComponent>(entity);
    if (timeline.clipId == 0)
        return;
    const bool effect = world.ecs().has<EffectInfoComponent>(entity);
    ClipCommon row;
    if (!loadClip(timeline.clipId, effect, row))
        return;
    const Entity stick = effect ? world.ecs().get<EffectInfoComponent>(entity).owner : entity;
    if (row.control == conf::battle::ClipControlMode::TurnOnly)
    {
        if (row.displacementId != -1)
            applyStickFacing(world, stick, entity, true);
        return;
    }
    if ((row.control == conf::battle::ClipControlMode::FreeMove ||
         row.control == conf::battle::ClipControlMode::MoveNoTurn) &&
        row.displacementId == -1)
    {
        applyStickFacing(world, stick, entity, row.control == conf::battle::ClipControlMode::FreeMove);
        applyControlVelocity(world, stick, entity, row);
    }
}
}  // namespace mugen::sim::timeline::rules
