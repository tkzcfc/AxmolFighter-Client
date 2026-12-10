#pragma once

#include "StoryMetadata.h"
#include "StorySeen.h"

#include <cstdint>
#include <vector>

namespace game::model
{
// 纯剧情选择结果；调用方可据此决定是否进入后续播放阶段。
enum class StoryEligibilityReason : std::uint8_t
{
    Eligible,
    NoStory,
    InvalidRoomStoryShape,
    MissingMetadata,
    RoomStateMismatch,
    Unavailable,
    UnsupportedTrigger,
    TaskTriggered,
    Seen,
    PreStoryUnmet,
    TaskGateUnsupported,
    SystemParameterUnsupported,
};

// 不修改房间、角色或已看集合的剧情门控结果。
struct StoryEligibilityResult
{
    bool eligible = false;
    StoryEligibilityReason reason = StoryEligibilityReason::NoStory;
    StorySetId storySetId = 0;
    StoryId storyId = 0;
    StorySeenPersistence seenPersistence = StorySeenPersistence::Unavailable;
};

// 按 room.storyId 的来源顺序选择当前职业对应的第一条可用剧情。
StoryEligibilityResult evaluateStoryEligibility(const StoryMetadataStore& metadata,
                                                const std::vector<std::vector<std::int32_t>>& roomStoryIds,
                                                std::int32_t roleClassId, std::int32_t roomState,
                                                const StorySeenState& seen);
}  // namespace game::model
