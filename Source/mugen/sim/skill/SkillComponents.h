#pragma once
#include "mugen/core/math/Fixed.h"
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/ecs/Entity.h"
#include "mugen/conf/battle/BuffDef.h"
#include "mugen/sim/input/InputTypes.h"
#include "mugen/sim/skill/SkillEntryKey.h"
#include <vector>

namespace mugen::sim
{
// 无效的技能下标。
inline constexpr int32_t kNoSkill = -1;
// 单个技能步骤的运行数据（冷却、次数）。
struct SkillRuntime
{
    // 所属槽位下标。
    int32_t slot = 0;
    // 技能配置标识。
    int32_t configId = -1;
    // 来源叶子 id；怪物或测试直接构造的技能为 0，next 链继承同一来源。
    conf::SkillLeafId leafId = conf::SkillLeafId::None;
    // 槽位链内的步骤序号（1 起）。
    int32_t step = 1;
    // 槽位链内的总步骤数。
    int32_t stepCount = 1;
    // 同槽多链的链序号（1 起）。
    int32_t link = 1;
    // 同链多模式的模式号（1 起）。
    int32_t mode = 1;
    // 剩余冷却时间。
    Fixed cd;
    // 当前冷却周期最大时间。
    Fixed coldMaxTime;
    // 当前可用施放次数。
    int32_t releaseCount = 1;
    // 可累积的最大施放次数。
    int32_t releaseMax = 1;
    // 是否正在推进冷却计时。
    bool timing = false;
    // 是否已是不可续接的末段。
    bool finally = false;
    // SkillAi 配置 id；-1 表示未绑定。
    int32_t aiConfigId = -1;
    // SkillAi 加载冷却剩余毫秒。
    Fixed aiLoadCd;
    // SkillAi 检查冷却剩余毫秒。
    Fixed aiCheckCd;
    // SkillAi 剩余可用次数；-1 表示不限。
    int32_t aiUseCount = -1;
    // 单帧移动距离，用于距离条件的容差。
    Fixed aiMoveDistanceFrame;
    MG_REFLECT(SkillRuntime, slot, configId, leafId, step, stepCount, link, mode, cd, coldMaxTime, releaseCount,
               releaseMax, timing, finally, aiConfigId, aiLoadCd, aiCheckCd, aiUseCount, aiMoveDistanceFrame)
};
// 一条技能修正，按来源实例撤销。
struct SkillMod
{
    // 技能修正字段。
    conf::battle::SkillModField field = conf::battle::SkillModField::None;
    // 技能修正范围。
    conf::battle::SkillScope scope = conf::battle::SkillScope::None;
    // 逐条目范围的类型化目标；其它范围不读取。
    SkillEntryKey target;
    // 已求值的增量。
    Fixed value;
    // 来源实例序号。
    uint32_t source = 0;
    MG_REFLECT(SkillMod, field, scope, target, value, source)
};
// 一条指令候选：命中后按 slot 的条目键施放。
struct CommandCandidate
{
    // 来源叶子 id，同时是 battle::CommandDef 的键。
    conf::SkillLeafId leafId = conf::SkillLeafId::None;
    // 技能簿槽位下标。
    int32_t slot = 0;
    MG_REFLECT(CommandCandidate, leafId, slot)
};
// 角色持有的全部技能运行数据及预排指令候选。
struct SkillBookComponent
{
    // 技能簿条目键；装配、指令与怪物技能共用此索引表。
    std::vector<SkillEntryKey> entries;
    // 全部技能运行数据（按槽位 + 链内顺序）。
    std::vector<SkillRuntime> skills;
    // 技能级修正。
    std::vector<SkillMod> mods;
    // 装配栏位 → 技能簿槽位下标；下标即 hotbar_slot 表顺序，空栏位或条目无技能为 kNoSkill（−1）。
    std::vector<int32_t> hotbar;
    // 指令候选，建书时按 优先级降序 > 步数降序 > 技能 id 升序 排好；命中时取第一个可施放的。
    std::vector<CommandCandidate> commands;
    // 指令历史下界：序号小于它的输入历史已被某次指令命中消耗，不再参与匹配。
    uint64_t commandHistoryFloor = 0;
    // 查找指定条目键、步骤、链与模式的技能下标；不存在返回 kNoSkill。
    int32_t find(SkillEntryKey slot, int32_t step, int32_t link = 1, int32_t mode = 1) const;
    MG_REFLECT(SkillBookComponent, entries, skills, mods, hotbar, commands, commandHistoryFloor)
};
// 当前施法状态（当前技能、缓存下一招、打断窗口）。
struct SkillCastComponent
{
    // 当前施法技能下标，kNoSkill 表示未施法。
    int32_t skill = kNoSkill;
    // 缓存的下一次施放技能下标。
    int32_t nextSkill = kNoSkill;
    // 技能结束后是否接续跑动。
    bool nextRun = false;
    // 是否允许普通优先级打断。
    bool allowInterrupt = true;
    // 是否允许额外优先级打断。
    bool allowExtraInterrupt = false;
    // 取消窗口已接受切招：下一帧 FSM 在 Attack 内结束旧施法并开始新施法。
    bool switched = false;
    // 是否被强制打断。
    bool interrupted = false;
    // 是否处于曝气。
    bool crazy = false;
    // 发起当前施法的键；None 表示非按键发起或已经松开切到松开段。HoldRelease 条目在该键松开时切到 releaseSequences。
    InputKey castKey = InputKey::None;
    // 发起缓存下一招（nextSkill）的键，开始该施法时转入 castKey。
    InputKey nextCastKey = InputKey::None;
    // 缓存下一招尚未开始时已经松开；开始后立即进入松开段。
    bool nextKeyReleased = false;
    MG_REFLECT(SkillCastComponent, skill, nextSkill, nextRun, allowInterrupt, allowExtraInterrupt, switched,
               interrupted, crazy, castKey, nextCastKey, nextKeyReleased)
};
// 角色 / 特效的动作时间轴（片段列表与逐片段运行状态）。
struct ActionTimelineComponent
{
    // 当前技能或特效的片段 id 列表。
    std::vector<int32_t> clips;
    // 当前片段下标。
    int32_t index = 0;
    // 当前片段已运行毫秒。
    Fixed clipMs;
    // 当前片段的循环次数要求（-1 无限）。
    Fixed loops = Fixed::fromInt(1);
    // 当前片段的尾延时（毫秒）。
    int32_t tailMs = 0;
    // 当前片段动画是否已完成。
    bool animationEnd = false;
    // 时间轴是否已全部完成。
    bool finished = false;
    // 下一 cue 游标（cue 按帧升序）。
    int32_t nextCue = 0;
    // 当前片段已生成的特效（autoRelease=0 时退出清理）。
    std::vector<Entity> spawnedEffects;
    // 当前片段 id（供摘要 action 行使用）。
    int32_t clipId = 0;
    // 刚进入的片段要求下一次时间轴遍历不推进。
    bool deferAdvance = false;
    // 本片段是否已触发变身 cue。
    bool transformFired = false;
    // 本片段是否已触发召唤 cue。
    bool summoned = false;
    // 定身正在生效（复位前不再重复施加）。
    bool timeStopOn = false;
    // 定身可再次触发的世界时间（毫秒）。
    Fixed timeStopResetAtMs;
    MG_REFLECT(ActionTimelineComponent, clips, index, clipMs, loops, tailMs, animationEnd, finished, nextCue,
               spawnedEffects, clipId, deferAdvance, transformFired, summoned, timeStopOn, timeStopResetAtMs)
};
}  // namespace mugen::sim
