#pragma once

#include "StoryIds.h"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace game::model
{
// 剧情触发方式；未知值保留在记录中并由纯门控结果跳过。
enum class StoryTriggerType : std::int32_t
{
    RoomState  = 1,
    TaskStatus = 2,
};

// 单条剧情 Spine 命令的来源参数。
struct StorySpineStep
{
    StoryId resourceId = -1;
    std::variant<StoryId, std::string> animation;
};

// 一条已严格载入的剧情数据记录。
struct StoryDataRecord
{
    StoryDataId id = 0;
    std::int32_t type = 1;
    std::variant<StoryId, std::string> expression;
    bool hideCity = false;
    bool npcFlip = false;
    StoryId npcId = -1;
    std::int32_t npcLayout = 3;
    StoryId soundId = -1;
    std::vector<StorySpineStep> spine;
    StoryTextId textId = -1;
    bool available = false;
    std::string unavailableReason;
};

// 一条剧情记录的触发与门控元数据。
struct StoryRecord
{
    StoryId id = 0;
    std::int32_t entityVisibleControl = 1;
    StoryId limitTaskId = -1;
    std::int32_t limitTaskType = 1;
    StoryId preStoryId = -1;
    std::int32_t roomState = 2;
    std::vector<StoryDataId> storyDataIds;
    StoryId triggerTaskId = -1;
    std::int32_t triggerTaskStatus = -1;
    StoryTriggerType triggerType = StoryTriggerType::RoomState;
    std::int32_t triggerTypeValue = 1;
    StoryId systemParameter = -1;
    bool available = false;
    std::string unavailableReason;
};

// 一组按来源顺序排列的剧情记录 ID。
struct StorySetRecord
{
    StorySetId id = 0;
    std::vector<StoryId> storyIds;
};

// 严格来源导出的剧情元数据；不驱动播放或 UI。
class StoryMetadataStore
{
public:
    // 载入一次完整 JSON；失败时清空旧数据。
    bool load(std::string_view json, std::string& error);
    // 从已安装 VFS 读取固定或调用方指定的剧情元数据文件。
    bool loadFromVfs(std::string_view path, std::string& error);
    bool loaded() const noexcept;

    const StorySetRecord* findSet(StorySetId id) const noexcept;
    const StoryRecord* findStory(StoryId id) const noexcept;
    const StoryDataRecord* findStoryData(StoryDataId id) const noexcept;
    const std::string* findText(StoryTextId id) const noexcept;

private:
    bool m_loaded = false;
    std::map<StorySetId, StorySetRecord> m_sets;
    std::map<StoryId, StoryRecord> m_stories;
    std::map<StoryDataId, StoryDataRecord> m_storyData;
    std::map<StoryTextId, std::string> m_texts;
};
}  // namespace game::model
