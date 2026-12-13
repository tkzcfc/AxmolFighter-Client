#pragma once

#include "AniData.h"
#include "CombatTimeline.h"
#include "MotionMap.h"
#include "mugen/core/reflect/SchemaHash.h"

#include <array>
#include <map>

NS_MG_BEGIN

// 角色资源归档的固定魔数。
inline constexpr std::array<uint8_t, 4> kAvatarMagic{'M', 'G', 'A', 'V'};
// 角色资源归档格式版本。
inline constexpr uint32_t kAvatarVersion = 1;

// 可由转换器直接构造的资源记录；字段顺序固定归档字节布局。
struct AvatarAssetArchive
{
    // 按规范路径索引的帧动画。
    std::map<std::string, AniData> aniDatas;
    // 按规范路径索引的战斗时间轴。
    std::map<std::string, CombatTimeline> combatTimelines;
    // 按规范路径索引的动作图。
    std::map<std::string, MotionMap> motionMaps;

    MG_REFLECT(AvatarAssetArchive, aniDatas, combatTimelines, motionMaps)
};

// 计算角色资源归档的结构哈希。
inline uint64_t avatarSchemaHash()
{
    return reflect::schemaHash<AvatarAssetArchive>();
}

NS_MG_END
