#pragma once

#include "mugen/core/reflect/Reflect.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mugen::conf
{

// 一条神器升星技能的源元数据；空数组表示作者数据未提供该字段。
struct ArtifactSkillMetadata
{
    // item_artifact_skill 是否存在对应行。
    bool metadataFound = false;
    // 自动施法配置引用；源字段缺失时为空。
    std::vector<int64_t> skillAiAuto;
    // 普通冷却；源字段缺失时为空。
    std::vector<int64_t> skillCd;
    // 施法前延迟；源字段缺失时为空。
    std::vector<int64_t> delay;
    // 特殊能力引用，保持作者顺序。
    std::vector<int64_t> specialAbilityIds;
    // 作者 item_artifact_skill.buff_id 引用；源字段缺失时为空，不套用表级默认值。
    std::vector<int64_t> buffIds;
    // 作者 item_artifact_skill.skill_type，按可选标量导出为 0 或 1 个元素；源字段缺失时为空，不套用表级默认值。
    std::vector<int64_t> skillType;

    MG_REFLECT(ArtifactSkillMetadata, metadataFound, skillAiAuto, skillCd, delay, specialAbilityIds, buffIds, skillType)
};

// item_artifact_config_type1..4 中一条显式的星级映射。
struct ArtifactConfig
{
    // 所属武装 id。
    int32_t armamentId = 0;
    // item_artifact_star 的显式主键。
    int32_t id = 0;
    // 当前职业槽位，来源于 item_artifact_config_type 的显式索引。
    int32_t occupation = 0;
    // 1-based 星级。
    int32_t star = 0;
    // item_artifact_star.skill_id[1] 是否在作者行中存在。
    bool skillIdPresent = false;
    // item_artifact_star.skill_id[1]。
    int64_t skillId = 0;
    // item_artifact_star.skill_level[1] 是否在作者行中存在。
    bool skillLevelPresent = false;
    // item_artifact_star.skill_level[1]。
    int64_t skillLevel = 0;
    // spine_ui_id 是否在作者行中存在。
    bool spinePresent = false;
    // spine_ui_id[1]。
    int64_t spineUiId = 0;
    // spine_ui_id[2]。
    std::string spineAnim;
    // item_artifact_config_type 的显式来源索引。
    int32_t sourceType = 0;
    // item_artifact_skill 的可验证元数据。
    ArtifactSkillMetadata skill;

    MG_REFLECT(ArtifactConfig,
               armamentId,
               id,
               occupation,
               star,
               skillIdPresent,
               skillId,
               skillLevelPresent,
               skillLevel,
               spinePresent,
               spineUiId,
               spineAnim,
               sourceType,
               skill)
};

}  // namespace mugen::conf
