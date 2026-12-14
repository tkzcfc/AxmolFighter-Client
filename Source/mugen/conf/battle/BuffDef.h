#pragma once

#include "mugen/conf/GameDef.h"
#include "mugen/core/reflect/Reflect.h"
#include "mugen/conf/SkillEntryKey.h"

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace mugen::conf::battle
{
// 降级结果。空作用与未实现仍保留行，供报告列出。
enum class LowerStatus : int32_t
{
    Lowered = 0,     // 已降为可执行 op
    Noop = 1,        // 整行属于神器、晶体或可控特效，保留 op 但标为空作用
    Unsupported = 2, // 死规则或非法 ruleId，没有有效 op
};

// 单条 op 的生效范围。空作用仍保留原 kind，供解释器跳过。
enum class OpEffect : int32_t
{
    Active = 0,
    NoopArtifact = 1,      // 神器系统不在首批
    NoopCrystal = 2,       // 晶体消耗不在首批
    NoopControllable = 3,  // 可控特效不在首批
};

// 常驻 op 的激活 / 撤销钩子位。掩码可按位或。
enum class BuffHook : int32_t
{
    Enter = 1,  // E
    Exit = 2,   // X
    Tick = 4,   // T
    Begin = 8,  // B
    End = 16,   // N
};

// 触发点。与 BFEvent 的 1–28、50–51 同值；60 起为特殊能力专用。
enum class TriggerPoint : int32_t
{
    None = 0,
    BeforePrepareSkill = 1,
    BeforeCastSkill = 2,
    BeforeHit = 3,
    AfterHit = 4,
    BeforeToBeHit = 5,
    AfterToBeHit = 6,
    AfterCastSkill = 7,
    AfterPrepareSkill = 8,  // 已废弃，仍保留并告警
    BeforeNextSkill = 9,
    AfterNextSkill = 10,
    BeforeCrazy = 11,
    AfterCrazy = 12,
    EvadeSuccess = 13,
    BeforeDeath = 14,
    EpZero = 15,
    UseTp = 16,
    ShieldClean = 17,
    AttackMiss = 18,
    SkillColdStart = 19,
    SkillColdEnd = 20,
    HpChange = 21,
    UseEp = 22,
    BeforeArtifactSkill = 23,
    AfterArtifactSkill = 24,
    AddBuff = 25,
    RemoveBuff = 26,
    BeforeRoleSkillAction = 27,
    AfterRoleSkillAction = 28,
    BehaviorStateStart = 50,
    BehaviorStateEnd = 51,
    AbilityTime = 60,
    InitAbility = 61,
    GetUp = 62,
    HitRepel = 63,
    HitFly = 64,
    ArtifactButton = 65,
};

// 属性槽。基础属性 0–15 与运行时基础槽一致；100 起为扩展属性；200 起为倍率。
enum class BuffStat : int32_t
{
    None = -1,
    SourceForce = 0,
    Agility = 1,
    Habitus = 2,
    Spirit = 3,
    Hp = 4,
    Atk = 5,
    Def = 6,
    Matk = 7,
    Mdef = 8,
    Crit = 9,
    CritResist = 10,
    CritDamage = 11,
    CritDamageResist = 12,
    Dodge = 13,
    Hit = 14,
    BaseDamage = 15,
    AddHurt = 100,
    AvoidHurt = 101,
    AddCrit = 102,
    AvoidCrit = 103,
    AddMaxHp = 106,
    DragonDrop = 108,  // 额外药品掉落概率。
    AddDodge = 109,
    AddHit = 111,
    AddCritHurt = 112,
    AddCritHurtDef = 113,
    AddArtifactHit = 114,
    AddFloorTime = 115,
    MoveScaleX = 200,
    MoveScaleZ = 201,
    ActionScale = 202,
    MpRecoveryScale = 203,
    EpRecoveryScale = 204,
    MpCostScale = 205,
    EpCostScale = 206,
    CpCostScale = 207,
    HealingScale = 208,
    ComboExpScale = 209,
    ArtifactCdRate = 210,
    HpLock = 300,  // 生命值不可低于的下限。
};

// Buff 可查询或修改的状态标记。
enum class BuffFlag : int32_t
{
    None = 0,
    Durance = 1,
    Palsy = 2,
    Stun = 3,
    Silence = 4,
    SuperArmor = 5,
    Invincible = 6,
    Stealth = 7,
    Frozen = 8,
    NoHeal = 9,
    NoCrystalCost = 10,
    Crazy = 11,
    NotCrazy = 12,
    NotSuperArmor = 13,
};

// 资源种类。
enum class ResourceId : int32_t
{
    None = 0,
    Hp = 1,
    Mp = 2,
    Ep = 3,
    Anger = 4,
    Crystal = 5,
};

// 取值表达式种类。
enum class ValueKind : int32_t
{
    None = 0,
    Const = 1,
    PerStack = 2,
    MaxRatio = 3,
    HpAmount = 4,
    BaseMaxHp = 5,
    Lost = 6,
    Cur = 7,
    SpeedBonus = 8,
    TypeCount = 9,
    CoolingSlots = 10,
    CoolingSlotTable = 11,
    ComboTable = 12,
    LastDamage = 13,
    Reg = 14,
    CurMul = 15,      // 当前值 × p（规则 2010 激活治疗）
    HpMaxAdjust = 16, // hp/(1+p) − hp（规则 2010 的 Exit）
    RegOfMax = 17,    // 上限 × r0 × p（规则 401 的 MP）
    MaxTimes = 18,    // 上限 × TypeCount（规则 1101）
};

// 谓词种类。13 种，覆盖源条件编号。
enum class PredKind : int32_t
{
    None = 0,
    HasRule = 1,
    HasBuff = 2,
    HasBuffType = 3,
    HasFlag = 4,
    Motion = 5,
    Ratio = 6,
    Delta = 7,
    RoleType = 8,
    Skill = 9,
    Artifact = 10,
    Event = 11,
    Timer = 12,
    Misc = 13,
};

// 谓词主体。
enum class Subject : int32_t
{
    Self = 0,
    EventTarget = 1,
    Applicator = 2,
};

// 运动谓词子类。
enum class MotionCheck : int32_t
{
    None = 0,
    SpeedUp = 1,
    SpeedDown = 2,
    Air = 3,
    NotAir = 4,
};

// 资源比例的资源。
enum class RatioRes : int32_t
{
    None = 0,
    Hp = 1,
    Mp = 2,
    Ep = 3,
};

// 增减谓词子类。
enum class DeltaCheck : int32_t
{
    None = 0,
    LostHp = 1,
    RecoveredHp = 2,
    LostEp = 3,
    RecoveredEp = 4,
    HpChangePercent = 5,
};

// 角色谓词子类。
enum class RoleCheck : int32_t
{
    None = 0,
    IsBoss = 1,   // 目标是首领。
    NotBoss = 2,  // 目标是普通或精英怪物；英雄、召唤物、机关、矿石、水晶等都不算。
    TypeEq = 3,   // 目标角色类型等于 Predicate::id。
    Sign = 4,     // 目标带有 Predicate::roleTags 中任一标记。
};

// 技能谓词子类。
enum class SkillCheck : int32_t
{
    None = 0,
    CommandAngle = 1,
    OpeningStep = 2,
    ChainFirst = 3,
    ChainLast = 4,
    ChainNotLast = 5,
    SameSlotNext = 6,
    DifferentSlot = 7,
    SlotList = 8,
    SkillId = 10,
    ActionId = 11,
    OnCooldown = 12,
};

// 神器谓词子类。首批空作用。
enum class ArtifactCheck : int32_t
{
    None = 0,
    Id = 1,
    Index = 2,
};

// 事件谓词子类。
enum class EventCheck : int32_t
{
    None = 0,
    TargetDead = 1,
    Crit = 2,
    DarkHit = 3,
    LightHit = 4,
    UseTp = 5,
    AbilityCrit = 6,
};

// 计时谓词子类。
enum class TimerCheck : int32_t
{
    None = 0,
    Moved = 1,
    Standing = 2,
    Moving = 3,  // 移动时长 > 0，分离类 Dot 的前置谓词
};

// 其余谓词子类。
enum class MiscCheck : int32_t
{
    None = 0,
    MpEnough = 1,
    CrystalEnough = 2,
    ComboEval = 3,
    Never = 5,
};

// 技能修正字段。
enum class SkillModField : int32_t
{
    None = 0,
    CdScale = 1,
    MpCostScale = 2,
    EpPlus = 3,
    DisableSlot = 4,
    DisableArtifact = 5,
};

// 技能修正的作用范围。降级时按是否绑定展开。
enum class SkillScope : int32_t
{
    None = 0,
    All = 1,
    Bound = 2,
    Demand = 3,
    Slots = 4,
    Global = 5,
    ArtifactSlots = 7,
};

// 免疫选择器。
enum class ImmuneSel : int32_t
{
    None = 0,
    Rules = 1,
    BuffTypes = 2,
    All = 3,
};

// 施加目标。
enum class ApplyTo : int32_t
{
    None = 0,
    Self = 1,
    Applicator = 2,
    EventTarget = 3,
    Area = 4,
    ByChildTarget = 5,  // 未写 to 时按子 Buff 自己的 target 分派
};

// 候选选择方式。
enum class PickMode : int32_t
{
    All = 0,
    Weighted = 1,
    RandomOne = 2,
    Sequential = 3,
};

// 移除键种类。
enum class RemoveBy : int32_t
{
    None = 0,
    Id = 1,
    Rule = 2,
    Type = 3,
};

// 移除层数。
enum class StackSel : int32_t
{
    All = 0,
    Listed = 1,  // 与 id 并列的层数表
    Expr = 2,    // 层数由 value 求值
};

// 冷却目标。
enum class CdTarget : int32_t
{
    None = 0,
    Slots = 1,
    All = 2,
    Bound = 3,
    Demand = 4,
    ArtifactSlots = 5,
    BaseSkills = 6,  // 目标技能的来源叶子属于普通技能组，与装配位置无关。
};

// 冷却操作模式。
enum class CdMode : int32_t
{
    None = 0,
    Reset = 1,
    SetRatio = 2,
    Add = 3,
    Reduce = 4,
    PerSlot = 5,
    AddBaseRatio = 6,  // 剩余冷却增加原始技能冷却（PVP 使用 PVP 冷却）乘以配置比例。
};

// 监视器动作方式。
enum class WatchMode : int32_t
{
    None = 0,
    Latched = 1,
    Edge = 2,
};

// 受击状态计时种类。
enum class StateKind : int32_t
{
    None = 0,
    GetUp = 1,
    HitRepel = 2,
    HitFly = 3,
};

// 表现开关。
enum class VisualKind : int32_t
{
    None = 0,
    SuperArmorOutline = 1,
    StealthView = 2,
    InkScreen = 3,
    WhiteFrame = 4,
};

// 计数键种类。
enum class CountBy : int32_t
{
    None = 0,
    Type = 1,
    Id = 2,
    Rule = 3,
};

// 层数比较。
enum class StackCmp : int32_t
{
    None = 0,
    AtLeast = 1,
    Equal = 2,
    NotEqual = 3,
    Below = 4,
};

// 受击保护流程中 Buff 承担的角色。每个非 None 角色恰好由一行 Buff 承担（转换器校验）。
enum class HitProtectRole : int32_t
{
    None = 0,       // 普通 Buff，不参与受击保护流程
    AirJuggle = 1,  // 浮空值耗尽时挂的浮空保护标记；持有期间不再重复挂浮空或 PVP 保护
    PvpHit = 2,     // PVP 连击跌破血量阈值时挂的保护标记；与浮空保护标记互斥
    GetUp = 3,      // 英雄起身时挂的起身保护标记
    Frame = 4,      // 紧随保护标记挂上的白框无敌
    Revive = 5,     // 复活后挂的无敌
    Wake = 6,       // 英雄醒来后挂的无敌
};

// op 种类。常驻、瞬时与监视器合用一个标签。
enum class BuffOpKind : int32_t
{
    None = 0,
    Stat = 1,
    Flag = 2,
    SkillMod = 3,
    Immune = 4,
    HpLock = 5,
    Shield = 6,
    Taunt = 7,
    Kids = 8,
    Visual = 9,
    Dot = 10,
    Resource = 11,
    Apply = 12,
    Remove = 13,
    Cooldown = 14,
    Extend = 15,
    Ability = 16,
    SpawnEffect = 17,
    EnterCrazy = 18,
    Interrupt = 19,
    SetCost = 20,
    Sound = 21,
    ExitSelf = 22,
    Watch = 23,
    StateTimer = 24,
    Count = 25,
    Choice = 26,
    SummonLink = 27,
    OnSummonDeath = 28,
};

// 取值表达式。未用字段保持默认。
struct ValueExpr
{
    // 表达式种类。
    ValueKind kind = ValueKind::None;
    // MaxRatio / Lost / Cur / CurMul / RegOfMax / MaxTimes / HpAmount 的资源。
    ResourceId res = ResourceId::None;
    // TypeCount 的池：1 自身，2 事件目标（源表 p1）。
    int32_t pool = 0;
    // 主系数 p，或 SpeedBonus 的 a。
    Fixed a;
    // 次系数：下限 floor、上限 cap，或 SpeedBonus 的 b。
    Fixed b;
    // SpeedBonus 的上限 cap。
    Fixed c;
    // ComboTable 查表后再加的偏置（规则 5110 为 −1）。
    Fixed bias;
    // TypeCount / MaxTimes 的 buffType 列表。
    std::vector<int32_t> types;
    // CoolingSlotTable / ComboTable 的表。
    std::vector<Fixed> table;

    MG_REFLECT(ValueExpr, kind, res, pool, a, b, c, bias, types, table)
};

// 触发条件谓词。
struct Predicate
{
    // 谓词种类。
    PredKind kind = PredKind::None;
    // 求值主体。
    Subject subject = Subject::Self;
    // 子类（MotionCheck / DeltaCheck / RoleCheck / SkillCheck / ArtifactCheck / EventCheck / TimerCheck / MiscCheck）。
    int32_t subKind = 0;
    // 规则 id、Buff id 或标记。
    int32_t id = 0;
    // 最少层数；−1 表示只要求存在。
    int32_t minStacks = 0;
    // HasRule 要求 ids 全部存在。
    bool allOf = false;
    // 是否比较下界。
    bool hasMin = false;
    // 是否比较上界。
    bool hasMax = false;
    // 下界是否闭区间。
    bool minInclusive = true;
    // 上界是否闭区间。
    bool maxInclusive = true;
    // 下界或阈值。
    Fixed min;
    // 上界。
    Fixed max;
    // 多 id：规则、类型、槽位、技能、标记。
    std::vector<int32_t> ids;
    // SlotList 在转换期解析完成的条目目标。
    std::vector<sim::SkillEntryKey> targets;
    // RoleCheck::Sign 要求目标至少带有其中一个标记。
    RoleTag roleTags = kNoRoleTag;
    // 空作用标记（神器谓词、晶体谓词）。
    OpEffect effect = OpEffect::Active;
    // 源条件编号，0 表示不是源表条件。
    int32_t sourceId = 0;

    MG_REFLECT(Predicate,
               kind,
               subject,
               subKind,
               id,
               minStacks,
               allOf,
               hasMin,
               hasMax,
               minInclusive,
               maxInclusive,
               min,
               max,
               ids,
               targets,
               roleTags,
               effect,
               sourceId)
};

// 一条 op。按 kind 读取字段，其余保持默认。
// Choice 的分支放在 BuffDef::choicePool，不嵌套本结构。
struct BuffOp
{
    // op 种类。
    BuffOpKind kind = BuffOpKind::None;
    // 生效范围。
    OpEffect effect = OpEffect::Active;
    // 前置谓词；种类为 None 表示没有。
    Predicate when;
    // 主取值。
    ValueExpr value;
    // Stat 的属性。
    BuffStat stat = BuffStat::None;
    // Flag 的标记。
    BuffFlag flag = BuffFlag::None;
    // Stat 在每次 T 重算。
    bool live = false;
    // 门闩钩子上每次都重施（护盾）。
    bool reapply = false;
    // 只在门闩合上的那一次执行。
    bool onLatch = false;
    // 随机挑选槽或候选；重置冷却时无放回抽取 resetCount 个。
    bool random = false;
    // 扣血忽视护盾。
    bool ignoreShield = false;
    // 怒气：变身中改加冻结时间。
    bool transformFreeze = false;
    // 技能修正字段。
    SkillModField field = SkillModField::None;
    // 技能修正范围。
    SkillScope scope = SkillScope::None;
    // 免疫选择器。
    ImmuneSel immune = ImmuneSel::None;
    // 施加目标。
    ApplyTo to = ApplyTo::None;
    // 候选选择。
    PickMode pick = PickMode::All;
    // 移除键种类。
    RemoveBy by = RemoveBy::None;
    // 移除层数方式。
    StackSel stacks = StackSel::All;
    // 冷却目标。
    CdTarget cdTarget = CdTarget::None;
    // 冷却模式。
    CdMode cdMode = CdMode::None;
    // Reset 选取的槽位数，超过符合条件的槽位数时取全部。
    int32_t resetCount = 0;
    // Reset 总冷却秒数阈值：正数严格大于，负数严格小于绝对值，零不选。
    Fixed resetThresholdSeconds;
    // 监视方式。
    WatchMode watch = WatchMode::None;
    // 状态计时种类。
    StateKind state = StateKind::None;
    // 表现种类。
    VisualKind visual = VisualKind::None;
    // 全屏墨渍表现声明的资源编号；0 表示未声明。
    int32_t inkSpineId = 0;
    // 计数键种类。
    CountBy countBy = CountBy::None;
    // 层数比较。
    StackCmp stackCmp = StackCmp::None;
    // 资源种类（Resource / SetCost）。
    ResourceId res = ResourceId::None;
    // 整数参数：层数、规则、能力 id、音效、次数、区域选择器、上限、原始状态参数。
    int32_t i0 = 0;
    // 第二整数参数。
    int32_t i1 = 0;
    // 第三整数参数。
    int32_t i2 = 0;
    // 召唤角色 id；0 表示尚未填写。
    int32_t summonRoleId = 0;
    // Choice 分支在 choicePool 中的起点；−1 表示没有。
    int32_t choiceBegin = -1;
    // 定点参数（区域 rx）。
    Fixed f0;
    // 定点参数（区域 rz）。
    Fixed f1;
    // id 列表：子 Buff、槽位、规则、类型、特效。
    std::vector<int32_t> ids;
    // 技能范围 / 冷却操作的条目目标；与逐槽参数保持同序。
    std::vector<sim::SkillEntryKey> targets;
    // 并列整数：逐槽基准、逐 id 层数、Choice 每支长度。
    std::vector<int32_t> ids2;
    // 权重、逐槽阈值或 Choice 权重。
    std::vector<Fixed> table;
    // 逐槽数值（冷却秒数或比例）。
    std::vector<Fixed> extra;
    // Watch 的条件。
    std::vector<Predicate> predicates;

    MG_REFLECT(BuffOp,
               kind,
               effect,
               when,
               value,
               stat,
               flag,
               live,
               reapply,
               onLatch,
               random,
               ignoreShield,
               transformFreeze,
               field,
               scope,
               immune,
               to,
               pick,
               by,
               stacks,
               cdTarget,
               cdMode,
               resetCount,
               resetThresholdSeconds,
               watch,
               state,
               visual,
               inkSpineId,
               countBy,
               stackCmp,
               res,
               i0,
               i1,
               i2,
               summonRoleId,
               choiceBegin,
               f0,
               f1,
               ids,
               targets,
               ids2,
               table,
               extra,
               predicates)
};

// 准入参数。
struct BuffAdmission
{
    // 源表规则 id。
    int32_t ruleId = 0;
    // 行上的 buffType（免疫类别）。
    int32_t buffType = 0;
    // 规则表上的 buffType（DOT 重置判断）。
    int32_t ruleBuffType = 0;
    // 子类型；−1 不查重。
    int32_t subType = 0;
    // 优先级。
    int32_t priority = 0;
    // 最大层数（repeatMax）。
    int32_t maxStacks = 0;
    // 一次去掉全部层。
    bool removeAllStacks = false;
    // 重复添加方式 0..7。
    int32_t resetType = 0;
    // 添加冷却（秒）。
    Fixed cd;
    // PVP 添加冷却（秒）。
    Fixed cdPvp;
    // 概率原值。
    Fixed probability;
    // 为 1 时概率乘已有层数。
    int32_t probabilityRepeat = 0;
    // 区域过滤。
    std::vector<int32_t> areaMask;
    // 目标选择器 1..10。
    int32_t target = 0;
    // 绑定：1 表示事件技能必须等于绑定技能。
    int32_t binding = 0;
    // 继承掩码。
    std::vector<int32_t> inherit;
    // 添加类型。
    int32_t addType = 0;
    // 销毁类型。
    int32_t destroyType = 0;
    // 方向。
    int32_t direction = 0;
    // 伤害类型。
    int32_t hurtType = 0;

    MG_REFLECT(BuffAdmission,
               ruleId,
               buffType,
               ruleBuffType,
               subType,
               priority,
               maxStacks,
               removeAllStacks,
               resetType,
               cd,
               cdPvp,
               probability,
               probabilityRepeat,
               areaMask,
               target,
               binding,
               inherit,
               addType,
               destroyType,
               direction,
               hurtType)
};

// 生命周期。语义按源表 times / interval / innerCd 原样保留。
struct BuffLifecycle
{
    // 执行类型 1 立即 / 2 等周期 / 3 等事件。
    int32_t executeType = 0;
    // 次数；−1 表示按间隔持续。
    int32_t times = 0;
    // 间隔（秒）。
    Fixed intervalSec;
    // 内部冷却（秒）。
    Fixed innerCdSec;

    MG_REFLECT(BuffLifecycle, executeType, times, intervalSec, innerCdSec)
};

// 激活方式：触发点、过滤、条件与门闩掩码。
struct BuffActivation
{
    // 开始触发点；None 表示没有 began。
    TriggerPoint beginOn = TriggerPoint::None;
    // 结束触发点；None 表示没有 ended。
    TriggerPoint endOn = TriggerPoint::None;
    // 事件目标过滤（eventParam 第一项，0 不过滤）。
    int32_t eventFilter = 0;
    // 触发一次后退出（eventParam 第二项为 1）。
    bool oneShot = false;
    // 触发时求值的条件。监视类规则把条件放在 Watch 上，这里为空。
    std::vector<Predicate> conditions;
    // 常驻 op 激活钩子掩码（BuffHook 按位或）。
    int32_t latchOn = 0;
    // 常驻 op 撤销钩子掩码。
    int32_t releaseOn = 0;

    MG_REFLECT(BuffActivation,
               beginOn,
               endOn,
               eventFilter,
               oneShot,
               conditions,
               latchOn,
               releaseOn)
};

// Buff 规则对应的状态飘字。
enum class BuffHurtWord : uint8_t
{
    None,
    Stun,
    Poison,
    Cold,
    Durance,
};

// Buff 表现配置。模拟层读取飘字类型以发送生效提示。
struct BuffPresentation
{
    // Spine 资源。
    int32_t spineId = 0;
    // Spine 层级。
    int32_t spineLayer = 0;
    // Spine 偏移。
    std::vector<int32_t> spineOffsets;
    // Spine 步骤（霸体描边看第一项是否为 1）。
    std::vector<int32_t> spineStep;
    // 音效 id。
    int32_t audioId = 0;
    // 图标：整数或资源路径。
    std::variant<int32_t, std::string> icon;
    // 图标文本 id。
    int32_t iconDescId = 0;
    // 名称文本 id。
    int32_t nameId = 0;
    // 描述文本 id。
    int32_t descId = 0;
    // 是否显示 Buff 图标。
    int32_t showTips = 0;
    // 规则决定头顶飘字类型，与图标开关无关。
    BuffHurtWord hurtWord = BuffHurtWord::None;

    MG_REFLECT(BuffPresentation,
               spineId,
               spineLayer,
               spineOffsets,
               spineStep,
               audioId,
               icon,
               iconDescId,
               nameId,
               descId,
               showTips,
               hurtWord)
};

// 一行 buff 的运行时定义。由 buff.lua 与 buff_rule.lua 降级。
struct BuffDef
{
    // 配置行 id。查找键为 KeyById。
    int32_t id = 0;
    // 降级状态。
    LowerStatus status = LowerStatus::Lowered;
    // 受击保护流程中的角色。
    HitProtectRole hitProtectRole = HitProtectRole::None;
    // 准入。
    BuffAdmission admission;
    // 生命周期。
    BuffLifecycle lifecycle;
    // 激活。
    BuffActivation activation;
    // 常驻 op：激活时施加，失活时按来源撤销。
    std::vector<BuffOp> persistent;
    // 进入钩子的瞬时 op。
    std::vector<BuffOp> onEnter;
    // 周期钩子的瞬时 op。
    std::vector<BuffOp> onTick;
    // 事件开始钩子的瞬时 op。
    std::vector<BuffOp> onBegin;
    // 事件结束钩子的瞬时 op。
    std::vector<BuffOp> onEnd;
    // 退出钩子的瞬时 op。
    std::vector<BuffOp> onExit;
    // 监视器（Watch / StateTimer）。
    std::vector<BuffOp> watch;
    // Choice 分支的扁平 op 池。
    std::vector<BuffOp> choicePool;
    // 表现透传。
    BuffPresentation presentation;

    MG_REFLECT(BuffDef,
               id,
               status,
               hitProtectRole,
               admission,
               lifecycle,
               activation,
               persistent,
               onEnter,
               onTick,
               onBegin,
               onEnd,
               onExit,
               watch,
               choicePool,
               presentation)
};

static_assert(static_cast<int32_t>(TriggerPoint::BeforePrepareSkill) ==
              static_cast<int32_t>(BFEvent::BeforePrepareSkill));
static_assert(static_cast<int32_t>(TriggerPoint::AfterRoleSkillAction) ==
              static_cast<int32_t>(BFEvent::AfterRoleSkillAction));
static_assert(static_cast<int32_t>(TriggerPoint::BehaviorStateStart) ==
              static_cast<int32_t>(BFEvent::BehaviorStateStart));
static_assert(static_cast<int32_t>(TriggerPoint::BehaviorStateEnd) == static_cast<int32_t>(BFEvent::BehaviorStateEnd));
static_assert(static_cast<int32_t>(BuffStat::BaseDamage) == 15);
}  // namespace mugen::conf::battle
