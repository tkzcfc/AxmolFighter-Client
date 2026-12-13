#pragma once
#include "Events.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "WorldSetup.h"
#include "mugen/sim/motion/MapRegion.h"
#include "mugen/sim/room/KoSlowMotion.h"
#include "mugen/sim/room/RoomComponents.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/core/ecs/EventQueue.h"
#include "mugen/core/math/Random.h"
#include "mugen/core/math/FixedVec3.h"
#include "mugen/conf/tables/MapTables.h"
#include "mugen/conf/GameDef.h"
#include <map>
#include <tuple>

namespace mugen::sim
{
// 每场世界独有的固定帧时钟。
struct WorldClock
{
    // 已推进的逻辑帧序号。
    uint64_t frame = 0;
    // 累计每帧缩放后的毫秒数，慢放时不能用帧号换算。
    Fixed elapsedMs;
    // 本帧按秒缩放的时长。
    Fixed dtSec = kLogicDtSec;
    // 本帧按毫秒独立缩放的时长。
    Fixed dtMs = kLogicDtMs;
    MG_REFLECT(WorldClock, frame, elapsedMs, dtSec, dtMs)
};
// 每场世界独有的确定性随机数状态；逻辑代码只经它抽样。
struct RngState
{
    // 本场唯一的随机数发生器。
    Random random;
    MG_REFLECT(RngState, random)
};
// 慢放只缩放逻辑时长，帧号仍逐帧递增。
struct SlowMotion
{
    // 应用于逻辑时间的缩放倍率。
    Fixed scale = Fixed::fromInt(1);
    // 仍需保持缩放的逻辑帧数。
    uint32_t remainingFrames = 0;
    // KO 期间由曲线更新倍率，剩余帧数仍照常递减。
    room::KoSlowMotion ko;
    MG_REFLECT(SlowMotion, scale, remainingFrames, ko)
};
// 玩家槽位到角色实体的确定性映射。
struct PlayerSlots
{
    // 按玩家槽位保存其控制的实体句柄。
    std::map<uint32_t, Entity> entities;
    MG_REFLECT(PlayerSlots, entities)
};
// 房间级状态（含房间状态机、波次、复活与胜负结算）。
struct RoomState
{
    // 当前房间标识。
    int32_t roomId = 0;
    // 是否启用房间流程。
    bool enabled = false;
    // 暂停房间流程，世界时钟仍继续推进。
    bool paused = false;
    // 本房间已触发 KO，曲线是否仍在播放由 SlowMotion 记录。
    bool ko = false;
    // 检测到 Boss 清空后先登记，下一次进入对应房间分支时才启动慢放。
    bool pendingKo = false;
    // 本房间是否生成过 Boss。
    bool haveBoss = false;
    // 房间类型（Normal 房间胜利直接结束且无 KO 慢放）。
    mugen::EnumRoomType roomType = mugen::EnumRoomType::Normal;
    // 房间战斗规则。PvE 仅 None 和 Clear 规则允许 Boss 清空触发 KO 慢放。
    EnumBattleRule battleRuleType = EnumBattleRule::None;
    // 本场房间配置（波次、限时、掉落率等运行时读取）。
    conf::RoomConfig config;
    // Boss 警告发生事实与确定性阻塞期限。
    BossWarningState warning;
    // 房间当前所处的流程阶段。
    mugen::RoomState state = mugen::RoomState::None;
    // 等待切换的状态，每次推进最多取队首一项。
    std::vector<mugen::RoomState> pending;
    // 已安排过的状态，出队后仍用于去重。
    std::vector<mugen::RoomState> recorded;
    // 队首状态的剩余等待时间，按缩放后的毫秒递减。
    Fixed waitMs;
    // PvP 回合经过秒数。
    Fixed gameSeconds;
    // PvE 副本限时，按累计副本秒数判断。
    Fixed limitSeconds;
    // 当前波次下标。
    int32_t wave = 0;
    // 距离下一波的缩放毫秒数，等待复活期间不递减。
    Fixed waveTimerMs;
    // 倒计时到期后保留，供后续波次判定消费。
    bool waveReady = false;
    // 等待复活标记。
    bool reviving = false;
    // 最终结果与返回城镇请求。
    bool victory = false;
    bool failure = false;
    bool returnToTown = false;
    // 待房间流程消费的死亡完成句柄，按发生顺序去重。实体可能已经回收。
    std::vector<Entity> roleDeaths;
    // 本帧末登记、下一帧末处理的目标房间，0 表示没有换房请求。
    int32_t transferRoom = 0;
    // 进入目标房间后的朝向和落点。
    int32_t transferToward = 1;
    FixedVec3 transferPosition;
    // 准入时记录钥匙消耗，成功进入目标房间后才扣除。
    int32_t transferKeyCost = 0;
    // 决斗使用独立的淘汰和超时判定。
    bool pvp = false;
    // 回合经过秒数严格超过此值才判超时。
    Fixed pvpTimeLimit;
    // 决斗获胜阵营，0 表示没有胜方。
    int32_t winnerCamp = 0;
    // 自动拾取剩余毫秒，按未缩放帧时长递减，-1 表示空闲。
    Fixed autoPickRemainingMs = Fixed::fromInt(-1);
    MG_REFLECT(RoomState, roomId, enabled, paused, ko, pendingKo, haveBoss, roomType,
               battleRuleType, config, warning, state, pending, recorded, waitMs, gameSeconds, limitSeconds,
               wave, waveTimerMs, waveReady, reviving, victory, failure,
               returnToTown, roleDeaths, transferRoom, transferToward, transferPosition,
               transferKeyCost, pvp, pvpTimeLimit, winnerCamp, autoPickRemainingMs)
};
// 一次 PvE 世界的跨房间事实；仅房间规则库写入，重新初始化世界时恢复默认值。
struct CopyRunState
{
    // 按房间状态与复活等待门控累计的副本秒数。
    Fixed elapsedSeconds;
    // 本次副本已经使用的复活次数。
    int32_t usedRevives = 0;
    // 到达 Process 的房间，按首次进入顺序保存。
    std::vector<int32_t> visitedRooms;
    // 本次副本可用的传送门钥匙数量。
    int32_t portalKeys = 0;
    // 已收集或销毁的配置放置，运行时掉落不登记。
    std::vector<RoomPlacement> releasedPlacements;
    MG_REFLECT(CopyRunState, elapsedSeconds, usedRevives, visitedRooms, portalKeys, releasedPlacements)
};
// 生成登记表：各配置的 ordinal 计数（语义键 role:<configId>#<n>）。
struct SpawnRegistry
{
    // 配置标识 -> 已生成数量。
    std::map<int32_t, uint32_t> ordinalCounts;
    // 取并递增指定配置的下一个 ordinal（从 1 起）。
    uint32_t next(int32_t configId)
    {
        return ++ordinalCounts[configId];
    }
    MG_REFLECT(SpawnRegistry, ordinalCounts)
};
// 受击者的延迟顿帧，等待时间和生效时长分别保存。
struct ScheduledAction
{
    // 唯一标识。
    uint64_t id = 0;
    // 受击者句柄，到期时按世代核对有效性。
    Entity owner;
    // 到期剩余毫秒。
    Fixed dueMs;
    // 登记序号，同帧到期的动作按列表中的登记顺序处理。
    uint64_t seq = 0;
    // 顿帧延迟：到期时写入受击者的顿帧时长。
    Fixed freezeMs;
    MG_REFLECT(ScheduledAction, id, owner, dueMs, seq, freezeMs)
};
// 跨帧保存尚未到期的动作，回滚后从各自的剩余时间继续。
struct ScheduledActions
{
    // 按登记顺序保存的活动动作。
    std::vector<ScheduledAction> actions;
    // 下一个动作标识。
    uint64_t nextId = 1;
    // 下一个登记序号。
    uint64_t nextSeq = 0;
    // 登记顿帧延迟并返回标识；到期后写受击者顿帧。
    uint64_t add(Entity owner, Fixed dueMs, Fixed freezeMs)
    {
        actions.push_back({nextId, owner, dueMs, nextSeq++, freezeMs});
        return nextId++;
    }
    // 取消指定实体的全部动作。
    void cancelOwner(Entity owner)
    {
        std::erase_if(actions, [owner](const ScheduledAction& a) { return a.owner == owner; });
    }
    MG_REFLECT(ScheduledActions, actions, nextId, nextSeq)
};
}  // namespace mugen::sim

