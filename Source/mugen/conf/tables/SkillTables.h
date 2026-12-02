#pragma once

#include "mugen/core/reflect/Reflect.h"
#include "mugen/conf/tables/ProfessionTables.h"

namespace mugen::conf
{
// 技能树所属的职业层级类别；每个职业在每个类别下至多一棵树。
enum class EnumTreeCategory : int32_t
{
    None            = 0,  // 未分类，配置中出现即报错。
    BaseProfession  = 1,  // 基础职业技能树。
    FirstProfession = 2,  // 一次转职技能树。
};

// 技能条目的生效方式。
enum class EnumSkillActivation : int32_t
{
    Active  = 1,  // 主动：可装配、可释放。
    Passive = 2,  // 被动：出生时接入 buff，不可装配。
};

// 主动技能条目的释放方式；被动条目不填（0）。
enum class EnumSkillCastMode : int32_t
{
    Press       = 1,  // 按下即释放。
    HoldRelease = 2,  // 按住蓄力、松开释放；所指技能必须带松开动作序列。
};

// 占用固定按键、不进装配栏的基础动作。
enum class EnumBasicAction : int32_t
{
    None   = 0,  // 普通技能，进装配栏。
    Attack = 1,  // 普攻，固定按键。
    Sprint = 2,  // 冲刺（当前“跳跃”按钮实际绑定的动作），固定按键。
    Dodge  = 3,  // 闪避，固定按键。
    Crazy  = 4,  // 爆气，固定按键。
};

// skill_hurt 表映射的等级伤害标准配置。
struct SkillHurtConfig
{
    // 攻击、暴击、闪避标准和伤害值。
    int32_t atkStandard        = 0;
    int32_t critDamageStandard = 0;
    int32_t critStandard       = 0;
    int32_t dodgeStandard      = 0;
    int32_t hurt               = 0;
    int32_t id                 = 0;
    int32_t monsterHurt        = 0;

    MG_REFLECT(SkillHurtConfig, atkStandard, critDamageStandard, critStandard, dodgeStandard, hurt, id, monsterHurt)
};

// skill_rock 表映射的指令演出配置。
struct SkillRockConfig
{
    // 指令序列、技能、Spine 动作和视频资源。
    int32_t commandIndex = 0;
    std::vector<int32_t> commands;
    int32_t id = 0;
    Fixed skillDamageFactor;
    int32_t skillId = 0;
    std::string spineAction;
    int32_t spineId = 0;
    int32_t videoId = 0;

    MG_REFLECT(SkillRockConfig, commandIndex, commands, id, skillDamageFactor, skillId, spineAction, spineId, videoId)
};

// skill_tree 表映射的技能树配置。
struct SkillTreeConfig
{
    // 树所在的职业层级类别；与 professionId 一起唯一确定一棵树。
    EnumTreeCategory category = EnumTreeCategory::None;
    // 描述文本与树标识。
    int32_t descId = 0;
    int32_t id     = 0;
    // 本树可学的全部条目（主动、被动、搓招混排），学习顺序即列表顺序；条目性质由 skill_leaf 字段决定。
    std::vector<int32_t> leafIds;
    // 名称文本、职业背景与树所属职业。
    int32_t nameId = 0;
    std::string professionBackground;
    ProfessionId professionId = ProfessionId::None;
    // 技能树界面资源名。
    std::string ui;

    MG_REFLECT(SkillTreeConfig, category, descId, id, leafIds, nameId, professionBackground, professionId, ui)
};

// skill_leaf 表映射的技能树叶子配置。
struct SkillLeafConfig
{
    // 生效方式（主动/被动），必填。
    EnumSkillActivation activation = EnumSkillActivation::Active;
    // 攻击类型。
    int32_t attackType = 0;
    // 占用的固定按键动作；None 表示进装配栏。
    EnumBasicAction basicAction = EnumBasicAction::None;
    // 主动条目的释放方式；被动条目为 0。
    EnumSkillCastMode castMode = EnumSkillCastMode::Press;
    // 连段与碎片列表。碎片表未导入。
    int32_t chain = 0;
    std::vector<int32_t> chipIds;
    // 指令释放的指令串（如 "↓→<Skill>"）；空串表示不允许指令释放。转换器编译成 battle::CommandDef，sim 不读取该字符串。
    std::string command;
    // 指令优先级：同一按键上多条指令同时命中时高者优先。
    int32_t commandPriority = 0;
    // 描述、伤害类型、图标、标识与名称。
    int32_t descId   = 0;
    int32_t hurtType = 0;
    std::string icon;
    int32_t id     = 0;
    int32_t nameId = 0;
    // 溢出等级。
    int32_t overflowLevelLimit = 0;
    // 被动条目出生时逐个接入的 buff；主动条目为空。
    std::vector<int32_t> passiveBuffIds;
    // PVP 中禁止施放（无论经装配栏还是指令）。
    bool pvpForbidden = false;
    // 伤害系数、关联技能、技能类型与标签。
    Fixed skillDamageFactor;
    int32_t skillId   = 0;
    int32_t skillType = 0;
    std::vector<int32_t> tag;
    // 解锁条件：前置叶子、前置等级与角色等级。
    std::vector<int32_t> unlockLeafIds;
    std::vector<int32_t> unlockLeafLevels;
    int32_t unlockRoleLevel = 0;
    // 升级消耗、等级上限、等级步长与演示视频。
    int32_t upgradeConsumeFactor = 0;
    int32_t upgradeLevelLimit    = 0;
    int32_t upgradeLevelStep     = 0;
    int32_t videoId              = 0;

    MG_REFLECT(SkillLeafConfig,
               activation,
               attackType,
               basicAction,
               castMode,
               chain,
               chipIds,
               command,
               commandPriority,
               descId,
               hurtType,
               icon,
               id,
               nameId,
               overflowLevelLimit,
               passiveBuffIds,
               pvpForbidden,
               skillDamageFactor,
               skillId,
               skillType,
               tag,
               unlockLeafIds,
               unlockLeafLevels,
               unlockRoleLevel,
               upgradeConsumeFactor,
               upgradeLevelLimit,
               upgradeLevelStep,
               videoId)
};
}  // namespace mugen::conf
