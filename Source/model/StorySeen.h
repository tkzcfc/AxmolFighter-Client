#pragma once

#include "StoryIds.h"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace game::model
{
// 当前剧情已看集合的持久化来源；离线会话明确表示不可持久化。
enum class StorySeenPersistence : std::uint8_t
{
    Unavailable,
    ServerBacked,
};

// 选中角色的剧情已看状态；只保存正数 ID，顺序稳定且重复项合并。
struct StorySeenState
{
    std::vector<StoryId> ids;
    StorySeenPersistence persistence = StorySeenPersistence::Unavailable;

    // 以服务端确认的集合替换本地缓存。
    void replace(std::vector<StoryId> values, StorySeenPersistence source)
    {
        values.erase(std::remove_if(values.begin(), values.end(), [](StoryId id) { return id <= 0; }), values.end());
        std::sort(values.begin(), values.end());
        values.erase(std::unique(values.begin(), values.end()), values.end());
        ids          = std::move(values);
        persistence  = source;
    }

    // 查询某个正数剧情是否已被服务端确认看过。
    bool contains(StoryId id) const
    {
        return id > 0 && std::binary_search(ids.begin(), ids.end(), id);
    }
};
}  // namespace game::model
