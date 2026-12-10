#pragma once
#include "mugen/sim/Events.h"
#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/Fixed.h"

namespace mugen::sim
{
class World;
struct HealthComponent;
namespace health::rules
{
// 扣血或回血：统一执行受击保护与 hitRestrain，夹到 [0, maxHp]，发出 HpEvent。
// Cost 不受受击许可限制；护盾、锁血与免死仍按普通资源变化处理。
// 机械单位跳过免死与生命归零判死，仍触发生命变化钩子。
void applyDelta(World& world, Entity entity, Fixed delta, HpCause cause, Entity source, Entity effect = {},
                   bool ignoreShield = false);
// 机械单位每次消耗一个正受击次数；仅本次耗尽并判死时返回 true，非正次数与已死状态不变。
bool applyMachineHit(World& world, Entity entity, Entity source, Entity effect = {});
// 限时召唤倒计时归零：一次性停表并直接判死，不触发伤害、生命变化或免死钩子。
void expireSummon(World& world, Entity entity);
// 工厂只给限时召唤添加 SummonComponent；负剩余寿命表示已到期，永久归属角色没有此组件。
bool isExpiredTimedSummon(const World& world, Entity entity);
// 是否已判定死亡；只读取 dead 标记。
bool isDead(const HealthComponent& health);
}  // namespace health::rules
}  // namespace mugen::sim
