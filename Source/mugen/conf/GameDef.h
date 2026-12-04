#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>

namespace mugen
{
// 为强类型枚举提供确定性的位集运算。
#define MG_ENUM_FLAGS(EnumType)                                                                     \
    constexpr EnumType operator|(EnumType left, EnumType right)                                    \
    {                                                                                                \
        using Underlying = std::underlying_type_t<EnumType>;                                        \
        return static_cast<EnumType>(static_cast<Underlying>(left) | static_cast<Underlying>(right)); \
    }                                                                                                \
    constexpr EnumType operator&(EnumType left, EnumType right)                                    \
    {                                                                                                \
        using Underlying = std::underlying_type_t<EnumType>;                                        \
        return static_cast<EnumType>(static_cast<Underlying>(left) & static_cast<Underlying>(right)); \
    }                                                                                                \
    constexpr EnumType operator~(EnumType value)                                                   \
    {                                                                                                \
        using Underlying = std::underlying_type_t<EnumType>;                                        \
        return static_cast<EnumType>(~static_cast<Underlying>(value));                              \
    }                                                                                                \
    constexpr EnumType& operator|=(EnumType& left, EnumType right)                                 \
    {                                                                                                \
        left = left | right;                                                                        \
        return left;                                                                                \
    }                                                                                                \
    constexpr EnumType& operator&=(EnumType& left, EnumType right)                                 \
    {                                                                                                \
        left = left & right;                                                                        \
        return left;                                                                                \
    }                                                                                                \
    constexpr bool hasAny(EnumType value, EnumType bits)                                           \
    {                                                                                                \
        using Underlying = std::underlying_type_t<EnumType>;                                        \
        return (static_cast<Underlying>(value) & static_cast<Underlying>(bits)) != 0;              \
    }                                                                                                \
    constexpr bool hasAll(EnumType value, EnumType bits)                                           \
    {                                                                                                \
        using Underlying = std::underlying_type_t<EnumType>;                                        \
        return (static_cast<Underlying>(value) & static_cast<Underlying>(bits)) ==                 \
               static_cast<Underlying>(bits);                                                       \
    }

// 角色可叠加的运行状态位。每个状态占一个独立位，可组合成位集。
// 位号属于内部状态表示，不是配置约定，因此不重复断言每个枚举值。
enum class EntityRoleStatus : uint32_t
{
    None       = 0u,          // 没有任何运行状态。
    Birth      = 1u << 0,     // 实体正处于出生阶段。
    Death      = 1u << 1,     // 实体正处于死亡阶段。
    Wake       = 1u << 2,     // 实体正从倒地状态起身。
    GetUp      = 1u << 3,     // 实体正执行起身动作。
    HitFloor   = 1u << 4,     // 实体已经落地受击。
    HitDown    = 1u << 5,     // 实体正在向下受击。
    HitUp      = 1u << 6,     // 实体正在向上受击。
    HitSwitch  = 1u << 7,     // 受击动画结束前用于切换到后续受击状态。
    Hit        = 1u << 8,     // 实体处于普通受击状态。
    Attack     = 1u << 9,     // 实体正在执行攻击。
    Fall       = 1u << 10,    // 实体正在下落。
    Patrol     = 1u << 11,    // 实体正在巡逻。
    Chase      = 1u << 12,    // 实体正在追击目标。
    Alert      = 1u << 13,    // 实体处于警戒状态。
    Run        = 1u << 14,    // 实体正在奔跑。
    Walk       = 1u << 15,    // 实体正在行走。
    Idle       = 1u << 16,    // 实体处于待机状态。
    Finding    = 1u << 17,    // 实体正在沿路径前往目标位置。
    Jostled    = 1u << 18,    // 实体正在执行外力推挤位移。
    Revive     = 1u << 19,    // 实体正处于复活阶段。
    Controlled = 1u << 20,    // 实体正处于抓取等外部控制效果。
};
MG_ENUM_FLAGS(EntityRoleStatus)

// 角色的额外控制或强化状态。
// 编号用于引用计数数组的下标换算，须从首个状态起连续；数组顺序属于模拟快照布局。
enum class ExtraState : int32_t
{
    Durance    = 1, // 禁止移动的持续控制效果。
    Palsy      = 2, // 禁止移动的麻痹控制效果。
    Stun       = 3, // 实体处于眩晕状态。
    Silence    = 4, // 实体无法使用技能。
    SuperArmor = 5, // 实体拥有霸体效果。
    Invincible = 6, // 实体暂时不会受到伤害。
    Stealth    = 7, // 实体处于隐身状态。
    Frozen     = 8, // 实体处于冻结状态。
};

// 返回 ExtraState 对应的零基数组下标。
constexpr int32_t extraStateIndex(ExtraState state)
{
    return static_cast<int32_t>(state) - static_cast<int32_t>(ExtraState::Durance);
}

// 按编号顺序列出的全部状态；数组长度即引用计数数组长度。
inline constexpr ExtraState kExtraStates[] = {
    ExtraState::Durance, ExtraState::Palsy, ExtraState::Stun, ExtraState::Silence,
    ExtraState::SuperArmor, ExtraState::Invincible, ExtraState::Stealth, ExtraState::Frozen,
};
inline constexpr std::size_t kExtraStateCount = sizeof(kExtraStates) / sizeof(kExtraStates[0]);

// 校验编号连续：每个状态换算出的下标必须等于它在列表中的位置。
constexpr bool extraStateIndexMatchesList()
{
    for (std::size_t i = 0; i < kExtraStateCount; ++i)
    {
        if (extraStateIndex(kExtraStates[i]) != static_cast<int32_t>(i))
            return false;
    }
    return true;
}
static_assert(extraStateIndexMatchesList(), "ExtraState numbering must be contiguous from the first state");

// 战斗流程中可触发的事件类型。
enum class BFEvent : int32_t
{
    BeforePrepareSkill = 1,  // 准备技能前触发。
    BeforeCastSkill    = 2,  // 释放技能前触发。
    BeforeHit          = 3,  // 命中判定前触发。
    AfterHit           = 4,  // 命中判定后触发。
    BeforeToBeHit      = 5,  // 受击处理前触发。
    AfterToBeHit       = 6,  // 受击处理后触发。
    AfterCastSkill     = 7,  // 技能释放后触发。
    AfterPrepareSkill  = 8,  // 技能准备后触发。
    BeforeNextSkill    = 9,  // 切换下个技能前触发。
    AfterNextSkill     = 10, // 切换下个技能后触发。
    BeforeCrazy        = 11, // 爆气前触发。
    AfterCrazy         = 12, // 爆气后触发。
    EvadeSuccess       = 13, // 成功闪避后触发。
    BeforeDeath        = 14, // 死亡处理前触发。
    EpZero             = 15, // 能量归零时触发。
    UseTp              = 16, // 使用传送点时触发。
    ShieldClean        = 17, // 护盾清除时触发。
    AttackMiss         = 18, // 攻击未命中时触发。
    SkillColdStart     = 19, // 技能冷却开始时触发。
    SkillColdEnd       = 20, // 技能冷却结束时触发。
    HpChange           = 21, // 生命值变化时触发。
    UseEp              = 22, // 消耗能量时触发。
    BeforeArtifactSkill = 23, // 神器技能处理前触发。
    AfterArtifactSkill  = 24, // 神器技能处理后触发。
    AddBuff             = 25, // 添加 Buff 时触发。
    RemoveBuff          = 26, // 移除 Buff 时触发。
    BeforeRoleSkillAction = 27, // 角色技能动作前触发。
    AfterRoleSkillAction  = 28, // 角色技能动作后触发。
    BehaviorStateStart    = 50, // 行为状态开始时触发。
    BehaviorStateEnd      = 51, // 行为状态结束时触发。
    Enter                 = 100, // 进入流程节点时触发。
    Exit                  = 101, // 离开流程节点时触发。
    OnceUpdate            = 102, // 流程节点首次更新时触发。
};

// 房间流程状态。
enum class RoomState : int32_t
{
    Check             = -1, // 检查并取出状态机的下一阶段。
    StoryDoing        = -2, // 正在执行剧情。
    None              = 0,  // 没有房间状态。
    Init              = 1,  // 房间初始化。
    Ready             = 2,  // 房间准备完成。
    Enter             = 3,  // 进入房间。
    ReadySpine        = 4,  // 等待战斗表现资源就绪。
    Tip               = 5,  // 推送开场提示与场景提示。
    Process           = 6,  // 正式进行战斗。
    FightFailure      = 7,  // 战斗失败结算。
    FightRevive       = 8,  // 战斗复活阶段。
    FightKo           = 9,  // 战斗击倒阶段。
    FightVictory      = 10, // 战斗胜利结算。
    FightBalance      = 11, // 执行战斗结果结算。
    FightFinish       = 12, // 战斗结算完成。
    FightFinalBalance = 13, // 执行最终结算并完成收尾。
    FightEnd          = 14, // 战斗结束。
    End               = 15, // 房间流程结束。
};

// 房间采用的战斗规则。
enum class EnumBattleRule : int32_t
{
    None    = 0, // 没有额外战斗规则。
    Clear   = 1, // 清除全部敌人后胜利。
    Defense = 2, // 按波次防守。
    Survive = 3, // 按限时存活。
    Chasm   = 4, // 深渊规则。
};

// 房间类型（room 表 roomType）；决定胜利后是否进入结算与 Boss 清场 KO。
enum class EnumRoomType : int32_t
{
    Normal    = 0,  // 普通房间：胜利直接结束，不做 Boss KO。
    StageBoss = 1,  // 关卡 Boss 房间。
    FinalBoss = 2,  // 最终 Boss 房间。
};

// 传送门目标类型（room/town 表 portalDestType）。
enum class PortalTransferType : int32_t
{
    None      = 0, // 无目标。
    Function  = 1, // 打开功能界面。
    Room      = 2, // 同关卡内的另一个战斗房间；战斗房间只生成这一类传送门。
    Stage     = 3, // 进入关卡。
    Camp      = 4, // 营地。
    City      = 5, // 城镇。
    Province  = 6, // 大区。
    Safehouse = 7, // 安全屋。
};

// 传送门配置限制编码；与传送目标类型、运行阶段分别建模。
enum class PortalLimitType : int32_t
{
    None       = 0, // 没有配置限制。
    Idle       = 1, // 等待房间开放。
    Active     = 2, // 配置为开放状态。
    Level      = 3, // 角色等级条件。
    Job        = 4, // 角色职业条件。
    Close      = 5, // 配置为关闭状态。
    Difficulty = 6, // 副本难度条件。
    Key        = 7, // 未探索目标需要消耗钥匙。
    Task       = 8, // 任务完成条件。
};

// 只在配置边界把已知源编码转换成限制类型，未知编码没有默认含义。
constexpr std::optional<PortalLimitType> portalLimitTypeFromCode(int32_t code)
{
    const auto type = static_cast<PortalLimitType>(code);
    switch (type)
    {
    case PortalLimitType::None:
    case PortalLimitType::Idle:
    case PortalLimitType::Active:
    case PortalLimitType::Level:
    case PortalLimitType::Job:
    case PortalLimitType::Close:
    case PortalLimitType::Difficulty:
    case PortalLimitType::Key:
    case PortalLimitType::Task:
        return type;
    }
    return std::nullopt;
}

// 运行时角色类型值。
enum class EntityRoleType : int32_t
{
    kNone           = 0,  // 实体不是角色类型。
    kHero           = 1,  // 可由玩家控制的英雄。
    kMonster        = 2,  // 普通怪物。
    kElite          = 3,  // 精英怪物。
    kBoss           = 4,  // 首领怪物。
    kSummon         = 5,  // 由其他角色召唤的实体。
    kMachine        = 6,  // 可被攻击并按次数销毁的机关实体。
    kCopperOre      = 7,  // 可被破坏并产出掉落的铜矿实体。
    kSilverOre      = 8,  // 可被破坏并产出掉落的银矿实体。
    kGoldOre        = 9,  // 可被破坏并产出掉落的金矿实体。
    kAthena         = 10, // 配置保留的特殊角色类型，sim 未单独处理。
    kMonsterMachine = 11, // 配置保留的怪物机关类型，sim 未单独处理。
    kCrystal        = 12, // 水晶类实体。
    kMax            = 13, // 角色类型枚举上界。
};

// 角色/怪物的种族与体型标记集合；配置中标记编号 n（1..13）对应位 1u << (n - 1)。
// 只供 buff 条件按「目标带有任一指定标记」判定，与 roleType 相互独立。
enum class RoleTag : uint32_t
{
    Troll      = 1u << 0,  // 标记 1：巨魔。
    Large      = 1u << 1,  // 标记 2：大型体型。
    BoneFace   = 1u << 2,  // 标记 3：骨面族。
    Building   = 1u << 3,  // 标记 4：建筑物。
    Jiduoka    = 1u << 4,  // 标记 5：基多卡族。
    Mechanical = 1u << 5,  // 标记 6：机械族。
    Giant      = 1u << 6,  // 标记 7：巨型体型。
    Manhao     = 1u << 7,  // 标记 8：蛮豪族。
    Human      = 1u << 8,  // 标记 9：人族。
    Beast      = 1u << 9,  // 标记 10：兽族。
    Small      = 1u << 10, // 标记 11：小型体型。
    Wyvern     = 1u << 11, // 标记 12：翼影龙族。
    Medium     = 1u << 12, // 标记 13：中型体型。
};
MG_ENUM_FLAGS(RoleTag)

// 不带任何标记（配置中的 -1）。
constexpr RoleTag kNoRoleTag = RoleTag{};
// 配置中合法标记编号的上界（含）。
constexpr int32_t kRoleTagMaxCode = 13;

// 可选角色职业；编号 3、5、6、7 已废弃，永不复用。
enum class CharacterClass : int32_t
{
    kUnknown = 0, // 未知职业。
    kSwordman = 1, // 剑士职业。
    kRanger  = 2, // 游侠职业。
    kMage    = 4, // 法师职业。
};

// 时装可装备的外观部位。
enum class FashionPosition : int32_t
{
    kBody     = 0,  // 身体外观部位。
    kHat      = 1,  // 帽子外观部位。
    kClothes  = 2,  // 衣服外观部位。
    kWeapon   = 3,  // 武器外观部位。
    kHair     = 4,  // 头发外观部位。
    kFace     = 5,  // 面部外观部位。
    kWing     = 6,  // 翅膀外观部位。
    kSkin     = 7,  // 皮肤外观部位。
    kSkinType = 8,  // 皮肤类型部位。
    kHalo     = 9,  // 光环外观部位。
    kPhantom  = 10, // 幻影外观部位。
    kCount    = 11, // 外观部位数量。
};

// 实体所属阵营位。
enum class EntityCamp : uint32_t
{
    Neutral     = 1u << 0, // 不属于任一战斗队伍的中立阵营。
    Our         = 1u << 1, // 当前队伍的主阵营。
    OurFriend   = 1u << 2, // 当前队伍的友方阵营。
    Enemy       = 1u << 3, // 敌方主阵营。
    EnemyFriend = 1u << 4, // 敌方友方阵营。
};
MG_ENUM_FLAGS(EntityCamp)

// 阵营掩码中的空集合，表示实体不主动敌对任何阵营。
constexpr EntityCamp kNoCamp = EntityCamp{};
// 中立实体的攻击目标是双方主阵营及其友方。
constexpr EntityCamp kHostileToNeutral = EntityCamp::Our | EntityCamp::OurFriend | EntityCamp::Enemy |
                                          EntityCamp::EnemyFriend;
// 我方实体的攻击目标是中立阵营及敌方阵营和其友方。
constexpr EntityCamp kHostileToOurSide = EntityCamp::Neutral | EntityCamp::Enemy | EntityCamp::EnemyFriend;
// 敌方实体的攻击目标是中立阵营及我方阵营和其友方。
constexpr EntityCamp kHostileToEnemySide = EntityCamp::Neutral | EntityCamp::Our | EntityCamp::OurFriend;

// EntityRoleType 的编号会写入配置（role 表 roleType 字段），是外部数据编码，需要锁定。
static_assert(static_cast<int32_t>(EntityRoleType::kHero) == 1);
static_assert(static_cast<int32_t>(EntityRoleType::kMonster) == 2);
static_assert(static_cast<int32_t>(EntityRoleType::kElite) == 3);
static_assert(static_cast<int32_t>(EntityRoleType::kBoss) == 4);
static_assert(static_cast<int32_t>(EntityRoleType::kSummon) == 5);
static_assert(static_cast<int32_t>(EntityRoleType::kMachine) == 6);
static_assert(static_cast<int32_t>(EntityRoleType::kCopperOre) == 7);
static_assert(static_cast<int32_t>(EntityRoleType::kSilverOre) == 8);
static_assert(static_cast<int32_t>(EntityRoleType::kGoldOre) == 9);
static_assert(static_cast<int32_t>(EntityRoleType::kAthena) == 10);
static_assert(static_cast<int32_t>(EntityRoleType::kMonsterMachine) == 11);
static_assert(static_cast<int32_t>(EntityRoleType::kCrystal) == 12);
// 阵营位会写入配置（role 表 monsterCamps 字段），是外部数据编码，需要锁定。
static_assert(static_cast<uint32_t>(EntityCamp::Neutral) == (1u << 0));
static_assert(static_cast<uint32_t>(EntityCamp::Our) == (1u << 1));
static_assert(static_cast<uint32_t>(EntityCamp::OurFriend) == (1u << 2));
static_assert(static_cast<uint32_t>(EntityCamp::Enemy) == (1u << 3));
static_assert(static_cast<uint32_t>(EntityCamp::EnemyFriend) == (1u << 4));
static_assert(static_cast<uint32_t>(kNoCamp) == 0u);
static_assert(static_cast<uint32_t>(kHostileToNeutral) ==
              static_cast<uint32_t>(EntityCamp::Our | EntityCamp::OurFriend | EntityCamp::Enemy |
                                    EntityCamp::EnemyFriend));
static_assert(static_cast<uint32_t>(kHostileToOurSide) ==
              static_cast<uint32_t>(EntityCamp::Neutral | EntityCamp::Enemy | EntityCamp::EnemyFriend));
static_assert(static_cast<uint32_t>(kHostileToEnemySide) ==
              static_cast<uint32_t>(EntityCamp::Neutral | EntityCamp::Our | EntityCamp::OurFriend));
}  // namespace mugen
