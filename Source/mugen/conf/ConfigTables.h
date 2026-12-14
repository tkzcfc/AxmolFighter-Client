#pragma once

#include "tables/ArtifactTables.h"
#include "tables/SkillTables.h"
#include "tables/LoadoutTables.h"
#include "tables/ProfessionTables.h"
#include "tables/InputTables.h"
#include "battle/ClipDef.h"
#include "battle/EffectDef.h"
#include "battle/HitDef.h"
#include "battle/AbilityDef.h"
#include "battle/AiDef.h"
#include "battle/AiTreeDef.h"
#include "battle/BuffDef.h"
#include "battle/RoleDef.h"
#include "battle/SkillDef.h"
#include "battle/CommandDef.h"
#include "battle/BossWarningDef.h"
#include "keys/AttributeCurveKey.h"

#include <cstdint>
#include <utility>

// skill_hurt -> SkillHurtConfig -> tables/SkillTables.h
// skill_tree -> SkillTreeConfig -> tables/SkillTables.h
// skill_leaf -> SkillLeafConfig -> tables/SkillTables.h
// profession -> ProfessionConfig -> tables/ProfessionTables.h
// hotbar_slot -> HotbarSlotConfig -> tables/LoadoutTables.h
// default_loadout -> DefaultLoadoutConfig -> tables/LoadoutTables.h
// input_rule -> InputRuleConfig -> tables/InputTables.h
// camera -> CameraConfig -> tables/ActionTables.h
// displacement -> DisplacementConfig -> tables/ActionTables.h
// attribute -> AttributeConfig -> tables/EntityTables.h
// obstacle -> ObstacleConfig -> tables/EntityTables.h
// goods -> GoodsConfig -> tables/EntityTables.h
// npc -> NpcConfig -> tables/EntityTables.h
// portal -> PortalConfig -> tables/EntityTables.h
// res_spine -> ResSpineConfig -> tables/EntityTables.h
// room -> RoomConfig -> tables/MapTables.h
// stage -> StageConfig -> tables/MapTables.h
// copy -> CopyConfig -> tables/MapTables.h
// chapter -> ChapterConfig -> tables/MapTables.h
// camp -> CampConfig -> tables/MapTables.h
// town -> TownConfig -> tables/MapTables.h
// res_sound -> ResSoundConfig -> tables/SoundTables.h
// sound_ui -> SoundUiConfig -> tables/SoundTables.h
// sound_spine -> SoundSpineConfig -> tables/SoundTables.h
// sound_spine_bgm -> SoundSpineBgmConfig -> tables/SoundTables.h
// sound_map_spine -> SoundMapSpineConfig -> tables/SoundTables.h
// sound_talk -> SoundTalkConfig -> tables/SoundTables.h
// sound_sendmessage -> SoundSendMessageConfig -> tables/SoundTables.h
// equip -> EquipConfig -> tables/EquipTables.h
// fashion -> FashionConfig -> tables/FashionTables.h
// fashion_phantom -> FashionPhantomConfig -> tables/FashionTables.h
// fashion_suit -> FashionSuitConfig -> tables/FashionTables.h
// res_fashion -> ResFashionConfig -> tables/FashionTables.h
// item_base -> ItemBaseConfig -> tables/ItemTables.h
// armament -> ArmamentConfig -> tables/ArmamentTables.h
// artifact -> ArtifactConfig -> tables/ArtifactTables.h
// pet -> PetConfig -> tables/PetTables.h
// create_role -> CreateRoleConfig -> tables/CreateRoleTables.h
// avatar_class -> AvatarClassConfig -> tables/AvatarClassTables.h

namespace mugen::conf
{
struct SkillHurtConfig;
struct SkillTreeConfig;
struct SkillLeafConfig;
struct ProfessionConfig;
struct HotbarSlotConfig;
struct DefaultLoadoutConfig;
struct InputRuleConfig;
struct CameraConfig;
struct DisplacementConfig;
struct AttributeConfig;
struct ObstacleConfig;
struct GoodsConfig;
struct NpcConfig;
struct PortalConfig;
struct ResSpineConfig;
struct RoomConfig;
struct StageConfig;
struct CopyConfig;
struct ChapterConfig;
struct CampConfig;
struct TownConfig;
struct ResSoundConfig;
struct SoundUiConfig;
struct SoundSpineConfig;
struct SoundSpineBgmConfig;
struct SoundMapSpineConfig;
struct SoundTalkConfig;
struct SoundSendMessageConfig;
struct EquipConfig;
struct FashionConfig;
struct FashionPhantomConfig;
struct FashionSuitConfig;
struct ResFashionConfig;
struct ItemBaseConfig;
struct ArmamentConfig;
struct ArtifactConfig;
struct PetConfig;
struct CreateRoleConfig;
struct AvatarClassConfig;
namespace battle
{
struct SkillDef;
struct ClipDef;
struct EffectClipDef;
struct EffectDef;
struct HitDef;
struct RoleDef;
struct BuffDef;
struct AbilityDef;
struct AiDef;
struct AiTreeDef;
struct CommandDef;
struct BossWarningDef;
}  // namespace battle

// 按单一 id 建立索引的表键策略。id 可以是 int32_t 或以 int32_t 为底层类型的强类型 id。
struct KeyById
{
    // 从行数据提取 id 键。
    template <class T>
    static int32_t get(const T& row)
    {
        return static_cast<int32_t>(row.id);
    }
};
// 按 id 与职业联合建立索引的表键策略。
struct KeyByIdAndOccupation
{
    // 从行数据提取联合键。
    template <class T>
    static std::pair<int32_t, int32_t> get(const T& row)
    {
        return {row.id, row.occupation};
    }
};
// 属性曲线的显式等级键，不从行 id 解码曲线或等级。
struct KeyByProfileAndLevel
{
    // 从属性行提取曲线与等级。
    template <class T>
    static AttributeCurveKey get(const T& row)
    {
        return {AttributeProfileId{row.profileId}, AttributeLevel{row.level}};
    }
};
// 保留源表顺序的一基序号键策略。
struct KeyByOrdinal
{
    // 返回调用方提供的序号键。
    template <class T>
    static int32_t get(const T&, int32_t ordinal)
    {
        return ordinal;
    }
};
}  // namespace mugen::conf