// 单例登记顺序决定快照类型编号。新增帧内队列时需同时核对帧末清理。
// clang-format off
#define MG_SINGLETON_LIST(X)         \
    X(WorldClock)                    \
    X(RngState)                      \
    X(SlowMotion)                    \
    X(PresentationEvents)            \
    X(PlayerSlots)                   \
    X(MapRegion)                     \
    X(RoomState)                     \
    X(SpawnRegistry)                 \
    X(ScheduledActions)              \
    X(EventQueue<SpawnRequest>)      \
    X(EventQueue<DespawnRequest>)    \
    X(EventQueue<TransformRequest>)  \
    X(EventQueue<DeathRequest>)      \
    X(EventQueue<RoomRequest>)       \
    X(EventQueue<SpawnEvent>)        \
    X(EventQueue<ContactEvent>)      \
    X(EventQueue<HitEvent>)          \
    X(EventQueue<HpEvent>)           \
    X(EventQueue<DeathEvent>)        \
    X(EventQueue<CastEvent>)         \
    X(EventQueue<ActionEvent>)       \
    X(EventQueue<StateEvent>)        \
    X(EventQueue<BuffEvent>)         \
    X(EventQueue<CueEvent>)          \
    X(EventQueue<RoomEvent>)         \
    X(EventQueue<DespawnEvent>)      \
    X(EventQueue<DisplacementEvent>) \
    X(EventQueue<HitStopEvent>)       \
    X(CopyRunState)                   \
    X(EventQueue<DeathCompletedEvent>)
// clang-format on

namespace mugen::sim
{
#define MG_SIM_SINGLETON_TUPLE(T) \
    , std::tuple<T> {}
// 由登记表展开的 ECS 单例元组。
using Singletons = decltype(std::tuple_cat(std::tuple<> {} MG_SINGLETON_LIST(MG_SIM_SINGLETON_TUPLE)));
#undef MG_SIM_SINGLETON_TUPLE
}  // namespace mugen::sim
