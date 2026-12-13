#pragma once
#include "mugen/sim/role/RoleComponents.h"
#include "mugen/sim/motion/MotionComponents.h"
#include "mugen/sim/anim/AnimComponents.h"
#include "mugen/sim/intent/IntentComponents.h"
#include "mugen/sim/stats/StatsComponents.h"
#include "mugen/sim/stats/StatusFlagsComponent.h"
#include "mugen/sim/combat/CombatComponents.h"
#include "mugen/sim/skill/SkillComponents.h"
#include "mugen/sim/effect/EffectComponents.h"
#include "mugen/sim/buff/BuffComponents.h"
#include "mugen/sim/ai/AiComponents.h"
#include "mugen/sim/life/LifeComponents.h"
#include "mugen/sim/room/RoomComponents.h"
#include "mugen/sim/artifact/ArtifactComponents.h"
#include "mugen/sim/base/SpawnStage.h"
#include "mugen/sim/Events.h"
#include "mugen/core/ecs/Entity.h"
#include "mugen/core/reflect/Reflect.h"
#include "mugen/conf/GameDef.h"
#include <optional>
#include <tuple>

namespace mugen::sim
{
// 出生帧决定首次碰撞的时机，出生同步点决定本帧还能推进哪些动作。
struct BornStamp
{
    // 出生帧号。
    uint64_t frame = 0;
    // 出生同步点。
    SpawnStage stage = SpawnStage::RoleTimeline;
    MG_REFLECT(BornStamp, frame, stage)
};
// 实体身份、阵营与控制归属。
struct IdentityComponent
{
    // 实体种类。
    SpawnKind kind = SpawnKind::Role;
    // 配置标识。
    int32_t configId = 0;
    // 所属阵营位。
    EntityCamp camp = EntityCamp::Our;
    // 可敌对阵营的位掩码。
    EntityCamp hostileMask = kNoCamp;
    // 角色类型标识。
    EntityRoleType roleType = EntityRoleType::kHero;
    // 种族与体型标记，出生时取自 RoleDef，之后不变。
    RoleTag roleTags = kNoRoleTag;
    // 角色等级。
    int32_t level = 1;
    // 出生请求携带的 AI 难度，召唤物可继承主人的实际值，包括 0。
    int32_t aiDifficulty = 1;
    // 可选的控制玩家槽位。
    std::optional<uint32_t> playerSlot;
    // 召唤归属句柄。
    Entity owner;
    // 召唤最终归属句柄。
    Entity rootOwner;
    // 出生时间戳。
    BornStamp born;
    // 同配置的生成序号（语义键 role:<configId>#<n>）。
    uint32_t ordinal = 0;
    MG_REFLECT(IdentityComponent, kind, configId, camp, hostileMask, roleType, roleTags, level, aiDifficulty,
               playerSlot, owner, rootOwner, born, ordinal)
};
// 休眠实体仍保留组件和句柄，例如变身前的角色。需要活跃实体的系统自行筛除。
struct InactiveComponent
{
    // 仅凭组件是否存在判断休眠。
    uint8_t tag = 0;
    MG_REFLECT(InactiveComponent, tag)
};
// 已请求回收的实体仍需执行退出回调，直到 flushDestroyed 才释放槽位。
struct DespawningComponent
{
    // 仅凭组件是否存在判断待回收。
    uint8_t tag = 0;
    MG_REFLECT(DespawningComponent, tag)
};
}  // namespace mugen::sim

// 组件登记顺序决定快照类型编号和签名位，最多登记 64 种。
// clang-format off
#define MG_COMPONENT_LIST(X)   \
    X(InactiveComponent)       \
    X(DespawningComponent)     \
    X(IdentityComponent)       \
    X(PlayerControlComponent)  \
    X(PlayerInputStateComponent) \
    X(IntentComponent)         \
    X(TransformComponent)      \
    X(DisplacementComponent)   \
    X(MotionStateComponent)    \
    X(HitboxesComponent)       \
    X(StatsComponent)          \
    X(StatusFlagsComponent)    \
    X(HealthComponent)         \
    X(PauseComponent)          \
    X(RoleStateComponent)      \
    X(TimeRageComponent)       \
    X(HitStateComponent)       \
    X(SkillBookComponent)      \
    X(SkillCastComponent)      \
    X(ActionTimelineComponent) \
    X(EffectInfoComponent)     \
    X(HitTrackerComponent)     \
    X(LifetimeComponent)       \
    X(FollowComponent)         \
    X(ContactMemoryComponent)  \
    X(BuffListComponent)       \
    X(AbilityListComponent)    \
    X(TauntTableComponent)     \
    X(ComboMeterComponent)     \
    X(AngerComponent)          \
    X(SummonComponent)         \
    X(TransformLinkComponent)  \
    X(ObstacleStateComponent)  \
    X(GoodsStateComponent)     \
    X(PortalStateComponent)    \
    X(DropTableComponent)      \
    X(AiBrainComponent)        \
    X(RoomPlacementComponent)  \
    X(ArtifactSlotsComponent)
// clang-format on

namespace mugen::sim
{
#define MG_SIM_COMPONENT_TUPLE(T) \
    , std::tuple<T> {}
// 由登记表展开的 ECS 组件元组。
using Components = decltype(std::tuple_cat(std::tuple<> {} MG_COMPONENT_LIST(MG_SIM_COMPONENT_TUPLE)));
#undef MG_SIM_COMPONENT_TUPLE
}  // namespace mugen::sim
