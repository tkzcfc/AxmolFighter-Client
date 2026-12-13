#pragma once
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/ecs/Entity.h"
#include "mugen/sim/base/SpawnStage.h"
#include <vector>

namespace mugen::sim
{
// 特效实体的归属、技能来源与生命周期共享数据。
struct EffectInfoComponent
{
    // 特效配置标识。
    int32_t configId = -1;
    // 战斗归属的主人，可与放置基准不同。
    Entity owner;
    // 无后继的受击特效按配置和目标复用。
    Entity hitEntity;
    // 当前技能配置 ID。
    int32_t skillId = -1;
    // 槽首技能配置 ID。
    int32_t baseSkillId = -1;
    // 技能槽位下标。
    int32_t slot = 0;
    // 出生时记录的技能属性来源。
    Entity attributeSource;
    // 是否允许结束后派生后继特效。
    bool next = true;
    // 创建类别决定是否触发能力的命中后回调，后继也继承此类别。
    EffectCreatorKind creatorKind = EffectCreatorKind::Ordinary;
    MG_REFLECT(EffectInfoComponent, configId, owner, hitEntity, skillId, baseSkillId, slot, attributeSource,
               next, creatorKind)
};
// 特效命中追踪：本帧命中数、命中间隔、已命中目标去重。
struct HitTrackerComponent
{
    // 本帧命中次数。
    int32_t hitCount = 0;
    // 命中间隔剩余（毫秒）。
    Fixed hitInterval;
    // 配置的命中间隔为 -1 时，按实体去重。
    std::vector<Entity> hitTargets;
    MG_REFLECT(HitTrackerComponent, hitCount, hitInterval, hitTargets)
};
// 特效寿命策略（autoRelease）。
struct LifetimeComponent
{
    // autoRelease：0 片段退出销毁、1 片段放完销毁、2/3 命中目标数达标销毁（3 触发后继）。
    int32_t autoRelease = 0;
    MG_REFLECT(LifetimeComponent, autoRelease)
};
// 持续以目标的位置和朝向为基准放置特效。
struct FollowComponent
{
    // 出生时设为特效主人。
    Entity target;
    // 模式 1 正常跟随，模式 2 跟随后贴地。
    int32_t mode = 0;
    MG_REFLECT(FollowComponent, target, mode)
};
}  // namespace mugen::sim
