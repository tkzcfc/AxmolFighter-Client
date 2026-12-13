#pragma once
#include <cstdint>
#include <vector>

namespace mugen::sim
{
struct PlayerSetup;
struct WorldSetup;
namespace present
{
// 按角色配置与 AI 收集 Spine 资源编号，升序去重，不含职业装配技能。
std::vector<int32_t> collectRoleEffectSpineIds(int32_t roleId, int32_t aiDifficulty = 0);
// 按玩家装配收集 Spine 资源编号，升序去重。
std::vector<int32_t> collectPlayerEffectSpineIds(const PlayerSetup& setup);
// 按玩家装配和房间怪物收集 EffectDef 编号，升序去重，供预建显示节点。
std::vector<int32_t> collectBattleEffectIds(const WorldSetup& setup);
}
}
