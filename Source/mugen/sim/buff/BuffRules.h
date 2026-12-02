#pragma once
#include "mugen/sim/buff/BuffComponents.h"
#include "mugen/sim/skill/SkillComponents.h"
#include "mugen/conf/battle/BuffDef.h"

namespace mugen::sim
{
class World;
namespace buff::rules
{
// 是否持有未移除且满足层数要求的 Buff；负层数表示不限。
bool hasBuff(const World& world, Entity entity, int32_t id, int32_t minStacks = -1);
// 判断技能修正是否作用于指定技能。
bool skillInScope(const SkillBookComponent& book, const SkillRuntime& skill, const SkillMod& mod, int32_t bound);
// 准入。context 默认时施加者就是接收者，没有事件目标。
void admit(World& world, Entity entity, int32_t buffId, const BuffContext& context = {});
// 准入一条特殊能力，并在配置要求时触发 InitAbility。
void admitAbility(World& world, Entity entity, int32_t abilityId, Entity applicator = {});
// 只触发指定特殊能力的事件，不分派同列表内的其它能力。
void fireAbility(World& world, Entity entity, int32_t abilityId, conf::battle::TriggerPoint point);
// 受击保护唯一入口。AirJuggle / PvpHit：英雄且未持有浮空或 PVP 保护标记时挂该标记，再挂白框；
// GetUp：英雄挂起身标记再挂白框；Revive：直接挂复活无敌。Frame 与 None 不能直接授予。
void grantHitProtect(World& world, Entity entity, conf::battle::HitProtectRole role);
// 移除该 id 的全部实例。逻辑立即失效。
void remove(World& world, Entity entity, int32_t buffId);
// 按规则移除一层或全部层。
void removeRule(World& world, Entity entity, int32_t ruleId, bool all);
// 同步触发。新实例不接收正在进行的这一次分派。
void fire(World& world, Entity entity, conf::battle::TriggerPoint point, const BuffContext& context = {});
// 召唤物死亡：主人身上的链接提前失效。
void notifySummonDeath(World& world, Entity owner);
// P2：周期、冷却、监视、特殊能力计时。
void tick(World& world);
}  // namespace buff::rules
}  // namespace mugen::sim
