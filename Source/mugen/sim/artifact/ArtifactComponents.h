#pragma once
#include "mugen/core/math/Fixed.h"
#include "mugen/core/reflect/Reflect.h"
#include <array>
#include <cstdint>

namespace mugen::sim
{
// 神器活动槽固定数量（槽位 1、2）。
inline constexpr size_t kArtifactSlotCount = 2;

// 单个神器活动槽的运行时状态；armamentId 为 0 表示空槽。
struct ArtifactSlotState
{
    // 武装配置标识；空槽为 0。
    int32_t armamentId = 0;
    // 职业槽位（1..4）。
    int32_t occupation = 0;
    // 1-based 星级。
    int32_t star = 0;
    // item_artifact_skill 元数据标识；不是 SkillDef，空槽为 0。
    int32_t skillId = 0;
    // 剩余冷却秒数；作者未写 skill_cd 时施放后保持 0。
    Fixed cdLeft;
    // 施法前剩余延迟秒数；作者未写 delay 时保持 0。
    Fixed delayLeft;
    // 是否被禁用；当前没有生产者，仅保留门控状态。
    bool disabled = false;
    // 已施放次数。
    int32_t uses = 0;
    MG_REFLECT(ArtifactSlotState, armamentId, occupation, star, skillId, cdLeft, delayLeft, disabled, uses)
};

// 玩家角色的神器活动槽；下标 0 对应槽位 1，下标 1 对应槽位 2。
struct ArtifactSlotsComponent
{
    // 固定两槽，空槽 armamentId 为 0。
    std::array<ArtifactSlotState, kArtifactSlotCount> slots{};
    MG_REFLECT(ArtifactSlotsComponent, slots)
};
}  // namespace mugen::sim
