#include "mugen/sim/room/RoomWarning.h"

#include "mugen/sim/World.h"

namespace mugen::sim::room::rules
{
// 用帧差避免截止帧加法溢出，恢复到入口之前时也不产生阻塞。
bool bossWarningBlocking(const World& world)
{
    const auto& warning = world.ecs().singleton<RoomState>().warning;
    const uint64_t frame = world.frame();
    return warning.phase == BossWarningPhase::BossBlocking && frame > warning.startFrame &&
           frame - warning.startFrame <= warning.durationFrames;
}

// 剧情只在本地非 PVP 战斗中生效；异常状态不会改变联网或练习语义。
bool storyDoing(const World& world)
{
    const auto& room = world.ecs().singleton<RoomState>();
    return world.setup().mode == WorldMode::Battle && !world.setup().pvp && !room.pvp &&
           room.state == mugen::RoomState::StoryDoing;
}

// 从身份分类读取角色事实，不缓存受阻实体集合。
bool roleUpdatesBlocked(const World& world, Entity entity)
{
    const auto* identity = world.ecs().tryGet<IdentityComponent>(entity);
    return identity && identity->kind == SpawnKind::Role && (bossWarningBlocking(world) || storyDoing(world));
}
}  // namespace mugen::sim::room::rules
