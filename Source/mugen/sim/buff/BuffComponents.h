#pragma once
#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/Fixed.h"
#include "mugen/core/reflect/Reflect.h"
#include <cstdint>
#include <vector>

namespace mugen::sim
{
// 一次准入或触发携带的上下文。施加者为空时视为接收者自身。
struct BuffContext
{
    // 施加者。
    Entity applicator;
    // 事件目标。
    Entity target;
    // 事件技能。
    int32_t skillId = -1;
    // 绑定技能；准入后不随事件覆盖。
    int32_t boundSkill = -1;
    // 命中特效配置。
    int32_t effectId = 0;
    // 本次伤害。
    Fixed damage;
    // 本次扣费的 MP。
    Fixed tpSpent;
    // 是否暴击。
    bool critical = false;
    // 事件目标是否已死。
    bool targetDead = false;
    // 新实例准入时的前台技能；0 表示没有。
    int32_t frontSkillId = 0;
    // 本次神器事件的 item_artifact_skill 元数据标识；0 表示事件不来自神器施放。
    int32_t artifactId = 0;
    // 本次神器事件的 1-based 槽位；0 表示事件不来自神器施放。
    int32_t artifactIndex = 0;
};

// 添加冷却。
struct BuffCd
{
    // Buff 配置标识。
    int32_t id = 0;
    // 剩余秒数。
    Fixed left;
    MG_REFLECT(BuffCd, id, left)
};

// 按来源登记的准入免疫。
struct BuffImmune
{
    // ImmuneSel 数值。
    int32_t sel = 0;
    // 规则 id 或 buffType；All 时为 0。
    int32_t key = 0;
    // 来源实例序号。
    uint32_t source = 0;
    MG_REFLECT(BuffImmune, sel, key, source)
};

// 一个 Buff 实例。常驻 op 不拷贝，失活时按序号撤销。
struct BuffInstance
{
    // 实例序号。
    uint32_t serial = 0;
    // 当前配置标识。
    int32_t id = 0;
    // 首次准入的配置标识。
    int32_t initialId = 0;
    // 层数。
    int32_t stacks = 1;
    // 已执行次数。
    int32_t times = 0;
    // 配置次数上限。
    int32_t maxTimes = 0;
    // 当前周期已走秒数。
    Fixed interval;
    // 配置周期秒数。
    Fixed maxInterval;
    // 内部冷却已走秒数。
    Fixed innerElapsed;
    // 内部冷却秒数。
    Fixed innerCd;
    // 已激活（等待事件的实例为假）。
    bool active = false;
    // 常驻 op 或成功进入曝气后取得残影所有权的门闩；由配置的释放钩子撤销。
    bool latched = false;
    // 逻辑已移除，等待从列表擦掉。
    bool removing = false;
    // 施加者。
    Entity applicator;
    // 最近一次事件的目标。
    Entity eventTarget;
    // 绑定技能。
    int32_t boundSkill = -1;
    // 最近一次事件技能。
    int32_t skillId = -1;
    // 最近一次命中特效。
    int32_t effectId = 0;
    // 最近一次伤害。
    Fixed damage;
    // 最近一次扣费 MP。
    Fixed tpSpent;
    // 最近一次是否暴击。
    bool critical = false;
    // 最近一次目标是否已死。
    bool targetDead = false;
    // Choice 选中的分支；−1 表示还没选。
    int32_t choice = -1;
    // 顺序挑选游标。
    int32_t cursor = 0;
    // 按 watch op 下标存 Watch 上次结果或 StateTimer 已触发的持久清理标记。
    uint32_t watchBits = 0;
    // 对应状态 Start 启用计时；End 或达到阈值停表，独立于子效果清理所有权。
    bool getUpValid = false;
    bool repelValid = false;
    bool flyValid = false;
    // 三类受击状态尚未完成的累计秒数；无关状态 Start 或达到阈值时清零。
    Fixed getUpSec;
    Fixed repelSec;
    Fixed flySec;
    // 准入时捕获的前台技能，供后续谓词读取；不是再次准入用。
    int32_t frontSkillId = 0;
    // 最近一次神器事件的 item_artifact_skill 元数据标识；0 表示没有。
    int32_t artifactId = 0;
    // 最近一次神器事件的 1-based 槽位；0 表示没有。
    int32_t artifactIndex = 0;
    // 绑定的召唤实体；只绑定一次并校验世代。
    Entity boundSummon;
    // 召唤结束反转是否已触发。
    bool summonByeFired = false;
    MG_REFLECT(BuffInstance,
               serial,
               id,
               initialId,
               stacks,
               times,
               maxTimes,
               interval,
               maxInterval,
               innerElapsed,
               innerCd,
               active,
               latched,
               removing,
               applicator,
               eventTarget,
               boundSkill,
               skillId,
               effectId,
               damage,
               tpSpent,
               critical,
               targetDead,
               choice,
               cursor,
               watchBits,
               getUpValid,
               repelValid,
               flyValid,
               getUpSec,
               repelSec,
               flySec,
               frontSkillId,
               boundSummon,
               summonByeFired,
               artifactId,
               artifactIndex)
};

// 回调归属的值引用；空引用的持有者与实例序号均为零。
struct BuffCallbackRef
{
    // 持有实例的实体，保留世代以区分槽位复用。
    Entity holder;
    // 持有者上的实例序号；零表示未安装。
    uint32_t serial = 0;
    MG_REFLECT(BuffCallbackRef, holder, serial)
};

// 角色持有的 Buff 列表。
struct BuffListComponent
{
    // 全部实例。
    std::vector<BuffInstance> instances;
    // 下一个实例序号。
    uint32_t nextSerial = 1;
    // 添加冷却。
    std::vector<BuffCd> cooldowns;
    // 免疫登记。
    std::vector<BuffImmune> immunity;
    // 召唤死亡钩子的归属槽；当前仅保留反射表示。
    BuffCallbackRef summonDeathHook{};
    // 本地傀儡反响的实例槽；零为空，当前仅保留反射表示。
    uint32_t dummyRattleSerial = 0;
    MG_REFLECT(BuffListComponent, instances, nextSerial, cooldowns, immunity, summonDeathHook, dummyRattleSerial)
};

// 一条特殊能力实例。
struct AbilityInstance
{
    // 实例序号。
    uint32_t serial = 0;
    // 配置标识。
    int32_t id = 0;
    // 剩余冷却秒数。
    Fixed cdLeft;
    // 周期已走秒数。
    Fixed elapsed;
    // 结束倒计时；负值表示不结束。
    Fixed endLeft;
    // 施加者。
    Entity applicator;
    // 能力活动状态的惰性表示，独立于冷却与可见资源。
    bool active = false;
    // 绑定技能的惰性表示；负值表示没有绑定。
    int32_t boundSkill = -1;
    // 保留目标的世代身份；生命周期尚未接入。
    Entity target{};
    // 独立于冷却的 Spine 已走秒数，当前不推进。
    Fixed spineElapsed{};
    // 唯一的根特效归属历史，保留已失效的世代句柄；当前不登记或清理。
    std::vector<Entity> rootEffects{};
    MG_REFLECT(AbilityInstance, serial, id, cdLeft, elapsed, endLeft, applicator,
               active, boundSkill, target, spineElapsed, rootEffects)
};

// 角色持有的特殊能力。
struct AbilityListComponent
{
    // 全部实例。
    std::vector<AbilityInstance> instances;
    // 下一个序号。
    uint32_t nextSerial = 1;
    // 持有者同步命中结束作用域的暴击位；不是最近事件记忆，当前无生产者。
    bool hitCritical = false;
    MG_REFLECT(AbilityListComponent, instances, nextSerial, hitCritical)
};

// 嘲讽权重。
struct TauntEntry
{
    // 施加者。
    Entity applicator;
    // 权重。
    Fixed weight;
    // 来源实例序号。
    uint32_t source = 0;
    MG_REFLECT(TauntEntry, applicator, weight, source)
};

// 接收者身上的嘲讽表。
struct TauntTableComponent
{
    // 按首次出现顺序。
    std::vector<TauntEntry> entries;
    MG_REFLECT(TauntTableComponent, entries)
};

// 连击与评价状态，供 ComboTable、Buff 条件与战斗结算读取。
struct ComboMeterComponent
{
    // 当前评价等级（0 表示无评价，1..N 对应评价阶段）。
    int32_t grade = 0;
    // 当前连击数。
    int32_t count = 0;
    // 本局最高连击数。
    int32_t maxCount = 0;
    // 本局最高评价等级。
    int32_t maxGrade = 0;
    // 当前评价经验。
    Fixed exp;
    // 当前连击超时计时（毫秒）。
    Fixed timerMs;
    // 当前连击段内已结算过击杀经验的目标实体。
    std::vector<Entity> killedTargets;
    MG_REFLECT(ComboMeterComponent, grade, count, maxCount, maxGrade, exp, timerMs, killedTargets)
};

// 通用怒气资源；不包含伙伴变身或怒气冻结状态。
struct AngerComponent
{
    // 当前怒气值。
    Fixed value;
    MG_REFLECT(AngerComponent, value)
};

}  // namespace mugen::sim
