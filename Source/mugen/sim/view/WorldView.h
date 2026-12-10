#pragma once

#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/Fixed.h"
#include "mugen/core/math/FixedVec2.h"
#include "mugen/core/math/FixedVec3.h"
#include "mugen/conf/GameDef.h"
#include "mugen/sim/WorldSetup.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace mugen::sim
{
class World;
struct PresentationEvent;

// 地图入口的权威只读身份；回退恢复也应按不相等判定入口变化。
struct MapPresentationView
{
    // 已加载的地图配置键。
    std::string mapKey;
    // 当前战斗房间或初始城镇标识。
    int32_t roomId = 0;
    // 最近一次成功换房的逻辑帧；初始进入为 0。
    uint64_t enteredFrame = 0;

    // 同时比较地图、房间与入口帧，不依赖帧号递增。
    bool operator==(const MapPresentationView&) const = default;
};

// Boss 警告的权威发生与绑定事实，可在回退或资源异步完成后重新读取。
struct BossWarningView
{
    // 当前房间是否发生过 Boss 警告。
    bool present = false;
    // 此刻是否仍阻塞角色更新；入口当帧为假。
    bool blocking = false;
    // 当前房间标识，与 startFrame 组成发生身份。
    int32_t roomId = 0;
    // ReadySpine 进入的逻辑帧。
    uint64_t startFrame = 0;
    // 绑定配置给出的阻塞帧数。
    uint64_t durationFrames = 0;
    // 从入口帧推导的未缩放经过帧数，到期后继续增加以支持表现尾段。
    uint64_t elapsedFrames = 0;
    // 警告背景资源配置标识。
    int32_t resourceId = 0;
    // 警告背景的解锁动画名。
    std::string animation;
    // 本房间配置的 Boss Spine 资源标识。
    int32_t bossSpineId = 0;

    // 比较完整投影，便于验证回退恢复与查询纯度。
    bool operator==(const BossWarningView&) const = default;
};

// 表现层可见实体的种类。召唤物与角色共用 Role。
enum class VisualEntityKind : uint8_t
{
    // 角色或召唤物。
    Role = 0,
    // 特效。
    Effect = 1,
    // 障碍。
    Obstacle = 2,
    // 物品。
    Goods = 3,
    // 传送门。
    Portal = 4,
};

// 由角色当前逻辑状态导出的只读表现活动。
enum class VisualRoleActivity : uint8_t
{
    // 非角色或不属于待机、走跑的状态。
    Other,
    // 角色处于待机状态。
    Idle,
    // 角色处于走或跑状态。
    Moving,
};

// 表现层遍历用的可视实体快照。
struct VisualEntityView
{
    // 实体句柄。
    Entity entity;
    // 可视种类。
    VisualEntityKind kind = VisualEntityKind::Role;
    // 当前角色活动；非角色或缺少角色状态时为 Other。
    VisualRoleActivity roleActivity = VisualRoleActivity::Other;
    // 配置标识。
    int32_t configId = 0;
    // 世界坐标。
    FixedVec3 position;
    // 水平朝向，仅取 -1 或 1。
    int32_t towardX = 1;
    // 纵深朝向向量。
    Fixed vectorZ = Fixed::fromInt(1);
    // 动作文件。
    std::string motionFile;
    // 当前动作名称。
    std::string motionName;
    // 当前动作入口标识。
    std::string entryId;
    // 是否循环播放。
    bool loop = true;
    // 当前动作播放时间。
    Fixed timeMs;
    // 动作播放倍率；顿帧或定身时为 0。
    Fixed actionScale = Fixed::fromInt(1);
    // 当前绑定片段或已取得的曝气门闩要求残影持续开启。
    bool ghostActive = false;
    // 顿帧或定身暂停残影采样，与动作倍率及房间警告无关。
    bool ghostSamplingPaused = false;
    // 当前隐身状态；此事实不受观察者是否存在影响。
    bool stealthActive = false;
    // 对显式观察者的方向性敌对关系；没有观察者时为空。
    std::optional<bool> hostileToViewer;
    // 角色配置给出的顶点偏移；非角色为零。
    FixedVec2 vertexPos;
    // 当前生命占比限制在 [0,1]；缺少生命或上限非正时为零。
    Fixed hpRatio;
    // 当前观察者可见且尚未判死的普通怪物或怪物机关允许头顶生命条。
    bool showOverheadHp = false;
};

// 一个角色 Buff 实例的只读表现事实；不包含仿真或绘制进度。
struct BuffPresentationView
{
    // Buff 实例序号。
    uint32_t serial = 0;
    // 当前配置标识。
    int32_t buffId = 0;
    // 逻辑已移除但仍在等待结算清理。
    bool removing = false;
};

// 身体共享描边画布的当前样式，不参与快照布局。
enum class ProtectionOutlineKind : uint8_t
{
    None,        // 没有有效描边来源。
    SuperArmor,  // 红色填充与红金双色描边。
    WhiteFrame,  // 白色填充与白色描边。
};

// 已取得描边所有权的只读事实；经过时间仍由渲染时钟管理。
struct ProtectionOutlineView
{
    ProtectionOutlineKind kind = ProtectionOutlineKind::None;  // 最先存活来源的样式。
    uint32_t serial = 0;                                       // 该来源的实例序号。
    int32_t buffId = 0;                                        // 该来源的配置标识。
    bool openingZoom = false;                                 // 是否播放开场缩放。
    std::vector<uint32_t> sourceSerials;                       // 全部有效来源，判断重叠交接。

    bool operator==(const ProtectionOutlineView&) const = default;
};

// 实体角色身份只读摘要。
struct EntityRoleInfoView
{
    // 是否读到有效角色身份。
    bool valid = false;
    // 角色配置标识。
    int32_t roleId = 0;
    // 角色类型。
    EntityRoleType roleType = EntityRoleType::kNone;
    // 阵营。
    EntityCamp camp = EntityCamp::Neutral;
};

// 城镇角色移动只读摘要。
struct TownMovementView
{
    // 是否读到有效移动状态。
    bool valid = false;
    // 世界坐标。
    FixedVec3 position;
    // 当前速度。
    FixedVec3 velocity;
    // 水平朝向，仅取 -1 或 1。
    int32_t towardX = 1;
    // 当前动作名称。
    std::string motionName;
    // 是否处于走或跑。
    bool moving = false;
};

namespace view
{
// 显式观察者；空值不进行隐身过滤，非空句柄必须存活且具有身份。
using ViewerContext = std::optional<Entity>;

// 读取地图入口身份，不推进或缓存表现状态。
MapPresentationView readMapPresentation(const World& world);
// 读取 Boss 警告发生事实与当前权威进度，不推进表现或房间状态。
BossWarningView readBossWarning(const World& world);
// 当前已推进的逻辑帧号。
uint64_t worldFrame(const World& world);
// 当前逻辑帧的毫秒时长。
Fixed worldDtMs(const World& world);
// 固定逻辑帧的毫秒数。
Fixed logicDtMs();
// 上一帧产生的表现事件。
const std::vector<PresentationEvent>& worldEvents(const World& world);
// 跳过待回收、休眠和对观察者隐身的敌对实体，保留仍活动的死亡角色。
// 空观察者保留所有隐身实体，不推断当前玩家或跟随目标。
void collectVisualEntities(const World& world, std::vector<VisualEntityView>& out,
                           ViewerContext viewer = std::nullopt);
// 收集实体的 Buff Spine 所需只读事实，包括等待移除的实例。
void collectBuffPresentation(const World& world, Entity entity, std::vector<BuffPresentationView>& out);
// 只读取真正合闩的当前描边来源，不执行条件或依赖历史表现事件。
ProtectionOutlineView readProtectionOutline(const World& world, Entity entity);
// 返回槽位对应的玩家实体；越界或不存在时返回空实体。
Entity playerEntity(const World& world, uint32_t slot);
// 收集当前可见角色与召唤物的世界坐标，供回滚纠偏采样。
void collectRolePositions(const World& world, std::vector<std::pair<Entity, FixedVec3>>& out);
// 读取实体世界坐标；不可见或缺失变换时返回假。
bool readEntityPosition(const World& world, Entity entity, FixedVec3& outPos);
// 读取实体角色身份。
EntityRoleInfoView readEntityRoleInfo(const World& world, Entity entity);
// 立即生成城镇可控角色并返回实体。
Entity spawnTownRole(World& world, int32_t roleId, int32_t level, const FixedVec3& position, int32_t towardX,
                     std::optional<uint32_t> playerSlot);
// 立即生成城镇远端木偶并返回实体。
Entity spawnTownPuppet(World& world, int64_t playerId, int32_t roleId, const FixedVec3& position, int32_t towardX);
// 立即生成城镇常开传送门并返回实体（仅展示与位置，触发逻辑由城镇界面处理）。
Entity spawnTownPortal(World& world, int32_t portalId, const FixedVec3& position);
// 从玩家槽位移除并销毁城镇实体。
void destroyTownEntity(World& world, Entity entity);
// 读取城镇实体移动状态。
TownMovementView readTownMovement(const World& world, Entity entity);
// 写入城镇实体世界坐标。
void setTownEntityPosition(World& world, Entity entity, const FixedVec3& position);
// 收集角色战斗中会引用的特效 Spine 资源 id，升序去重；仅角色配置与 AI，不含职业装配技能。
std::vector<int32_t> collectRoleEffectSpineIds(int32_t roleId, int32_t aiDifficulty = 0);
// 收集玩家按其装配在战斗中会引用的特效 Spine 资源 id，升序去重。
std::vector<int32_t> collectPlayerEffectSpineIds(const PlayerSetup& setup);
// 收集战斗装配与房间怪物引用的特效配置，升序去重；仅供预建显示节点。
std::vector<int32_t> collectBattleEffectIds(const WorldSetup& setup);
}  // namespace view
}  // namespace mugen::sim
