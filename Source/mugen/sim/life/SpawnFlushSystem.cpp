// [4.3s] SpawnFlushSystem(RoleTimeline)
// 读：出生请求、配置、主人与能力创建者
// 写：新实体（RoleTimeline）、出生序号与能力根记录
// 消费：`SpawnRequest`
// 产生：`SpawnEvent`，出生回调可追加或取消请求
// [4.3t] SpawnFlushSystem(EffectTimeline)
// 读：出生请求、配置、主人与能力创建者
// 写：新实体（EffectTimeline）、出生序号与能力根记录
// 消费：`SpawnRequest`
// 产生：`SpawnEvent`，出生回调可追加或取消请求
// [8.s] SpawnFlushSystem(Combat)
// 读：出生请求、配置、主人与能力创建者
// 写：新实体（Combat）、出生序号与能力根记录
// 消费：`SpawnRequest`
// 产生：`SpawnEvent`，出生回调可追加或取消请求
// [9.s] SpawnFlushSystem(Lifecycle)
// 读：出生请求、配置、主人与能力创建者
// 写：新实体（Lifecycle）、出生序号与能力根记录
// 消费：`SpawnRequest`
// 产生：`SpawnEvent`，出生回调可追加或取消请求
// [10.s] SpawnFlushSystem(Room)
// 读：出生请求、配置、主人与能力创建者
// 写：新实体（Room）、出生序号与能力根记录
// 消费：`SpawnRequest`
// 产生：`SpawnEvent`，出生回调可追加或取消请求
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/life/EntityFactory.h"

namespace mugen::sim
{
// 角色片段生成的特效在这里出生，赶上本帧的特效时间轴。
void runSpawnFlushRoleTimeline(World& world)
{
    life::rules::spawnFlush(world, SpawnStage::RoleTimeline);
}

// 本帧特效时间轴已结束，此后出生的特效从下帧开始推进。
void runSpawnFlushEffectTimeline(World& world)
{
    life::rules::spawnFlush(world, SpawnStage::EffectTimeline);
}

// 命中结算后生成受击特效，本帧不再参与碰撞。
void runSpawnFlushCombat(World& world)
{
    life::rules::spawnFlush(world, SpawnStage::Combat);
}

// 房间推进前交付死亡特效、掉落物和回收时派生的后继。
void runSpawnFlushLifecycle(World& world)
{
    life::rules::spawnFlush(world, SpawnStage::Lifecycle);
}

// 在生成表现事件前交付房间推进时排队的新实体。
void runSpawnFlushRoom(World& world)
{
    life::rules::spawnFlush(world, SpawnStage::Room);
}
}  // namespace mugen::sim
