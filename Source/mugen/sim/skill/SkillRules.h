#pragma once
#include "mugen/sim/World.h"
#include "mugen/sim/skill/LoadoutBook.h"
#include "mugen/conf/GameDef.h"
#include "mugen/sim/input/InputTypes.h"
#include "mugen/sim/intent/IntentComponents.h"
#include "mugen/conf/tables/SkillTables.h"
#include <optional>
#include <vector>

namespace mugen::sim
{
namespace skill::rules
{
// 初始化 AI 技能的冷却、可用次数和距离容差。
void initSkillAiRuntime(World& world, Entity entity, SkillRuntime& rt, int32_t aiId, bool useRunRate);
// 普通技能组是来源叶子的属性，连段及爆气变体继承同一来源。
bool isBaseSkill(const SkillRuntime& skill);
// 受击施放权限来自来源叶子，不依赖技能条目所在位置。
bool canCastWhileHit(const SkillRuntime& skill);
// 角色配置的摇杆技能组是否包含指定技能；只读角色与 AI 配置。
bool isJoystickSkill(const World& world, Entity entity, int32_t configSkillId);
// 同条目、同链、同模式的首步骤配置标识；缺失时返回 -1，不替换为当前步骤。
int32_t linkFirstSkillId(const World& world, Entity entity, int32_t skillIndex);
// 接受当前跑动请求；成功时清除已缓存的下一技能，实际消耗仍由时间轴窗口完成。
bool acceptRun(World& world, Entity entity);
// 施放查询结果；按规则检查顺序报告首个失败原因。
enum class CastAvailability : uint8_t
{
    // 可准备施放。
    Ok,
    // 槽位或连段不存在。
    NoSkill,
    // 已处于爆气状态，不能再次爆气。
    CrazyActive,
    // 正在施放爆气，不能重复预约。
    CrazyCasting,
    // 来源条目在 PVP 禁用。
    PvpForbidden,
    // 来源条目未允许受击时施放。
    HitRestricted,
    // 当前状态不能挣脱。
    CannotBreak,
    // 无法控制角色。
    CannotControl,
    // 沉默禁止施放。
    Silenced,
    // 无剩余次数且正在冷却。
    Cooldown,
    // 技能槽被禁用。
    SlotDisabled,
    // MP 不足。
    InsufficientMp,
    // EP 不足。
    InsufficientEp,
    // 未满足 AI 技能的使用条件。
    SkillAiRejected,
};
// 玩家按键施法被拒绝的诊断（写入 World 调试渠道与 MG_LOG_D；不进快照/哈希）。
void logPlayerCastReject(World& world, Entity entity, InputKey key, const char* reason);
// 准备成功的施法请求，保留蓄力释放所需的发起键。
struct PreparedCast
{
    // 技能簿运行下标。
    int32_t skillIndex = kNoSkill;
    // 发起施法的键；AI 直发为 None。
    InputKey key = InputKey::None;
};
// 纯解析槽位的下一连段；不检查资源、不触发事件。
int32_t resolveCastSkill(const World& world, Entity entity, SkillEntryKey slot);
// 纯查询可施放性，不修改世界、不触发 Buff 或事件。
CastAvailability queryCastAvailability(const World& world, Entity entity, int32_t skillIndex, CastSource source);
// 有效条目触发准备 Buff 后重新查询。AI 直发在此处理检查间隔、概率和次数。
std::optional<PreparedCast> prepareCast(World& world, Entity entity, int32_t skillIndex, CastSource source,
                                       InputKey key = InputKey::None);
// 提交准备成功的请求：空闲则开始施放，否则写入下一招或切招。
bool commitCast(World& world, Entity entity, const PreparedCast& prepared);
// 当前施法条目键是否为指定槽。
bool isCastingEntry(World& world, Entity entity, SkillEntryKey slot);
// 目标是否正在施放闪避动作。
bool isDodging(World& world, Entity entity);
// sorder 优先级：任一方为 −1，或 next ≥ current。
bool isPriority(World& world, Entity entity, int32_t next, int32_t current);
// 至尊窗：当前技能普通窗已开且含控制 1，或下一招至尊窗已开且含控制 2。
bool isSuperPriority(World& world, Entity entity, int32_t next, int32_t current);
// 普通窗允许同槽或优先级足够的招式。额外窗同槽要求换招且下一招具有控制 2。
bool canCancel(World& world, Entity entity, int32_t next, int32_t current, bool extra);
// 一次按键请求的唯一入口：按下边沿先做指令识别再走键的本义，按住重复只走本义，松开边沿只处理 HoldRelease；
// 返回是否成功预约施法，按键与指令共用准备和提交入口。
bool resolveKeyPress(World& world, Entity entity, InputKey key, KeyEdge edge, CastSource source = CastSource::PlayerKey,
                     uint64_t historySerial = 0);
// 先写 Began 再尝试进入首片段。deferFirstClip 为真时跳过首次推进。
void beginCast(World& world, Entity entity, int32_t index, bool deferFirstClip = true);
// 结束当前施法：同步退出当前片段并移除片段 Buff，发出 CastEvent Ended；有缓存下一招则接续。
// deferNext 为 true 时（RoleFsm 在 Timeline 之前切招）新技首片段本帧不推进。
void endCast(World& world, Entity entity, bool deferNext = false);
// 强制打断退出片段并清空当前招和排队招，关联特效按回收策略入队。
void forceInterrupt(World& world, Entity entity);
}  // namespace skill::rules
}  // namespace mugen::sim