// clang-format off
#define MG_CONFIG_TABLES(X)                                  \
    X(skill_hurt, SkillHurtConfig, KeyById)                  \
    X(skill_tree, SkillTreeConfig, KeyById)                  \
    X(skill_leaf, SkillLeafConfig, KeyById)                  \
    X(profession, ProfessionConfig, KeyById)                 \
    X(hotbar_slot, HotbarSlotConfig, KeyById)                \
    X(default_loadout, DefaultLoadoutConfig, KeyById)        \
    X(input_rule, InputRuleConfig, KeyById)                  \
    X(camera, CameraConfig, KeyById)                         \
    X(displacement, DisplacementConfig, KeyById)             \
    X(attribute, AttributeConfig, KeyByProfileAndLevel)      \
    X(obstacle, ObstacleConfig, KeyById)                     \
    X(goods, GoodsConfig, KeyById)                           \
    X(npc, NpcConfig, KeyById)                               \
    X(portal, PortalConfig, KeyById)                         \
    X(res_spine, ResSpineConfig, KeyById)                    \
    X(room, RoomConfig, KeyById)                             \
    X(stage, StageConfig, KeyById)                           \
    X(copy, CopyConfig, KeyById)                             \
    X(chapter, ChapterConfig, KeyById)                       \
    X(camp, CampConfig, KeyById)                             \
    X(town, TownConfig, KeyById)                             \
    X(res_sound, ResSoundConfig, KeyById)                    \
    X(sound_ui, SoundUiConfig, KeyByOrdinal)                 \
    X(sound_spine, SoundSpineConfig, KeyByOrdinal)           \
    X(sound_spine_bgm, SoundSpineBgmConfig, KeyByOrdinal)    \
    X(sound_map_spine, SoundMapSpineConfig, KeyByOrdinal)    \
    X(sound_talk, SoundTalkConfig, KeyByOrdinal)             \
    X(sound_sendmessage, SoundSendMessageConfig, KeyById)    \
    X(equip, EquipConfig, KeyByIdAndOccupation)              \
    X(fashion, FashionConfig, KeyByIdAndOccupation)          \
    X(fashion_phantom, FashionPhantomConfig, KeyById)         \
    X(fashion_suit, FashionSuitConfig, KeyById)              \
    X(res_fashion, ResFashionConfig, KeyById)                \
    X(item_base, ItemBaseConfig, KeyById)                    \
    X(armament, ArmamentConfig, KeyByIdAndOccupation)        \
    X(artifact, ArtifactConfig, KeyById)                     \
    X(pet, PetConfig, KeyById)                               \
    X(create_role, CreateRoleConfig, KeyById)                \
    X(avatar_class, AvatarClassConfig, KeyById)              \
    X(battle_skill, battle::SkillDef, KeyById)               \
    X(battle_clip, battle::ClipDef, KeyById)                 \
    X(battle_effect_clip, battle::EffectClipDef, KeyById)    \
    X(battle_effect, battle::EffectDef, KeyById)             \
    X(battle_hit, battle::HitDef, KeyById)                   \
    X(battle_role, battle::RoleDef, KeyById)                 \
    X(battle_buff, battle::BuffDef, KeyById)                 \
    X(battle_ability, battle::AbilityDef, KeyById)           \
    X(battle_ai, battle::AiDef, KeyById)                     \
    X(battle_ai_tree, battle::AiTreeDef, KeyById)            \
    X(battle_skill_ai, battle::SkillAiDef, KeyById)          \
    X(battle_command, battle::CommandDef, KeyById)           \
    X(battle_boss_warning, battle::BossWarningDef, KeyById)
// clang-format on

// 派生表：不读取 Lua，而是由转换器在读取全部源表后降级计算得出。
// 必须是 MG_CONFIG_TABLES 的子集。
// clang-format off
#define MG_DERIVED_TABLES(X)                              \
    X(battle_skill, battle::SkillDef, KeyById)            \
    X(battle_clip, battle::ClipDef, KeyById)              \
    X(battle_effect_clip, battle::EffectClipDef, KeyById) \
    X(battle_effect, battle::EffectDef, KeyById)          \
    X(battle_hit, battle::HitDef, KeyById)                \
    X(battle_role, battle::RoleDef, KeyById)              \
    X(battle_buff, battle::BuffDef, KeyById)              \
    X(battle_ability, battle::AbilityDef, KeyById)        \
    X(battle_ai, battle::AiDef, KeyById)                  \
    X(battle_ai_tree, battle::AiTreeDef, KeyById)         \
    X(battle_skill_ai, battle::SkillAiDef, KeyById)          \
    X(battle_command, battle::CommandDef, KeyById)           \
    X(battle_boss_warning, battle::BossWarningDef, KeyById)
// clang-format on
