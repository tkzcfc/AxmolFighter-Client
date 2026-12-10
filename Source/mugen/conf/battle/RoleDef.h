#pragma once

#include "mugen/conf/GameDef.h"
#include "mugen/conf/GhostColor.h"
#include "mugen/core/math/FixedVec2.h"
#include "mugen/core/reflect/Reflect.h"

#include <optional>
#include <string>

namespace mugen::conf::battle
{
// 角色静态数据，由 role.lua 降级（见 DESIGN.md §9.1）。
struct RoleDef
{
    // 配置行 id（源表 id）。
    int32_t id = 0;
    // AI 配置 id 列表（aiId）。
    std::vector<int32_t> aiId;
    // 基础属性曲线在 attribute 表中的分段起始行：英雄取「起始行 + 等级」，其余角色按等级在分段内插值。
    int32_t attributeProfileId = 0;
    // 属性倍率（attributeRate）。
    std::vector<Fixed> attributeRate;
    // 出生 Buff（buffIds）。
    std::vector<int32_t> buffIds;
    // 角色持有的 Buff Spine 附着偏移（表现），保留源数组的坐标与空值。
    std::vector<int32_t> buffPos;
    // 角色持有的 Buff Spine 附着缩放（表现），保留配置原值。
    Fixed buffScale;
    // 暴气期间每毫秒的能量衰减量，运行时再乘消耗倍率（CpCostScale）。
    Fixed crazyEpDecayPerMs;
    // 死亡位移与死亡特效。
    int32_t deathDisplacementId = 0;
    int32_t deathEffectId = 0;
    // 浮空值消耗（fatigue）。
    int32_t fatigue = 0;
    // 受击限制（hitCount）。
    int32_t hitCount = 0;
    // 受击位移覆盖（hitDisplacementId）。
    int32_t hitDisplacementId = 0;
    // 受击保护限制（hitRestrain）。
    std::vector<int32_t> hitRestrain;
    // 受击硬直覆盖（hitStiffTime，-1 表示使用命中配置）。
    int32_t hitStiffTime = 0;
    // KO 特效（koEffectId）。
    int32_t koEffectId = 0;
    // 怪物阵营（monsterCamps）。
    int32_t monsterCamps = 0;
    // 行走、贴墙和推挤使用的半径，不参与命中。
    int32_t radius = 0;
    // 命中深度全长（世界单位）。0 使用动作框深度，大于 0 则盖过动作框并绕纵深居中。
    int32_t depth = 0;
    // 作者给出的两个顶点偏移，不回退缺省。
    FixedVec2 vertexPos;
    // 出生相对位置。
    std::vector<int32_t> relativePosition;
    // 技能对话气泡位置。
    std::vector<std::vector<int32_t>> dialogPos;
    // Spine 资源与扩展资源（动作文件/spine）。
    int32_t resSpineId = 0;
    int32_t resSpineIdExt = 0;
    // 韧性（rigidity）。
    int32_t rigidity = 0;
    // 角色类型（roleType）。
    int32_t roleType = 0;
    // 种族与体型标记（roleTypeSign 降级而来）。
    RoleTag roleTags = kNoRoleTag;
    // 血条数量（hpBarCount）。
    int32_t hpBarCount = 0;
    // 角色名称文本 id（nameId）。
    int32_t nameId = 0;
    // 阴影缩放（shadow，表现）。
    Fixed shadow;
    // 音效与受击音效类型。
    std::vector<int32_t> soundId;
    int32_t soundType = 0;
    // 限时狂暴计时（timeRage）：到期后按配置准入一次 Buff 列表。
    std::vector<std::vector<int32_t>> timeRage;
    // 移动速度。
    Fixed velocity;
    // 重量（weight）。
    Fixed weight;
    // 伤害数字偏移（hurtNumPos，命中接触点偏移，战斗逻辑）。
    std::vector<int32_t> hurtNumPos;
    // 跨房保留标记（isPassRoom，1 表示换房时保留角色）。
    int32_t isPassRoom = 0;
    // 头像资源路径。
    std::string headImage;
    // 时装资源 id 列表。
    std::vector<int32_t> resFashion;
    // 渲染层级。
    int32_t tier = 0;
    // Spine 相对位置（表现）。
    std::vector<int32_t> spineRelativePosition;
    // 可达残影动作的显式颜色；转换器保证具备残影的角色必有绑定。
    std::optional<conf::GhostColor> ghostColor;

    MG_REFLECT(RoleDef,
               id,
               aiId,
               attributeProfileId,
               attributeRate,
               buffIds,
               buffPos,
               buffScale,
               crazyEpDecayPerMs,
               deathDisplacementId,
               deathEffectId,
               fatigue,
               hitCount,
               hitDisplacementId,
               hitRestrain,
               hitStiffTime,
               koEffectId,
               monsterCamps,
               radius,
               depth,
               vertexPos,
               relativePosition,
               dialogPos,
               resSpineId,
               resSpineIdExt,
               rigidity,
               roleType,
               roleTags,
               hpBarCount,
               nameId,
               shadow,
               soundId,
               soundType,
               timeRage,
               velocity,
               weight,
               hurtNumPos,
               isPassRoom,
               headImage,
               resFashion,
               tier,
               spineRelativePosition,
               ghostColor)
};
}  // namespace mugen::conf::battle
