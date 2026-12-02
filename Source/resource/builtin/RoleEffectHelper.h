#pragma once

#include <cstdint>

namespace mugen::sim
{
struct PlayerSetup;
}

namespace gameres
{

class ResourceLoader;

// 按角色 id 预热怪物 AI 技能会创建的特效 Spine。职业角色必须走 addPlayerEffects。
// 每个 res_spine id 以 SpineResource(resSpineId) 加入 loader，和运行时
// MgSkeletonAnimation::createFromCache(resSpineId) 共用缓存 key。
void addRoleEffects(ResourceLoader& loader, int32_t roleId, int32_t aiDifficulty = 0);
// 按玩家装配预热职业角色战斗技能会创建的特效 Spine。
void addPlayerEffects(ResourceLoader& loader, const mugen::sim::PlayerSetup& setup);

}  // namespace gameres
