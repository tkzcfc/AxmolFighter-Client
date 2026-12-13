#pragma once
#include "mugen/core/ecs/Entity.h"
#include <cstdint>

namespace mugen::sim
{
// 同步点按执行先后编号。晚于 RoleTimeline 出生的实体要到下一帧才推进位移、动画和碰撞框采样。
enum class SpawnStage : uint8_t
{
    // 角色时间轴结束，新特效仍参与本帧特效时间轴。
    RoleTimeline = 0,
    // 特效时间轴之后的同步点：下一帧起行动。
    EffectTimeline = 1,
    // 战斗阶段之后的同步点。
    Combat = 2,
    // 生命周期阶段之后的同步点。
    Lifecycle = 3,
    // 房间阶段之后的同步点。
    Room = 4
};

// 特效的创建类别，与能力实例持有的根句柄归属分开表示。
enum class EffectCreatorKind : uint8_t
{
    // 普通创建来源。
    Ordinary = 0,
    // 能力来源的特效命中后跳过能力的 AfterHit，普通 Buff 的 AfterHit 仍可触发。
    Capability = 1
};

// 根特效排队期间用持有者和实例序号定位能力，实体化后由能力实例保存根句柄。
struct AbilityRef
{
    // 能力持有者，保留世代以区分槽位复用。
    Entity holder{};
    // 持有者上的能力实例序号；零为空引用。
    uint32_t serial = 0;
    MG_REFLECT(AbilityRef, holder, serial)
};
}  // namespace mugen::sim
