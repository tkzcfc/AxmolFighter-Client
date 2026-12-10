#include "model/StoryGate.h"

#include <vector>

namespace game::model
{
namespace
{
StoryEligibilityReason noStoryReason(const std::vector<std::vector<std::int32_t>>& roomStoryIds,
                                     std::int32_t roleClassId, const std::vector<std::int32_t>*& selected)
{
    selected = nullptr;
    if (roomStoryIds.empty())
        return StoryEligibilityReason::NoStory;
    if (roomStoryIds.size() == 1)
    {
        selected = &roomStoryIds.front();
        return StoryEligibilityReason::NoStory;
    }
    if (roomStoryIds.size() != 4)
        return StoryEligibilityReason::InvalidRoomStoryShape;

    std::size_t index = 0;
    switch (roleClassId)
    {
    case 1:
        index = 0;
        break;
    case 2:
        index = 1;
        break;
    case 4:
        index = 3;
        break;
    default:
        return StoryEligibilityReason::NoStory;
    }
    selected = &roomStoryIds[index];
    return StoryEligibilityReason::NoStory;
}

StoryEligibilityReason storySkipReason(const StoryRecord& story, std::int32_t roomState, const StorySeenState& seen)
{
    if (story.roomState != roomState)
        return StoryEligibilityReason::RoomStateMismatch;
    if (!story.available)
        return StoryEligibilityReason::Unavailable;
    if (story.triggerTypeValue == static_cast<std::int32_t>(StoryTriggerType::TaskStatus))
        return StoryEligibilityReason::TaskTriggered;
    if (story.triggerTypeValue != static_cast<std::int32_t>(StoryTriggerType::RoomState))
        return StoryEligibilityReason::UnsupportedTrigger;
    if (seen.contains(story.id))
        return StoryEligibilityReason::Seen;
    if (story.preStoryId > 0 && !seen.contains(story.preStoryId))
        return StoryEligibilityReason::PreStoryUnmet;
    if (story.limitTaskId > 0 || story.triggerTaskId > 0)
        return StoryEligibilityReason::TaskGateUnsupported;
    if (story.systemParameter > 0)
        return StoryEligibilityReason::SystemParameterUnsupported;
    return StoryEligibilityReason::Eligible;
}
}  // namespace

StoryEligibilityResult evaluateStoryEligibility(const StoryMetadataStore& metadata,
                                                const std::vector<std::vector<std::int32_t>>& roomStoryIds,
                                                std::int32_t roleClassId, std::int32_t roomState,
                                                const StorySeenState& seen)
{
    StoryEligibilityResult result;
    result.seenPersistence = seen.persistence;

    const std::vector<std::int32_t>* selected = nullptr;
    const StoryEligibilityReason shapeReason = noStoryReason(roomStoryIds, roleClassId, selected);
    if (shapeReason == StoryEligibilityReason::InvalidRoomStoryShape)
    {
        result.reason = shapeReason;
        return result;
    }
    if (!selected || selected->empty())
    {
        result.reason = shapeReason;
        return result;
    }

    for (const std::int32_t rawSetId : *selected)
    {
        const StorySetId setId = static_cast<StorySetId>(rawSetId);
        if (setId <= 0)
        {
            result.reason = StoryEligibilityReason::NoStory;
            continue;
        }
        result.storySetId = setId;
        const auto* set = metadata.findSet(setId);
        if (!set)
        {
            result.reason = StoryEligibilityReason::MissingMetadata;
            continue;
        }
        for (const StoryId storyId : set->storyIds)
        {
            if (storyId <= 0)
            {
                result.reason = StoryEligibilityReason::NoStory;
                continue;
            }
            result.storyId = storyId;
            const auto* story = metadata.findStory(storyId);
            if (!story)
            {
                result.reason = StoryEligibilityReason::MissingMetadata;
                continue;
            }
            const auto reason = storySkipReason(*story, roomState, seen);
            result.reason = reason;
            if (reason == StoryEligibilityReason::Eligible)
            {
                result.eligible = true;
                return result;
            }
        }
    }
    return result;
}
}  // namespace game::model
