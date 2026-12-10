#pragma once

#include <cstdint>

namespace game::model
{
// 剧情相关的来源标识均在现有 int32 配置索引之外保持完整宽度。
using StoryId = std::int64_t;
using StorySetId = std::int64_t;
using StoryDataId = std::int64_t;
using StoryTextId = std::int64_t;
}  // namespace game::model
