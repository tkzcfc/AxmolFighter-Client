#pragma once

#include "mugen/core/ecs/Entity.h"
#include "mugen/core/reflect/Reflect.h"

#include <cstdint>
#include <string>

namespace mugen::sim
{
class World;

// Boss 警告仅控制角色自主更新，不复用世界暂停状态。
enum class BossWarningPhase : uint8_t
{
    Inactive,      // 没有阻塞中的警告，已发生的入口事实仍可保留。
    BossBlocking,  // 按权威帧期限阻塞角色更新。
};

// 单次房间 Boss 警告事实；到期后保留绑定供独立的表现尾段重建。
struct BossWarningState
{
    // 当前阻塞阶段。
    BossWarningPhase phase = BossWarningPhase::Inactive;
    // ReadySpine 进入的逻辑帧，与房间标识组成发生身份。
    uint64_t startFrame = 0;
    // 阻塞持续逻辑帧数；0 表示尚未发生。
    uint64_t durationFrames = 0;
    // 警告背景资源配置标识。
    int32_t resourceId = 0;
    // 警告背景的解锁动画名。
    std::string animation;
    // 本房间配置的 Boss Spine 资源标识。
    int32_t bossSpineId = 0;
    MG_REFLECT(BossWarningState, phase, startFrame, durationFrames, resourceId, animation, bossSpineId)
};

namespace room::rules
{
// 入口当帧不阻塞，随后 durationFrames 帧按未缩放帧号判定。
bool bossWarningBlocking(const World& world);
// 当前房间是否处于本地 PvE 剧情执行状态。
bool storyDoing(const World& world);
// 只有角色种类实体受当前 Boss 警告阻塞，包含警告期间新生的角色。
bool roleUpdatesBlocked(const World& world, Entity entity);
}  // namespace room::rules
}  // namespace mugen::sim
