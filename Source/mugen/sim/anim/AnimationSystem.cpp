// [6.1] AnimationSystem
// 读：动作状态与资源、WorldClock、出生时点、激活与暂停状态、房间阻断、动作倍率
// 写：`MotionStateComponent`（时间、循环、完成位）
// 消费：—
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/avatar/MotionPlayer.h"

namespace mugen::sim
{
// 暂停、房间阻断或出生过晚时保留完成标记。通过检查后，停播动作也会清除标记。
void runAnimation(World& world)
{
    const Fixed dtMs = world.ecs().singleton<WorldClock>().dtMs;
    world.ecs().each<MotionStateComponent>([&](Entity entity, MotionStateComponent& motion) {
        if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
            return;
        if (room::rules::roleUpdatesBlocked(world, entity))
            return;
        const auto& born = world.ecs().get<IdentityComponent>(entity).born;
        if (born.frame == world.frame() && born.stage > SpawnStage::RoleTimeline)
            return;
        if (const PauseComponent* pause = world.ecs().tryGet<PauseComponent>(entity))
            if (pause->paused)
                return;
        motion.completedThisFrame = false;
        if (!motion.playing || motion.motionName.empty())
            return;
        const Fixed actionScale = world.ecs().has<StatsComponent>(entity)
                                      ? world.ecs().get<StatsComponent>(entity).finalStat(conf::battle::BuffStat::ActionScale)
                                      : Fixed::fromInt(1);
        MotionPlayer player;
        // 指定了文件却无法播放时，非循环动作首次推进即完成。未指定文件时只累计时间。
        if (!motion.motionFile.empty() &&
            (!player.bind(motion.motionFile) || !player.play(motion.motionName, motion.entryId, motion.loop)))
        {
            motion.timeMs += dtMs * motion.rate * actionScale;
            if (!motion.loop && motion.completedLoops == 0)
            {
                motion.completedLoops     = 1;
                motion.completedThisFrame = true;
            }
            return;
        }
        if (motion.motionFile.empty())
        {
            motion.timeMs += dtMs * motion.rate * actionScale;
            return;
        }
        const Fixed duration = Fixed::fromInt(player.getDurationMs());
        motion.timeMs += dtMs * motion.rate * actionScale;
        if (duration > Fixed{})
        {
            // 恰好到达结尾也算完成。循环动作可在一步内跨过多轮，非循环动作停在末尾。
            if (motion.timeMs >= duration && (motion.loop || motion.completedLoops == 0))
            {
                motion.completedLoops += motion.loop ? motion.timeMs.raw / duration.raw : 1;
                motion.completedThisFrame = true;
            }
            motion.timeMs = motion.loop ? Fixed::fromRaw(motion.timeMs.raw % duration.raw)
                                            : std::min(motion.timeMs, duration);
        }
        else if (!motion.loop && motion.completedLoops == 0)
        {
            motion.completedLoops     = 1;
            motion.completedThisFrame = true;
        }
    });
}
}  // namespace mugen::sim
