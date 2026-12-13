#include "mugen/sim/skill/timeline/ClipPlaybackQuery.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/WorldSetup.h"

namespace mugen::sim::timeline::rules::detail
{
namespace
{
// 角色片段的公共字段副本。
ClipCommon common(const conf::battle::ClipDef& row)
{
    ClipCommon out;
    out.motion          = row.motion;
    out.rate            = row.rate;
    out.loops           = row.loops;
    out.tailDelayMs     = row.tailDelayMs;
    out.displacementId  = row.displacementId;
    out.clipBuffs       = row.clipBuffs;
    out.cues            = row.cues;
    out.floorPolicy     = row.displacementPolicy.floor;
    out.wallPolicy      = row.displacementPolicy.wall;
    out.endOnBrake      = row.displacementPolicy.endOnBrake != 0;
    out.control         = row.control.mode;
    out.controlVelocity = row.control.velocity;
    return out;
}
// 特效片段没有片段 Buff，保留副本的空列表。
ClipCommon common(const conf::battle::EffectClipDef& row)
{
    ClipCommon out;
    out.motion          = row.motion;
    out.rate            = row.rate;
    out.loops           = row.loops;
    out.tailDelayMs     = row.tailDelayMs;
    out.displacementId  = row.displacementId;
    out.cues            = row.cues;
    out.floorPolicy     = row.displacementPolicy.floor;
    out.wallPolicy      = row.displacementPolicy.wall;
    out.endOnBrake      = row.displacementPolicy.endOnBrake != 0;
    out.control         = row.control.mode;
    out.controlVelocity = row.control.velocity;
    return out;
}
}  // namespace

// 动作编号转为十进制名称，已配置的名称原样使用。
std::string clipMotionName(const std::variant<int32_t, std::string>& motion)
{
    if (const auto* name = std::get_if<std::string>(&motion))
        return *name;
    return std::to_string(std::get<int32_t>(motion));
}

// 按动作播放倍率换算每个提示帧的毫秒数。
Fixed clipInterval(Fixed rate)
{
    return "1000"_fx * kLogicDtSec / rate;
}

// 角色和特效按各自的片段表取副本，查找失败时不覆盖输出。
bool loadClip(int32_t clipId, bool effect, ClipCommon& out)
{
    if (effect)
    {
        const auto* row = conf::Config::instance().find<conf::battle::EffectClipDef>(clipId);
        if (!row)
            return false;
        out = common(*row);
        return true;
    }
    const auto* row = conf::Config::instance().find<conf::battle::ClipDef>(clipId);
    if (!row)
        return false;
    out = common(*row);
    return true;
}
}  // namespace mugen::sim::timeline::rules::detail
