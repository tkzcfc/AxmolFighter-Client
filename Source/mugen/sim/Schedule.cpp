#include "mugen/sim/Schedule.h"
#include "mugen/sim/Systems.h"

namespace mugen::sim
{
namespace
{
// 按表中顺序推进。五次出生同步决定新实体何时能参与时间轴、位移和动画，碰撞另行排除出生帧。
constexpr SystemEntry kScheduleRows[] = {
    {"ClockSystem", static_cast<uint8_t>(Phase::FrameBegin), runClock},
    {"ScheduledActionSystem", static_cast<uint8_t>(Phase::FrameBegin), runScheduledAction},
    {"InputSystem", static_cast<uint8_t>(Phase::Input), runInput},
    // 普通技能先扣冷却。神器在扣自身计时前处理按键，读到的仍是 PauseTick 更新前的暂停状态。
    {"CooldownSystem", static_cast<uint8_t>(Phase::Tick), runCooldown},
    {"ArtifactSystem", static_cast<uint8_t>(Phase::Tick), runArtifact},
    {"BuffTickSystem", static_cast<uint8_t>(Phase::Tick), runBuffTick},
    {"VitalsTickSystem", static_cast<uint8_t>(Phase::Tick), runVitalsTick},
    {"PauseTickSystem", static_cast<uint8_t>(Phase::Tick), runPauseTick},
    {"AiSystem", static_cast<uint8_t>(Phase::Intent), runAi},
    // 玩家意图此时已能看到本帧解冻，可交付暂停期间缓存的按键。
    {"PlayerIntentSystem", static_cast<uint8_t>(Phase::Intent), runPlayerIntent},
    {"SkillRequestSystem", static_cast<uint8_t>(Phase::Action), runSkillRequest},
    {"RoleFsmSystem", static_cast<uint8_t>(Phase::Action), runRoleFsm},
    {"TimelineSystem(roles)", static_cast<uint8_t>(Phase::Action), runTimelineRoles},
    // 角色片段产生的特效赶得上本帧特效时间轴。特效片段再派生的实体要等到下一帧。
    {"SpawnFlushSystem(RoleTimeline)", static_cast<uint8_t>(Phase::Action), runSpawnFlushRoleTimeline},
    {"TimelineSystem(effects)", static_cast<uint8_t>(Phase::Action), runTimelineEffects},
    {"SpawnFlushSystem(EffectTimeline)", static_cast<uint8_t>(Phase::Action), runSpawnFlushEffectTimeline},
    {"HitReactionSystem", static_cast<uint8_t>(Phase::Action), runHitReaction},
    {"LocomotionSystem", static_cast<uint8_t>(Phase::Action), runLocomotion},
    {"DisplacementSystem", static_cast<uint8_t>(Phase::Movement), runDisplacement},
    {"FollowSystem", static_cast<uint8_t>(Phase::Movement), runFollow},
    {"AnimationSystem", static_cast<uint8_t>(Phase::Animation), runAnimation},
    {"HitboxSystem", static_cast<uint8_t>(Phase::Animation), runHitbox},
    {"CollisionSystem", static_cast<uint8_t>(Phase::Collision), runCollision},
    {"CombatSystem", static_cast<uint8_t>(Phase::Combat), runCombat},
    {"ObstacleSystem", static_cast<uint8_t>(Phase::Combat), runObstacle},
    {"InteractSystem", static_cast<uint8_t>(Phase::Combat), runInteract},
    {"SpawnFlushSystem(Combat)", static_cast<uint8_t>(Phase::Combat), runSpawnFlushCombat},
    {"DeathSystem", static_cast<uint8_t>(Phase::Lifecycle), runDeath},
    {"TransformSystem", static_cast<uint8_t>(Phase::Lifecycle), runTransform},
    {"DespawnSystem", static_cast<uint8_t>(Phase::Lifecycle), runDespawn},
    {"SpawnFlushSystem(Lifecycle)", static_cast<uint8_t>(Phase::Lifecycle), runSpawnFlushLifecycle},
    {"RoomDirectorSystem", static_cast<uint8_t>(Phase::Room), runRoomDirector},
    {"SpawnFlushSystem(Room)", static_cast<uint8_t>(Phase::Room), runSpawnFlushRoom},
    {"PresentationSystem", static_cast<uint8_t>(Phase::Present), runPresentation},
    {"DebugSinkSystem", static_cast<uint8_t>(Phase::Present), runDebugSink},
    // 先处理上一帧的换房请求，再登记下一帧的请求。本帧表现已生成，新地图可能仍带有上一房间的事件。
    {"RoomTransferSystem", static_cast<uint8_t>(Phase::FrameEnd), runRoomTransfer},
    {"FlushSystem", static_cast<uint8_t>(Phase::FrameEnd), runFlush},
};
}  // namespace

const std::span<const SystemEntry> kSchedule{kScheduleRows};
}  // namespace mugen::sim
