#pragma once

#include "mugen/core/reflect/Reflect.h"

#include <cstdint>

namespace mugen::conf
{
// input_rule 表映射的输入解释规则；表只有一行（id = 1）。
struct InputRuleConfig
{
    // 行 id，固定为 1。
    int32_t id = 0;
    // 普攻按住时自动连发的间隔帧数（按下当帧发第一次）。
    int32_t attackRepeatFrames = 0;
    // 指令相邻两步之间允许的最大间隔帧数。
    int32_t commandStepFrames = 0;

    MG_REFLECT(InputRuleConfig, id, attackRepeatFrames, commandStepFrames)
};
// input_rule 表唯一一行的 id。
inline constexpr int32_t kInputRuleId = 1;
}  // namespace mugen::conf
