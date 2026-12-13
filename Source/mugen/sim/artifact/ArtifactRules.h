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
// 按武装、职业和星级查找配置，缺行返回空。
const conf::ArtifactConfig* findStarRow(int32_t armamentId, int32_t occupation, int32_t star);

// 预加载和施放共用按配置顺序去重的按钮能力列表。
std::vector<int32_t> buttonAbilityIds(const conf::ArtifactConfig& row);

// 按已校验的玩家配置装配两槽，空槽的武装标识为零。
ArtifactSlotsComponent buildSlots(const PlayerSetup& setup);

// 出生时只准入星级技能的 Buff，跳过特殊能力列表。
void admitSpawnBuffs(World& world, Entity entity, const PlayerSetup& setup);

// 纯查询：当前是否满足施放门（控制、非受击/死亡、未禁用、冷却与延迟归零、槽非空）。
bool canCast(const World& world, Entity entity, const ArtifactSlotState& slot);

// 槽位从 1 起算。两次回调之间增加使用次数，回调结束后写入延迟和冷却。
void cast(World& world, Entity entity, ArtifactSlotState& slot, int32_t index);

// 延迟从正数归零时，按原槽位定向派发一次。
void tickTimers(World& world, Entity entity, ArtifactSlotsComponent& slots, Fixed dtSec);
}  // namespace artifact::rules
}  // namespace mugen::sim
