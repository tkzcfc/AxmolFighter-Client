#pragma once

#include "mugen/conf/battle/ClipDef.h"

namespace mugen::sim::timeline::rules::detail
{
// 片段公共字段的独立副本（角色 ClipDef 与特效 EffectClipDef 共用）。
struct ClipCommon
{
    // 动作名或动作索引。
    std::variant<int32_t, std::string> motion;
    // 播放倍率。
    Fixed rate;
    // 循环次数，-1 表示无限。
    Fixed loops;
    // 尾延时（毫秒）。
    int32_t tailDelayMs = 0;
    // 位移配置编号，-1 表示进入片段时重置位移。
    int32_t displacementId = -1;
    // 进入时准入、退出时移除的片段 Buff。
    std::vector<int32_t> clipBuffs;
    // 按帧升序排列的片段提示。
    std::vector<conf::battle::ClipCue> cues;
    // 落地结束片段策略。
    conf::battle::ClipFloorPolicy floorPolicy = conf::battle::ClipFloorPolicy::Default;
    // 撞墙结束片段策略。
    conf::battle::ClipWallPolicy wallPolicy = conf::battle::ClipWallPolicy::Default;
    // 刹停时是否结束片段。
    bool endOnBrake = false;
    // 片段控制：FreeMove / SteerAtEnter / TurnOnly / MoveNoTurn。
    conf::battle::ClipControlMode control = conf::battle::ClipControlMode::None;
    // FreeMove / MoveNoTurn 的控制速度。
    Fixed controlVelocity;
};

// 片段动作名（角色/特效共用）。
std::string clipMotionName(const std::variant<int32_t, std::string>& motion);
// 按播放倍率换算的片段帧间隔（毫秒）。
Fixed clipInterval(Fixed rate);
// 按显式种类复制片段。配置缺失返回 false，保留输出原值。
bool loadClip(int32_t clipId, bool effect, ClipCommon& out);
}  // namespace mugen::sim::timeline::rules::detail
