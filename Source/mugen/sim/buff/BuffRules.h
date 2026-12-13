#pragma once
#include "mugen/sim/buff/BuffComponents.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/sim/skill/SkillComponents.h"
#include "mugen/conf/battle/BuffDef.h"
#include <optional>

namespace mugen::sim
{
class World;
namespace buff::rules
{
// 是否持有未移除且满足层数要求的 Buff；负层数表示不限。
bool hasBuff(const World& world, Entity entity, int32_t id, int32_t minStacks = -1);
// 判断技能修正是否作用于指定技能。
bool skillInScope(const SkillBookComponent& book, const SkillRuntime& skill, const SkillMod& mod, int32_t bound);
// 默认由接收者自身施加。通过准入后即使复用实例未重置，也登记冷却并发送添加通知。
void admit(World& world, Entity entity, int32_t buffId, const BuffContext& context = {});
// 仅新建能力触发 InitAbility，显式技能绑定在初始化回调结束后写入。
void admitAbility(World& world, Entity entity, int32_t abilityId, Entity applicator = {},
                  std::optional<int32_t> boundSkill = std::nullopt);
// 只触发指定特殊能力的事件，不分派同列表内的其它能力。
void fireAbility(World& world, Entity entity, int32_t abilityId, conf::battle::TriggerPoint point);
// 受击保护唯一入口。AirJuggle / PvpHit：英雄且未持有浮空或 PVP 保护标记时挂该标记，再挂白框；
// GetUp 为英雄挂起身标记再挂白框，Revive 和 Wake 直接挂对应保护。Frame 与 None 不能直接授予。
void grantHitProtect(World& world, Entity entity, conf::battle::HitProtectRole role);
// 移除该 id 的全部实例。逻辑立即失效。
void remove(World& world, Entity entity, int32_t buffId);
// 按规则选出实例，all 指定直接销毁，否则按各自的掉层配置处理。
void removeRule(World& world, Entity entity, int32_t ruleId, bool all);
// 同步派发先收集普通 Buff，待其回调结束再收集能力。期间新增的能力可接收本次事件。
void fire(World& world, Entity entity, conf::battle::TriggerPoint point, const BuffContext& context = {});
// 类型化状态通知只更新现存计时器；Start 保留同类进度，重置无关类别。
void stateStarted(World& world, Entity entity, RoleStateId state);
// 匹配类别的 End 停表并保留进度，不触发 Buff 钩子或写入事件历史。
void stateEnded(World& world, Entity entity, RoleStateId state);
// 逻辑死亡只通知该实体当前安装的链接；保留链接与绑定身份。
void notifySummonDeath(World& world, Entity dying);
// 持有者逐个推进周期、监视和添加冷却，随后统一推进能力计时。
void tick(World& world);
}  // namespace buff::rules
}  // namespace mugen::sim
