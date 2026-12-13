#pragma once
#include <cstdint>
#include <vector>

namespace mugen::sim
{
struct PlayerSetup;
struct WorldSetup;
namespace present
{
// 收集角色战斗中会引用的特效 Spine 资源 id，升序去重；仅角色配置与 AI，不含职业装配技能。
std::vector<int32_t> collectRoleEffectSpineIds(int32_t roleId, int32_t aiDifficulty = 0);
// 收集玩家按其装配在战斗中会引用的特效 Spine 资源 id，升序去重。
std::vector<int32_t> collectPlayerEffectSpineIds(const PlayerSetup& setup);
// 收集战斗装配与房间怪物引用的特效配置，升序去重；仅供预建显示节点。
std::vector<int32_t> collectBattleEffectIds(const WorldSetup& setup);
}
}
