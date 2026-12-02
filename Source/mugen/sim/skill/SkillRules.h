#pragma once
#include "mugen/sim/World.h"
#include "mugen/conf/GameDef.h"
#include "mugen/sim/input/InputTypes.h"
#include "mugen/sim/intent/IntentComponents.h"
#include "mugen/conf/tables/SkillTables.h"
#include <string>
#include <string_view>
#include <vector>

namespace mugen::sim
{
namespace skill::rules
{
// 按键 → 技能池槽位名（过渡映射）；不对应槽位的键（Skill、Awaken）返回空。
std::string keySlot(InputKey key);
// 装配换算出的一个技能簿槽位来源。
struct LoadoutSlotEntry
{
    // 技能池槽位名（过渡映射，第 6 阶段删除）。
    std::string slot;
    // 来源条目（skill_leaf id）。
    int32_t leafId = 0;
    // 链首技能 id。
    int32_t skillId = 0;
    // 来源条目占用的固定按键动作；装配栏与搓招来源为 None。
    conf::EnumBasicAction basicAction = conf::EnumBasicAction::None;
    // 来源装配栏位在 hotbar_slot 表中的下标；非装配栏来源为 −1。
    int32_t hotbarIndex = -1;
};
// 装配 → 技能簿槽位来源，顺序即技能簿插入顺序：职业链已学会的固定动作条目（学习顺序）、装配栏条目（栏位顺序）、
// 已学会但不在装配栏上的指令条目（学习顺序）。技能簿构建与资源预热共用这一入口。setup 必须已通过 loadout::validate。
std::vector<LoadoutSlotEntry> loadoutEntries(const PlayerSetup& setup);
// 按玩家装配构建技能簿（展开 next 链），并挂载 SkillBookComponent / SkillCastComponent / ActionTimelineComponent。
// 来源依次为：职业链已学会的固定动作条目、装配栏条目、不在装配栏上的已学指令条目；同时排好指令候选顺序。setup 必须已通过 loadout::validate。
void buildSkillBook(World& world, Entity entity, const PlayerSetup& setup);
// 按 SkillAi 配置初始化技能运行数据的 AI 闸门字段。
void initSkillAiRuntime(World& world, Entity entity, SkillRuntime& rt, int32_t aiId, bool useRunRate);
// 由输入槽位解析下一个可施放技能下标；次数用尽后跨到下一段，链结束返回 kNoSkill。
int32_t getFightSkill(World& world, Entity entity, std::string_view slot);
// 检查技能是否可施放（受击/挣脱、沉默、槽禁用、冷却、资源、曝气 E；autoCast 时再检 SkillAi）。
bool isAllowCast(World& world, Entity entity, int32_t index, bool autoCast = false);
// 解析槽位并预检下一招；失败返回 kNoSkill。
int32_t prepareSlotCast(World& world, Entity entity, std::string_view baseSlot, bool autoCast);
// 提交已预检的技能下标：空闲则开始施法，否则写入下一招/切招。key 为发起施法的键（AI 为 None），HoldRelease 依据它判断松开。
bool commitPreparedCast(World& world, Entity entity, int32_t next, InputKey key = InputKey::None);
// 当前施法槽位名是否为指定槽。
bool isCastingSlot(World& world, Entity entity, std::string_view slot);
// 目标是否正在放闪避（F 槽）。
bool isDodging(World& world, Entity entity);
// sorder 优先级：任一方为 −1，或 next ≥ current。
bool isPriority(World& world, Entity entity, int32_t next, int32_t current);
// 至尊窗：当前技能普通窗已开且含控制 1，或下一招至尊窗已开且含控制 2。
bool isSuperPriority(World& world, Entity entity, int32_t next, int32_t current);
// 取消判定：普通窗同槽或 isPriority；至尊窗走 isSuperPriority（同槽需控制 2）。
bool canCancel(World& world, Entity entity, int32_t next, int32_t current, bool extra);
// 一次按键请求的唯一入口：按下边沿先做指令识别再走键的本义，按住重复只走本义，松开边沿只处理 HoldRelease；
// 返回是否成功预约施法。PVP 禁用条目在这里（经 prepareSlotCast）拦截。
bool resolveKeyPress(World& world, Entity entity, InputKey key, KeyEdge edge, bool autoCast = false,
                     uint64_t historySerial = 0);
// 开始一次施法：写入 SkillCastComponent，同步进入首片段，发出 CastEvent Began。
// deferFirstClip 为 true 时，本帧时间轴不推进该片段（施法请求在时间轴之前）。
void beginCast(World& world, Entity entity, int32_t index, bool deferFirstClip = true);
// 结束当前施法：同步退出当前片段并移除片段 Buff，发出 CastEvent Ended；有缓存下一招则接续。
// deferNext 为 true 时（RoleFsm 在 Timeline 之前切招）新技首片段本帧不推进。
void endCast(World& world, Entity entity, bool deferNext = false);
// 强制中断：退出当前片段、清空施法，并立即销毁本技能 autoRelease=0 的特效。
void forceInterrupt(World& world, Entity entity);
}  // namespace skill::rules
}  // namespace mugen::sim
