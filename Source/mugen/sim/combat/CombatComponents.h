#pragma once
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/Fixed.h"
#include <vector>

namespace mugen::sim
{
// 角色当前资源及其上限。
struct HealthComponent
{
    // 当前生命值。
    Fixed hp;
    // 当前魔法值。
    Fixed mp = Fixed::fromInt(100);
    // 当前能量值。
    Fixed ep;
    // 生命上限。
    Fixed maxHp;
    // 魔法上限。
    Fixed maxMp = Fixed::fromInt(100);
    // 能量上限。
    Fixed maxEp = Fixed::fromInt(1000);
    // 可吸收的剩余伤害。
    Fixed shield;
    // 护盾消耗倍率，按伤害吸收时未参与计算。
    Fixed shieldConsumeScale = Fixed::fromInt(1);
    // 锁血记录，改血时的实际下限取自属性 HpLock。
    Fixed hpLock;
    // 是否允许损失生命或接受打击。
    bool beHitEnabled = true;
    // 是否已判定死亡。
    bool dead = false;
    // 生命变化的比较基线。资源更新时采样，每次实际改血前再更新。
    Fixed prevHp;
    // 暴气扣费前采样的能量，用于事件条件比较。
    Fixed prevEp;
    // 机械单位仅在剩余次数为正时扣次，最后一次直接判死。
    int32_t machineHitsRemaining = 0;
    MG_REFLECT(HealthComponent, hp, mp, ep, maxHp, maxMp, maxEp, shield, shieldConsumeScale, hpLock,
               beHitEnabled, dead, prevHp, prevEp, machineHitsRemaining)
};
// 顿帧与定身共享暂停标记，各系统按自身规则决定是否停止推进。
struct PauseComponent
{
    // 顿帧剩余毫秒。
    Fixed freezeMs;
    // 定身剩余毫秒。
    Fixed staticMs;
    // 本帧是否处于暂停（顿帧或定身任一大于 0）。
    bool paused = false;
    // 定身复位时间（毫秒）。
    Fixed staticResetAtMs;
    MG_REFLECT(PauseComponent, freezeMs, staticMs, paused, staticResetAtMs)
};
// 每个攻击体上次碰撞时的接触记录，用于区分首次、持续和结束接触。
struct ContactMemoryComponent
{
    // 按目标创建顺序保留带世代的句柄。
    std::vector<Entity> contacts;
    MG_REFLECT(ContactMemoryComponent, contacts)
};
}  // namespace mugen::sim
