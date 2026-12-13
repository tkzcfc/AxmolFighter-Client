// [2.2] BuffTickSystem
// 读：WorldClock、Boss 警告与非 PvP 剧情阻塞、角色状态、BuffListComponent、AbilityListComponent、BuffDef、AbilityDef
// 写：Buff 与能力实例、冷却、召唤回调，操作可修改属性、资源、状态、技能、仇恨和位移倍率
// 消费：不排空请求队列，能力停止、释放或恢复时会取消对应的待出生根特效
// 产生：BuffEvent、HpEvent、DeathRequest、SpawnRequest、CueEvent 及同步触发的 Buff 和能力回调
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffRules.h"

namespace mugen::sim
{
// 顿帧期间仍推进周期、冷却、监视与特殊能力。
void runBuffTick(World& world)
{
    buff::rules::tick(world);
}
}  // namespace mugen::sim
