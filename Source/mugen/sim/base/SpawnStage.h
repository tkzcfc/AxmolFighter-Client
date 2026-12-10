#pragma once
#include "mugen/core/ecs/Entity.h"
#include <cstdint>

namespace mugen::sim
{
// 出生阶段（R3）：记录实体由哪个同步点创建，用于出生帧内的行动门控。
// 数值越大越晚；大于 RoleTimeline 的实体在出生帧内不参与逐实体推进。
enum class SpawnStage : uint8_t
{
    // 角色时间轴之后的同步点：本帧参与特效遍、位移、动画。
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
    // 特殊能力创建来源；当前仅保留反射表示。
    Capability = 1
};

// 排队根特效的未来登记引用，不替代实例上的根句柄历史。
struct AbilityRef
{
    // 能力持有者，保留世代以区分槽位复用。
    Entity holder{};
    // 持有者上的能力实例序号；零为空引用。
    uint32_t serial = 0;
    MG_REFLECT(AbilityRef, holder, serial)
};
}  // namespace mugen::sim
