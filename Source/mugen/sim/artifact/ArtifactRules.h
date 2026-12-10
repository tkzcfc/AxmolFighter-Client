#pragma once
#include "mugen/sim/artifact/ArtifactComponents.h"
#include "mugen/sim/WorldSetup.h"
#include "mugen/conf/tables/ArtifactTables.h"
#include "mugen/core/ecs/Entity.h"

namespace mugen::sim
{
class World;
namespace artifact::rules
{
// 由（武装、职业、星级）查找作者星级行；找不到返回空。
const conf::ArtifactConfig* findStarRow(int32_t armamentId, int32_t occupation, int32_t star);

// 出生装配：按 PlayerSetup 构造两槽状态；setup 已在边界校验，空槽保持 identity 0。
ArtifactSlotsComponent buildSlots(const PlayerSetup& setup);

// 出生准入星级行作者 buff_id；只准入玩法 Buff，specialAbilityIds 不属于该链。
void admitSpawnBuffs(World& world, Entity entity, const PlayerSetup& setup);

// 纯查询：当前是否满足施放门（控制、非受击/死亡、未禁用、冷却与延迟归零、槽非空）。
bool canCast(const World& world, Entity entity, const ArtifactSlotState& slot);

// 施放该槽：先 Before 再 After，上下文带 item_artifact_skill 元数据标识与 1-based 槽位；
// 随后按作者数据写冷却与延迟，缺省字段保持 0。冷却倍率为 1，ArtifactCdRate 不在此实现。
void cast(World& world, Entity entity, ArtifactSlotState& slot, int32_t index);
}  // namespace artifact::rules
}  // namespace mugen::sim
