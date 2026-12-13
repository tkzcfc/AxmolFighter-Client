// [0.1] ClockSystem
// 读：`WorldClock`、`SlowMotion`
// 写：`WorldClock`、`SlowMotion`，清空上一帧的 `PresentationEvents.events`
// 消费：—
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"

namespace mugen::sim
{
// 每次推进一帧。KO 曲线按未缩放的逻辑秒计时，避免慢放反过来延长自身。
void runClock(World& world)
{
    auto& clock = world.ecs().singleton<WorldClock>();
    auto& slow  = world.ecs().singleton<SlowMotion>();
    ++clock.frame;
    // 用更新前的状态决定本帧是否采用曲线倍率，包含曲线恢复到正常速度的最后一帧。
    const bool koActive = slow.ko.active;
    if (koActive)
    {
        slow.ko.update(kLogicDtSec);
        slow.scale = slow.ko.scale;
    }
    const Fixed scale = koActive || slow.remainingFrames != 0 ? slow.scale : Fixed::fromInt(1);
    if (slow.remainingFrames != 0)
        --slow.remainingFrames;
    // 秒和毫秒分别缩放各自的定点常量。用其中一个换算另一个会改变截断结果。
    clock.dtSec = kLogicDtSec * scale;
    clock.dtMs  = kLogicDtMs * scale;
    clock.elapsedMs += clock.dtMs;
    // 上一帧事件已随世界参与快照和哈希。这里只清事件，跨帧序号继续递增。
    world.ecs().singleton<PresentationEvents>().events.clear();
}
}  // namespace mugen::sim
