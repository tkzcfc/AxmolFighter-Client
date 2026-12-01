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
// Cost 表示召唤物寿命到期的直接置零，不受受击保护限制；跨过死亡线时立即 dead 并追加 DeathRequest（R6）。
// S2 的护盾、锁血、免死挂在写入之前。
void applyDelta(World& world, Entity entity, Fixed delta, HpCause cause, Entity source, Entity effect = {},
                  bool ignoreShield = false);
// 是否已判定死亡（dead 或生命耗尽且上限有效）。
bool isDead(const HealthComponent& health);
}  // namespace health::rules
}  // namespace mugen::sim
