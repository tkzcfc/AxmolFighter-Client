#pragma once
#include "mugen/sim/Events.h"
#include "mugen/core/math/Fixed.h"

namespace mugen::conf::battle
{
struct HitDef;
struct EffectDef;
}  // namespace mugen::conf::battle

namespace mugen::sim
{
class World;
namespace combat::rules
{
// 一次命中微管线的值上下文（§6.6）。步骤间只传这份值，不跨系统调用。
struct HitContext
{
    // 触发本次管线的接触。
    ContactEvent contact;
    // 攻击特效。
    Entity effect;
    // 受击目标。
    Entity target;
    // 属性来源（特效主人）。
    Entity attacker;
    // 特效配置标识。
    int32_t effectId = 0;
    // 来源技能与槽首技能。
    int32_t skillId = -1;
    int32_t baseSkillId = -1;
    // 技能槽位下标。
    int32_t slot = 0;
    // 命中配置（进程级只读）。
    const conf::battle::HitDef* hit = nullptr;
    // 特效配置（进程级只读）。
    const conf::battle::EffectDef* effectRow = nullptr;
    // 本次伤害（取整后）。
    Fixed damage;
    // 是否暴击。
    bool critical = false;
    // 本次伤害造成的存活到死亡转变，不受后续同步回调的生命变化影响。
    bool killed = false;
    // 目标是否与释放者同阵营。
    bool friendly = false;
};

// 接触路由只校验结构、逻辑可用性和阵营；缺少命中行仍可走配置的接触 Buff。
bool routeContact(World& world, const ContactEvent& contact, HitContext& ctx);
// 命中预算与初始受击许可；不处理接收方状态或条件，也不修改世界。
bool canHit(const World& world, const HitContext& ctx);
// 步骤 1：接触路由和初始命中门控。通过时填好上下文。
bool gate(World& world, const ContactEvent& contact, HitContext& ctx);
// 步骤 2：更新 HitTrackerComponent（本帧次数、目标去重；间隔由 commitHitInterval 提交）。
void recordHit(World& world, const HitContext& ctx);
// 帧末提交命中间隔（本帧命中后从下一帧起进入间隔冷却）。
void commitHitInterval(World& world, Entity effect);
// 步骤 5：属性闪避。成功则发出 Miss 并结束本次管线。
bool resolveDodge(World& world, const HitContext& ctx);
// 步骤 8：伤害公式。抽样顺序为 Crit 再 Float。
void computeDamage(World& world, HitContext& ctx);
// 步骤 9：经 health::rules 扣血并捕获本次伤害的死亡转变。
void applyDamage(World& world, HitContext& ctx);
// 步骤 10：写攻击者与特效顿帧，受击者顿帧进入延迟表。
void applyHitStop(World& world, const HitContext& ctx);
// 步骤 10：朝向、硬直、受击请求；非受击族则强制打断施法。
void requestHitReaction(World& world, const HitContext& ctx);
// 步骤 14：受击特效 SpawnRequest。
void spawnHitEffects(World& world, const HitContext& ctx);
// 步骤 15：发出命中事实。
void emitHit(World& world, const HitContext& ctx);
// 命中后按倍率回复 EP；曝气状态下不回复。
void recoverEp(World& world, Entity entity, Fixed value);
// 命中结算：仇恨、连击评价与受击回 EP（在 AfterToBeHit 之前）。
void settleHitFeedback(World& world, const HitContext& ctx);
// autoRelease 2/3：命中目标数达标则回收；3 保留后继，2 关闭后继。
void expireByHitCount(World& world);
}  // namespace combat::rules
}  // namespace mugen::sim
