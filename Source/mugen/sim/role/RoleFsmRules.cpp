#include "mugen/sim/role/RoleFsmRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/conf/BattleConst.h"

namespace mugen::sim::role::rules
{
// 移动中切换走跑意图不会直接换动作。
RoleStateId locomotionState(RoleStateId current, MoveMode mode)
{
    if (current == RoleStateId::Idle)
    {
        if (mode == MoveMode::Run)
            return RoleStateId::Run;
        if (mode == MoveMode::Walk)
            return RoleStateId::Walk;
    }
    else if (role::isMoveState(current) && mode == MoveMode::Stop)
        return RoleStateId::Idle;
    return current;
}

// 同态请求不触发回调。退出回调读取旧状态，进入回调读取计时归零的新状态。
void transition(World& world, Entity entity, RoleStateComponent& state, RoleStateId to)
{
    if (state.state == to)
        return;
    const RoleStateId from = state.state;
    buff::rules::stateEnded(world, entity, from);
    BuffContext ended;
    ended.target = entity;
    buff::rules::fire(world, entity, conf::battle::TriggerPoint::BehaviorStateEnd, ended);
    // 退出回调可能使组件池扩容，提交时按实体重取。
    {
        auto& current   = world.ecs().get<RoleStateComponent>(entity);
        current.state   = to;
        current.stateMs = {};
    }
    buff::rules::stateStarted(world, entity, to);
    BuffContext began;
    began.target = entity;
    buff::rules::fire(world, entity, conf::battle::TriggerPoint::BehaviorStateStart, began);
    StateEvent event;
    event.entity = entity;
    event.from   = static_cast<int32_t>(from);
    event.to     = static_cast<int32_t>(to);
    world.ecs().singleton<EventQueue<StateEvent>>().push(event);
}

// 恢复待机时重置播放时间和圈数，保留当帧完成标记。
void playIdle(MotionStateComponent& motion)
{
    motion.motionName     = role::motionName(RoleStateId::Idle);
    motion.timeMs         = {};
    motion.completedLoops = 0;
    motion.loop           = true;
    motion.rate           = conf::kIdleScaleTime;
    motion.playing        = true;
}

// 只有续跑成功才清请求。状态回调结束后重新取得动作组件。
void exitAttack(World& world, Entity entity, RoleStateComponent& state, SkillCastComponent& cast,
                MotionStateComponent&, const IntentComponent& intent)
{
    if (cast.nextRun && intent.move.mode == MoveMode::Run)
    {
        cast.nextRun = false;
        transition(world, entity, state, RoleStateId::Run);
        auto& motion = world.ecs().get<MotionStateComponent>(entity);
        motion.motionName     = role::motionName(RoleStateId::Run);
        motion.timeMs         = {};
        motion.completedLoops = 0;
        motion.loop           = true;
        motion.rate           = conf::kRunScaleTime;
        motion.playing        = true;
        return;
    }
    transition(world, entity, state, RoleStateId::Idle);
    playIdle(world.ecs().get<MotionStateComponent>(entity));
}
}  // namespace mugen::sim::role::rules
