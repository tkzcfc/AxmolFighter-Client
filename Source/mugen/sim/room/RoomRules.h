#pragma once
#include "mugen/sim/room/RoomComponents.h"
#include "mugen/sim/motion/MotionComponents.h"
#include "mugen/conf/tables/MapTables.h"
#include "mugen/conf/tables/EntityTables.h"
#include "mugen/sim/base/SpawnStage.h"
#include <optional>
#include <string>

namespace mugen::sim
{
class World;
struct SpawnRequest;
namespace room::rules
{
// 从已验证的世界入口读取所选副本；直接房间入口返回空。
const conf::CopyConfig* selectedCopy(const World& world);
// 沿所选副本读取关卡；直接房间入口返回空。
const conf::StageConfig* selectedStage(const World& world);
// 所选副本允许的复活次数；直接房间与 PvP 均为零。
int32_t maxRevives(const World& world);
// 当前跨房间复活预算是否仍可使用。
bool canRevive(const World& world);
// 所选副本给房间怪物附加的等级。
int32_t monsterLevelBonus(const World& world);
// 房间是否已经到达过 Process。
bool isRoomVisited(const World& world, int32_t roomId);
// 指定房间、种类与配置数组位置是否已经释放；查询不登记事实。
bool isPlacementReleased(const World& world, const RoomPlacement& placement);
// 仅记录实体携带的配置放置身份；运行时生成实体与重复释放均不追加记录。
void recordPlacementReleased(World& world, Entity entity);
// 一次性准入待机物品：锁定拾取者、记录放置并授予配置钥匙，之后才允许执行拾取效果。
bool acceptGoodsCollect(World& world, Entity goods, Entity collector, const conf::GoodsConfig& config);
// 纯查询指定开放或传送阶段的门是否可换房；成功返回实际钥匙成本。
std::optional<int32_t> queryPortalTransferCost(const World& world, const PortalStateComponent& portal,
                                              PortalPhase requiredPhase);
// 请求失效时解除本轮传送阶段，避免没有新接触就再次提交旧请求。
void cancelPortalTransfers(World& world);
// 已验证且成功进入目标房间后，恰好扣除请求捕获的钥匙成本。
void spendTransferKeys(World& world, int32_t cost);
// 仅在 Process 入口登记房间，重复进入不增加记录。
void markRoomVisited(World& world, int32_t roomId);
// 消耗一次已经准入的复活请求。
void consumeRevive(World& world);
// 按当前房间状态与复活等待门控推进一次副本时钟。
void advanceRunClock(World& world);
// 进入已验证的战斗房间；调用者保证旧房间已经退出。
void enter(World& world, const conf::RoomConfig& config);
// 房间怪物按角色类型取 monsterLevels 档位得到的基础等级（未含 levelBonus）；该类型不能出现在房间怪物列表时断言。
int32_t monsterBaseLevel(const conf::RoomConfig& config, EntityRoleType type);
// 初始怪物与波次共用规则房间的难度、等级和掉率，只从放置房间读取角色与坐标。
void spawnRoomMonster(World& world, const conf::RoomConfig& ruleRoom, const conf::RoomConfig& placementRoom,
                      size_t configIndex, std::optional<RoomPlacement> placement = std::nullopt);
// 按房间配置生成障碍、物品与传送门（移植旧实现 RoomDirector::load）。
void load(World& world, const conf::RoomConfig& config);
// 生成单个障碍物并返回实体。
Entity spawnObstacle(World& world, int32_t id, const TransformComponent& transform, int32_t level);
// 生成单个物品并返回实体；spurt 为 true 时按抛射阶段出生。
Entity spawnGoods(World& world, int32_t id, const TransformComponent& transform, bool spurt);
// 生成单个传送门并返回实体。
Entity spawnPortal(World& world, int32_t id, const TransformComponent& transform, int32_t destRoom, int32_t toward,
                   PortalLimitType limit, int32_t limitValue, const FixedVec3& destination);
// 传送门阶段 → Spine 动作名；支持字符串与整数动作名，缺配置时回退 transfer/active/close。
std::string portalMotion(const conf::PortalConfig& row, PortalPhase phase);
// 传送门阶段是否循环播放；配置第 2 项为 0 时不循环，缺配置时返回 defaultLoop。
bool portalLoop(const conf::PortalConfig& row, PortalPhase phase, bool defaultLoop);
// 结算实体的死亡掉落（怪物药品与指定物品，移植旧实现 RoomDirector::drop）。
void drop(World& world, Entity entity);
// 胜利后开放全部关闭状态的传送门。
void openPortals(World& world);
// 复活全部已死亡玩家：回满 MP/EP、清 CD、挂无敌 Buff，并置复活请求位。
void revivePlayers(World& world);
// 按生成请求装配房间实体（物品/障碍/传送门），由 SpawnFlushSystem 在同步点调用。
Entity materialize(World& world, const SpawnRequest& request, SpawnStage stage);
}  // namespace room::rules
}  // namespace mugen::sim
