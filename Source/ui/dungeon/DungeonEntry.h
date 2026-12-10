#pragma once

#include "mugen/conf/ReflectedConfig.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace gameui
{
// 功能门类别码解码出的副本入口类别；解码只有 dungeonCategoryFromFunctionCode 一个入口。
enum class DungeonEntryCategory : uint8_t
{
    Stage, // 主线关卡入口（源功能码 14）。
    Nest,  // 巢穴入口（源功能码 19）。
};

// 源功能类别码 → 入口类别；14=Stage、19=Nest，其余码没有入口类别，禁止强转。
std::optional<DungeonEntryCategory> dungeonCategoryFromFunctionCode(int32_t functionCode);

// 目录条目：入口列表展示与开战复核共用的副本事实。
struct DungeonCopyEntry
{
    // 引用该副本的可见章节 id。
    int32_t chapterId = 0;
    // 副本 id。
    int32_t copyId = 0;
    // 推荐战力，取自 copy 表原值。
    int32_t recommendFighting = 0;
};

// 一个入口类别的完整可运行副本目录。
struct DungeonCatalog
{
    // 章节升序、章内按 mainCopys 原始顺序排列的条目。
    std::vector<DungeonCopyEntry> entries;
};

// 唯一目录查询入口：纯查询、无副作用，不读 chapter.copys。
DungeonCatalog resolveDungeonCatalog(const mugen::conf::Config& config, DungeonEntryCategory category);

// 唯一开战复核入口：copyId 不在该类别目录（即链路断开）时返回空。
std::optional<DungeonCopyEntry> findRunnableCopy(const mugen::conf::Config& config,
                                                 DungeonEntryCategory category, int32_t copyId);
}  // namespace gameui
