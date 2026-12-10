#include "DungeonEntry.h"

#include <algorithm>

namespace gameui
{
std::optional<DungeonEntryCategory> dungeonCategoryFromFunctionCode(int32_t functionCode)
{
    switch (functionCode)
    {
    case 14:
        return DungeonEntryCategory::Stage;
    case 19:
        return DungeonEntryCategory::Nest;
    }
    return std::nullopt;
}

DungeonCatalog resolveDungeonCatalog(const mugen::conf::Config& config, DungeonEntryCategory category)
{
    DungeonCatalog catalog;
    switch (category)
    {
    case DungeonEntryCategory::Stage:
        break;
    case DungeonEntryCategory::Nest:
        // 巢穴今日无可运行副本，目录恒为空；未开放反馈由调用方给出，不回退 Stage。
        return catalog;
    }

    // 可见章节按章节 id 升序，章内保持 mainCopys 的原始书写顺序。
    const auto& chapters = config.table<mugen::conf::ChapterConfig>();
    std::vector<const mugen::conf::ChapterConfig*> visible;
    visible.reserve(chapters.size());
    for (const auto& chapter : chapters)
    {
        if (chapter.isHide == 0)
            visible.push_back(&chapter);
    }
    std::sort(visible.begin(), visible.end(),
              [](const mugen::conf::ChapterConfig* a, const mugen::conf::ChapterConfig* b) { return a->id < b->id; });

    for (const auto* chapter : visible)
    {
        for (const auto copyId : chapter->mainCopys)
        {
            // Copy → Stage(roomId>0) → Room 链路可走通才进入目录；链路断开的副本直接略过。
            const auto* copy = config.find<mugen::conf::CopyConfig>(copyId);
            if (!copy)
                continue;
            const auto* stage = config.find<mugen::conf::StageConfig>(copy->stageId);
            if (!stage || stage->roomId <= 0)
                continue;
            if (!config.find<mugen::conf::RoomConfig>(stage->roomId))
                continue;
            catalog.entries.push_back(DungeonCopyEntry{chapter->id, copyId, copy->recommendFighting});
        }
    }
    return catalog;
}

std::optional<DungeonCopyEntry> findRunnableCopy(const mugen::conf::Config& config,
                                                 DungeonEntryCategory category, int32_t copyId)
{
    // 复核与目录共用同一份链路判定：不在该类别目录中的副本一律拒绝。
    const auto catalog = resolveDungeonCatalog(config, category);
    const auto found = std::find_if(catalog.entries.begin(), catalog.entries.end(),
                                    [copyId](const DungeonCopyEntry& entry) { return entry.copyId == copyId; });
    if (found == catalog.entries.end())
        return std::nullopt;
    return *found;
}
}  // namespace gameui
