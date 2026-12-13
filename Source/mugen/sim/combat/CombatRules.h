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
// 一次接触的路由信息与结算结果，同步回调之间只保留实体句柄和只读配置。
struct HitContext
{
    // 原始接触及交点。
    ContactEvent contact;
    // 攻击特效。
    Entity effect;
    // 受击目标。
    Entity target;
    // 属性来源（特效主人）。
    Entity attacker;
    // 特效配置标识。
    int32_t effectId = 0;
    // 产生特效的技能。
    int32_t skillId = -1;
    // 来源技能槽的基础技能。
    int32_t baseSkillId = -1;
    // 技能槽位下标。
    int32_t slot = 0;
    // 命中配置，只有接触效果时可为空。
    const conf::battle::HitDef* hit = nullptr;
    // 特效配置（进程级只读）。
    const conf::battle::EffectDef* effectRow = nullptr;
    // 取整后的公式伤害，护盾吸收和锁血不会改写此值。
    Fixed damage;
    // 是否暴击。
    bool critical = false;
    // 机械次数耗尽或本次改血导致的死亡，后续命中回调不再重算。
    bool killed = false;
    // 目标是否与释放者同阵营。
    bool friendly = false;
};

// 命中预算与初始受击许可；不处理接收方状态或条件，也不修改世界。
bool canHit(const World& world, const HitContext& ctx);
// 合并接触路由与命中许可，供只关心可命中目标的调用方使用。
bool gate(World& world, const ContactEvent& contact, HitContext& ctx);
// 立即消耗本帧次数，按配置记住已命中目标。
void recordHit(World& world, const HitContext& ctx);
// 整批接触结算后再写命中间隔。
void commitHitInterval(World& world, Entity effect);
// 属性闪避成功时发出 Miss。
bool resolveDodge(World& world, const HitContext& ctx);
// 先抽暴击再抽伤害浮动，计算公式伤害。
void computeDamage(World& world, HitContext& ctx);
// 经生命规则扣血并记录本次判死结果。
void applyDamage(World& world, HitContext& ctx);
// 按开关写攻击者与特效顿帧，受击者顿帧进入延迟表。
void applyHitStop(World& world, const HitContext& ctx);
// 更新朝向与硬直，按目标受击状态和存活情况决定受击请求与打断。
void requestHitReaction(World& world, const HitContext& ctx);
// 按配置顺序生成或复用受击特效。
void spawnHitEffects(World& world, const HitContext& ctx);
// 记录命中事实，包含公式伤害为零的命中。
void emitHit(World& world, const HitContext& ctx);
// 命中后按倍率回复 EP，暴气期间不回复。
void recoverEp(World& world, Entity entity, Fixed value);
// 命中结算：仇恨、连击评价与受击回 EP（在 AfterToBeHit 之前）。
void settleHitFeedback(World& world, const HitContext& ctx);
// autoRelease 2/3：命中目标数达标则回收；3 保留后继，2 关闭后继。
void expireByHitCount(World& world);
}  // namespace combat::rules
}  // namespace mugen::sim
