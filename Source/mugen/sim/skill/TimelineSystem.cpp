// [4.3a] TimelineSystem(roles) / [4.3b] TimelineSystem(effects)
// 读：房间阻断、出生阶段、暂停、角色状态、动作循环数、位移事件、控制意图、世界时钟、动作倍率和命中记录
// 写：时间轴、动作、位移、朝向、定身、角色状态、施法与接招消耗、特效后继及回收标记
// 消费：—
// 产生：ActionEvent、CastEvent、CueEvent、BuffEvent、SpawnRequest、TransformRequest、DespawnRequest，位移和状态转换由对应规则发布事实
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/combat/CombatRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/role/RoleFsmRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/ClipDef.h"

namespace mugen::sim
{
namespace
{
// 暂停时保留首帧推迟标记。恢复后首次到达时间轴只消费标记，不计时也不写控制速度。
bool skipAdvance(World& world, Entity entity, ActionTimelineComponent& timeline)
{
    if (const auto* pause = world.ecs().tryGet<PauseComponent>(entity); pause && pause->paused)
        return true;
    if (!timeline.deferAdvance)
        return false;
    timeline.deferAdvance = false;
    return true;
}

// 位移晚于时间轴推进，本次读取的是上次位移留下的事件位。
bool displacementEndsClip(const DisplacementComponent& disp)
{
    if (disp.endOnBrake && disp.brake)
        return true;
    if (disp.floorPolicy == static_cast<int32_t>(conf::battle::ClipFloorPolicy::EndClip) &&
        (disp.floor || disp.lie))
        return true;
    if (disp.wallPolicy == static_cast<int32_t>(conf::battle::ClipWallPolicy::EndClip) && disp.wall)
        return true;
    return false;
}

// 有排队招式时只检查切招资格，没有排队招式才允许跑动取消。
bool acceptsCancel(World& world, Entity entity, const SkillCastComponent& cast, bool extra)
{
    if (cast.nextSkill != kNoSkill)
        return skill::rules::canCancel(world, entity, cast.nextSkill, cast.skill, extra);
    return cast.nextRun;
}

// 计时严格越过配置帧才开放窗口。两个窗口可同帧生效，额外窗口要看到普通窗口的结果。
bool checkCancelWindows(World& world, Entity entity, const conf::battle::ClipDef& row, Fixed clipMs,
                        SkillCastComponent& cast)
{
    const Fixed interval = "1000"_fx * kLogicDtSec / row.rate;
    const bool normalOpen = row.cancel.normalFrame != -1 && clipMs > interval * Fixed::fromInt(row.cancel.normalFrame);
    const bool extraOpen = row.cancel.extraFrame != -1 && clipMs > interval * Fixed::fromInt(row.cancel.extraFrame);
    bool done = false;
    if (normalOpen)
    {
        cast.allowInterrupt = true;
        if (acceptsCancel(world, entity, cast, false))
        {
            done = true;
            cast.switched = true;
        }
    }
    if (extraOpen)
    {
        cast.allowExtraInterrupt = true;
        if (acceptsCancel(world, entity, cast, true))
        {
            done = true;
            cast.switched = true;
        }
    }
    return done;
}

// 播放结束或取消获准后才切片段。只有耗尽片段且没有接招时才立即退出攻击状态。
void finishRoleClip(World& world, Entity entity, ActionTimelineComponent& timeline, SkillCastComponent& cast)
{
    timeline::rules::exitClip(world, entity);
    ++timeline.index;
    if (timeline.index >= static_cast<int32_t>(timeline.clips.size()))
    {
        skill::rules::endCast(world, entity);
        if (cast.skill == kNoSkill)
            role::rules::exitAttack(world, entity, world.ecs().get<RoleStateComponent>(entity), cast,
                                    world.ecs().get<MotionStateComponent>(entity),
                                    world.ecs().get<IntentComponent>(entity));
        return;
    }
    const int32_t nextId = timeline.clips[static_cast<size_t>(timeline.index)];
    if (!timeline::rules::enterClip(world, entity, nextId, false, false))
        skill::rules::endCast(world, entity);
}

// 退出会清除位移策略，先记录撞墙事实。只有最后一个片段撞墙结束才禁止后继特效。
void finishEffectClip(World& world, Entity entity, ActionTimelineComponent& timeline)
{
    const auto& disp = world.ecs().get<DisplacementComponent>(entity);
    const bool endedAtWall = disp.wallPolicy == static_cast<int32_t>(conf::battle::ClipWallPolicy::EndClip) && disp.wall;
    timeline::rules::exitClip(world, entity);
    ++timeline.index;
    if (timeline.index >= static_cast<int32_t>(timeline.clips.size()))
    {
        timeline.finished = true;
        auto& info = world.ecs().get<EffectInfoComponent>(entity);
        if (endedAtWall)
            info.next = false;
        // 后继由 P9 回收阶段生成，不参与本帧位移。
        life::rules::despawn(world, entity, DespawnReason::ClipEnd);
        return;
    }
    const int32_t nextId = timeline.clips[static_cast<size_t>(timeline.index)];
    if (!timeline::rules::enterClip(world, entity, nextId, true, false))
        timeline.finished = true;
}
}  // namespace

// 角色只在攻击状态推进。先结算到期提示和位移结束，再决定能否取消或继续控制。
void runTimelineRoles(World& world)
{
    world.ecs().each<ActionTimelineComponent, SkillCastComponent, MotionStateComponent, RoleStateComponent>(
        [&](Entity entity, ActionTimelineComponent& timeline, SkillCastComponent& cast, MotionStateComponent&, const RoleStateComponent& state) {
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            const auto& born = world.ecs().get<IdentityComponent>(entity).born;
            if (born.frame == world.frame() && born.stage > SpawnStage::RoleTimeline)
                return;
            if (room::rules::roleUpdatesBlocked(world, entity))
            {
                // 世界时钟继续推进；施法者的绝对截止点同步平移，保留有符号剩余时长。
                if (timeline.timeStopOn)
                    timeline.timeStopResetAtMs += world.ecs().singleton<WorldClock>().dtMs;
                return;
            }
            if (state.state != RoleStateId::Attack)
                return;
            if (cast.skill == kNoSkill || timeline.finished)
                return;
            if (skipAdvance(world, entity, timeline))
                return;
            if (timeline.clips.empty() || timeline.clipId == 0)
            {
                skill::rules::endCast(world, entity);
                return;
            }
            bool done = timeline::rules::advanceClip(world, entity);
            if (displacementEndsClip(world.ecs().get<DisplacementComponent>(entity)))
                done = true;
            const auto* row = conf::Config::instance().find<conf::battle::ClipDef>(timeline.clipId);
            if (!done && row)
                done = checkCancelWindows(world, entity, *row, timeline.clipMs, cast);
            if (done)
                finishRoleClip(world, entity, timeline, cast);
            else
                timeline::rules::applyClipControl(world, entity);
        });
}

// 特效出生时已进入首片段。剧情阻断跳过片段推进，遍历后的命中数检查仍执行。
void runTimelineEffects(World& world)
{
    const bool storyBlocked = room::rules::storyDoing(world);
    world.ecs().each<ActionTimelineComponent, EffectInfoComponent, MotionStateComponent>(
        [&](Entity entity, ActionTimelineComponent& timeline, const EffectInfoComponent&, MotionStateComponent&) {
            if (storyBlocked)
                return;
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            const auto& born = world.ecs().get<IdentityComponent>(entity).born;
            if (born.frame == world.frame() && born.stage > SpawnStage::RoleTimeline)
                return;
            if (timeline.finished)
                return;
            if (skipAdvance(world, entity, timeline))
                return;
            if (timeline.clipId == 0)
            {
                timeline.finished = true;
                return;
            }
            bool done = timeline::rules::advanceClip(world, entity);
            if (displacementEndsClip(world.ecs().get<DisplacementComponent>(entity)))
                done = true;
            if (done)
                finishEffectClip(world, entity, timeline);
            else
                timeline::rules::applyClipControl(world, entity);
        });
    // 上一帧碰撞写入命中记录，本帧碰撞前回收命中次数已满的特效。
    combat::rules::expireByHitCount(world);
}
}  // namespace mugen::sim
