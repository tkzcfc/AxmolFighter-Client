#pragma once

#include "mugen/core/reflect/Reflect.h"

#include <cstdint>
#include <string>

namespace mugen::conf::battle
{
// Boss 警告共享背景的唯一绑定键，不表示资源编号。
inline constexpr int32_t kBossWarningId = 1;

// 共享警告背景及其离线校验后的解锁时长；角色入场动画另行配置。
struct BossWarningDef
{
    // 单例行键，固定为 kBossWarningId。
    int32_t id = 0;
    // res_spine 资源编号。
    int32_t resourceId = 0;
    // 共享背景中控制解锁的动画名。
    std::string animation;
    // 原始动画时长换算的 30Hz 整数帧数。
    int32_t durationFrames = 0;

    MG_REFLECT(BossWarningDef, id, resourceId, animation, durationFrames)
};
}  // namespace mugen::conf::battle
