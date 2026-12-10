#include "model/StoryMetadata.h"

#include "mugen/core/io/FileUtils.h"
#include "vfs/VirtualFileSystem.h"

#include "rapidjson/document.h"
#include "rapidjson/error/en.h"
#include "rapidjson/memorystream.h"

#include <algorithm>
#include <charconv>
#include <initializer_list>
#include <set>
#include <string_view>
#include <utility>

namespace game::model
{
namespace
{
using JsonValue = rapidjson::Value;

constexpr std::string_view kDefaultPath = "/UI/story_metadata.json";

std::string context(std::string_view source, std::string_view path)
{
    return std::string(source) + std::string(path);
}

bool scalarString(const JsonValue& value)
{
    if (!value.IsString())
        return false;
    rapidjson::MemoryStream bytes(value.GetString(), value.GetStringLength());
    while (bytes.Tell() < value.GetStringLength())
    {
        unsigned codepoint = 0;
        if (!rapidjson::UTF8<>::Decode(bytes, &codepoint) || codepoint > 0x10ffff ||
            (codepoint >= 0xd800 && codepoint <= 0xdfff))
            return false;
    }
    return true;
}

bool canonicalInt64(const JsonValue& value, std::int64_t& result)
{
    if (!value.IsString() || value.GetStringLength() == 0)
        return false;
    const std::string_view text(value.GetString(), value.GetStringLength());
    if (text.front() == '+' || (text.front() == '-' && text.size() == 1))
        return false;
    const std::size_t digitStart = text.front() == '-' ? 1 : 0;
    if (digitStart == text.size())
        return false;
    if (text[digitStart] == '0' && text.size() - digitStart > 1)
        return false;
    for (std::size_t i = digitStart; i < text.size(); ++i)
    {
        if (text[i] < '0' || text[i] > '9')
            return false;
    }
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

bool int32Value(const JsonValue& value, std::int32_t& result)
{
    if (!value.IsInt())
        return false;
    result = value.GetInt();
    return true;
}

bool hasOnlyMembers(const JsonValue& object, std::initializer_list<std::string_view> allowed,
                   std::string_view source, std::string_view path, std::string& error)
{
    std::set<std::string_view> names;
    for (const auto& member : object.GetObj())
    {
        const std::string_view name(member.name.GetString(), member.name.GetStringLength());
        if (!names.emplace(name).second)
        {
            error = context(source, path) + "." + std::string(name) + ": duplicate field";
            return false;
        }
        if (std::find(allowed.begin(), allowed.end(), name) == allowed.end())
        {
            error = context(source, path) + "." + std::string(name) + ": unknown field";
            return false;
        }
    }
    return true;
}

const JsonValue* requiredMember(const JsonValue& object, const char* name, std::string_view source,
                                std::string_view path, std::string& error)
{
    if (!object.HasMember(name))
    {
        error = context(source, path) + ": missing required field " + name;
        return nullptr;
    }
    return &object[name];
}

bool expressionValue(const JsonValue& value, std::variant<StoryId, std::string>& result, std::string_view source,
                     std::string_view path, std::string& error)
{
    if (!value.IsObject() || !hasOnlyMembers(value, {"kind", "value"}, source, path, error))
        return false;
    const auto* kind = requiredMember(value, "kind", source, path, error);
    const auto* raw = requiredMember(value, "value", source, path, error);
    if (!kind || !raw || !scalarString(*kind))
    {
        error = context(source, path) + ": kind must be a scalar string";
        return false;
    }
    const std::string_view kindText(kind->GetString(), kind->GetStringLength());
    if (kindText == "int64")
    {
        StoryId parsed = 0;
        if (!canonicalInt64(*raw, parsed))
        {
            error = context(source, path) + ".value: expected canonical int64 decimal string";
            return false;
        }
        result = parsed;
        return true;
    }
    if (kindText == "string" && scalarString(*raw))
    {
        result = std::string(raw->GetString(), raw->GetStringLength());
        return true;
    }
    error = context(source, path) + ".kind: unknown scalar kind";
    return false;
}

bool parseIdArray(const JsonValue& value, std::vector<std::int64_t>& result, std::string_view source,
                  std::string_view path, std::string& error)
{
    if (!value.IsArray())
    {
        error = context(source, path) + ": expected array";
        return false;
    }
    result.clear();
    result.reserve(value.Size());
    for (rapidjson::SizeType index = 0; index < value.Size(); ++index)
    {
        std::int64_t id = 0;
        if (!canonicalInt64(value[index], id))
        {
            error = context(source, path) + "[" + std::to_string(index) + "]: expected canonical int64 decimal string";
            return false;
        }
        result.push_back(id);
    }
    return true;
}

bool parseSpine(const JsonValue& value, std::vector<StorySpineStep>& result, std::string_view source,
                std::string_view path, std::string& error)
{
    if (!value.IsArray())
    {
        error = context(source, path) + ": expected array";
        return false;
    }
    result.clear();
    result.reserve(value.Size());
    for (rapidjson::SizeType index = 0; index < value.Size(); ++index)
    {
        const auto& item = value[index];
        const std::string itemPath = std::string(path) + "[" + std::to_string(index) + "]";
        if (!item.IsObject() || !hasOnlyMembers(item, {"resourceId", "animation"}, source, itemPath, error))
            return false;
        const auto* resource = requiredMember(item, "resourceId", source, itemPath, error);
        const auto* animation = requiredMember(item, "animation", source, itemPath, error);
        if (!resource || !animation)
            return false;
        StorySpineStep step;
        if (!canonicalInt64(*resource, step.resourceId) || !expressionValue(*animation, step.animation, source,
                                                                              itemPath + ".animation", error))
        {
            if (error.empty())
                error = context(source, itemPath) + ": invalid Spine step";
            return false;
        }
        result.push_back(std::move(step));
    }
    return true;
}

bool parseRoot(std::string_view json, rapidjson::Document& document, std::string& error)
{
    if (json.empty())
    {
        error = std::string(kDefaultPath) + " at byte 0: expected a complete JSON object";
        return false;
    }
    const auto nul = json.find('\0');
    if (nul != std::string_view::npos)
    {
        error = std::string(kDefaultPath) + " at byte " + std::to_string(nul) + ": raw NUL in JSON source";
        return false;
    }
    document.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseFullPrecisionFlag>(json.data(),
                                                                                                  json.size());
    if (document.HasParseError())
    {
        error = std::string(kDefaultPath) + " at byte " + std::to_string(document.GetErrorOffset()) + ": " +
                rapidjson::GetParseError_En(document.GetParseError());
        return false;
    }
    if (!document.IsObject())
    {
        error = std::string(kDefaultPath) + " at byte 0: root must be an object";
        return false;
    }
    return hasOnlyMembers(document, {"schemaVersion", "sets", "stories", "storyData", "texts"}, kDefaultPath,
                          "$", error);
}
}  // namespace

bool StoryMetadataStore::load(std::string_view json, std::string& error)
{
    m_sets.clear();
    m_stories.clear();
    m_storyData.clear();
    m_texts.clear();
    m_loaded = false;
    error.clear();

    rapidjson::Document document;
    if (!parseRoot(json, document, error))
        return false;

    const auto* schemaVersion = requiredMember(document, "schemaVersion", kDefaultPath, "$", error);
    const auto* sets = requiredMember(document, "sets", kDefaultPath, "$", error);
    const auto* stories = requiredMember(document, "stories", kDefaultPath, "$", error);
    const auto* storyData = requiredMember(document, "storyData", kDefaultPath, "$", error);
    const auto* texts = requiredMember(document, "texts", kDefaultPath, "$", error);
    if (!schemaVersion || !sets || !stories || !storyData || !texts || !schemaVersion->IsInt() ||
        schemaVersion->GetInt() != 1)
    {
        if (error.empty())
            error = std::string(kDefaultPath) + ".schemaVersion: expected integer 1";
        return false;
    }
    if (!sets->IsArray() || !stories->IsArray() || !storyData->IsArray() || !texts->IsArray())
    {
        error = std::string(kDefaultPath) + ": sets, stories, storyData and texts must be arrays";
        return false;
    }

    for (rapidjson::SizeType index = 0; index < sets->Size(); ++index)
    {
        const auto& item = (*sets)[index];
        const std::string path = "$.sets[" + std::to_string(index) + "]";
        if (!item.IsObject() || !hasOnlyMembers(item, {"id", "storyIds"}, kDefaultPath, path, error))
            return false;
        const auto* idValue = requiredMember(item, "id", kDefaultPath, path, error);
        const auto* storyIdsValue = requiredMember(item, "storyIds", kDefaultPath, path, error);
        if (!idValue || !storyIdsValue)
            return false;
        StorySetRecord record;
        if (!canonicalInt64(*idValue, record.id) || record.id <= 0)
        {
            error = context(kDefaultPath, path) + ".id: expected a positive int64 ID string";
            return false;
        }
        std::vector<std::int64_t> storyIds;
        if (!parseIdArray(*storyIdsValue, storyIds, kDefaultPath, path + ".storyIds", error))
            return false;
        record.storyIds = std::move(storyIds);
        if (!m_sets.emplace(record.id, std::move(record)).second)
        {
            error = context(kDefaultPath, path) + ".id: duplicate story set ID";
            return false;
        }
    }

    for (rapidjson::SizeType index = 0; index < storyData->Size(); ++index)
    {
        const auto& item = (*storyData)[index];
        const std::string path = "$.storyData[" + std::to_string(index) + "]";
        if (!item.IsObject() ||
            !hasOnlyMembers(item,
                            {"id", "type", "expression", "hideCity", "npcFlip", "npcId", "npcLayout",
                             "soundId", "spine", "textId", "available", "unavailableReason"},
                            kDefaultPath, path, error))
            return false;
        const auto* idValue = requiredMember(item, "id", kDefaultPath, path, error);
        const auto* typeValue = requiredMember(item, "type", kDefaultPath, path, error);
        const auto* expression = requiredMember(item, "expression", kDefaultPath, path, error);
        const auto* hideCity = requiredMember(item, "hideCity", kDefaultPath, path, error);
        const auto* npcFlip = requiredMember(item, "npcFlip", kDefaultPath, path, error);
        const auto* npcId = requiredMember(item, "npcId", kDefaultPath, path, error);
        const auto* npcLayout = requiredMember(item, "npcLayout", kDefaultPath, path, error);
        const auto* soundId = requiredMember(item, "soundId", kDefaultPath, path, error);
        const auto* spine = requiredMember(item, "spine", kDefaultPath, path, error);
        const auto* textId = requiredMember(item, "textId", kDefaultPath, path, error);
        const auto* available = requiredMember(item, "available", kDefaultPath, path, error);
        const auto* unavailableReason = requiredMember(item, "unavailableReason", kDefaultPath, path, error);
        if (!idValue || !typeValue || !expression || !hideCity || !npcFlip || !npcId || !npcLayout || !soundId ||
            !spine || !textId || !available || !unavailableReason)
            return false;
        StoryDataRecord record;
        if (!canonicalInt64(*idValue, record.id) || record.id <= 0 || !int32Value(*typeValue, record.type) ||
            !expressionValue(*expression, record.expression, kDefaultPath, path + ".expression", error) ||
            !hideCity->IsBool() || !npcFlip->IsBool() || !canonicalInt64(*npcId, record.npcId) ||
            !int32Value(*npcLayout, record.npcLayout) || !canonicalInt64(*soundId, record.soundId) ||
            !parseSpine(*spine, record.spine, kDefaultPath, path + ".spine", error) ||
            !canonicalInt64(*textId, record.textId) || !available->IsBool() || !scalarString(*unavailableReason))
        {
            if (error.empty())
                error = context(kDefaultPath, path) + ": invalid story data field";
            return false;
        }
        record.hideCity          = hideCity->GetBool();
        record.npcFlip           = npcFlip->GetBool();
        record.available         = available->GetBool();
        record.unavailableReason = std::string(unavailableReason->GetString(), unavailableReason->GetStringLength());
        if (record.type != 1 && record.type != 2)
        {
            record.available = false;
            if (record.unavailableReason.empty())
                record.unavailableReason = "unsupported story data type";
        }
        if (!m_storyData.emplace(record.id, std::move(record)).second)
        {
            error = context(kDefaultPath, path) + ".id: duplicate story data ID";
            return false;
        }
    }

    for (rapidjson::SizeType index = 0; index < texts->Size(); ++index)
    {
        const auto& item = (*texts)[index];
        const std::string path = "$.texts[" + std::to_string(index) + "]";
        if (!item.IsObject() || !hasOnlyMembers(item, {"id", "text"}, kDefaultPath, path, error))
            return false;
        const auto* idValue = requiredMember(item, "id", kDefaultPath, path, error);
        const auto* textValue = requiredMember(item, "text", kDefaultPath, path, error);
        StoryTextId id = 0;
        if (!idValue || !textValue || !canonicalInt64(*idValue, id) || id <= 0 || !scalarString(*textValue))
        {
            error = context(kDefaultPath, path) + ": invalid story text field";
            return false;
        }
        if (!m_texts.emplace(id, std::string(textValue->GetString(), textValue->GetStringLength())).second)
        {
            error = context(kDefaultPath, path) + ".id: duplicate story text ID";
            return false;
        }
    }

    for (rapidjson::SizeType index = 0; index < stories->Size(); ++index)
    {
        const auto& item = (*stories)[index];
        const std::string path = "$.stories[" + std::to_string(index) + "]";
        if (!item.IsObject() ||
            !hasOnlyMembers(item,
                            {"id", "entityVisibleControl", "limitTaskId", "limitTaskType", "preStoryId",
                             "roomState", "storyDataIds", "triggerTaskId", "triggerTaskStatus", "triggerType",
                             "systemParameter", "available", "unavailableReason"},
                            kDefaultPath, path, error))
            return false;
        const auto* idValue = requiredMember(item, "id", kDefaultPath, path, error);
        const auto* visible = requiredMember(item, "entityVisibleControl", kDefaultPath, path, error);
        const auto* limitTaskId = requiredMember(item, "limitTaskId", kDefaultPath, path, error);
        const auto* limitTaskType = requiredMember(item, "limitTaskType", kDefaultPath, path, error);
        const auto* preStoryId = requiredMember(item, "preStoryId", kDefaultPath, path, error);
        const auto* roomState = requiredMember(item, "roomState", kDefaultPath, path, error);
        const auto* storyDataIds = requiredMember(item, "storyDataIds", kDefaultPath, path, error);
        const auto* triggerTaskId = requiredMember(item, "triggerTaskId", kDefaultPath, path, error);
        const auto* triggerTaskStatus = requiredMember(item, "triggerTaskStatus", kDefaultPath, path, error);
        const auto* triggerType = requiredMember(item, "triggerType", kDefaultPath, path, error);
        const auto* systemParameter = requiredMember(item, "systemParameter", kDefaultPath, path, error);
        const auto* available = requiredMember(item, "available", kDefaultPath, path, error);
        const auto* unavailableReason = requiredMember(item, "unavailableReason", kDefaultPath, path, error);
        if (!idValue || !visible || !limitTaskId || !limitTaskType || !preStoryId || !roomState || !storyDataIds ||
            !triggerTaskId || !triggerTaskStatus || !triggerType || !systemParameter || !available ||
            !unavailableReason)
            return false;
        StoryRecord record;
        std::vector<std::int64_t> dataIds;
        if (!canonicalInt64(*idValue, record.id) || record.id <= 0 || !int32Value(*visible, record.entityVisibleControl) ||
            !canonicalInt64(*limitTaskId, record.limitTaskId) || !int32Value(*limitTaskType, record.limitTaskType) ||
            !canonicalInt64(*preStoryId, record.preStoryId) || !int32Value(*roomState, record.roomState) ||
            !parseIdArray(*storyDataIds, dataIds, kDefaultPath, path + ".storyDataIds", error) ||
            !canonicalInt64(*triggerTaskId, record.triggerTaskId) ||
            !int32Value(*triggerTaskStatus, record.triggerTaskStatus) || !int32Value(*triggerType, record.triggerTypeValue) ||
            !canonicalInt64(*systemParameter, record.systemParameter) || !available->IsBool() ||
            !scalarString(*unavailableReason))
        {
            if (error.empty())
                error = context(kDefaultPath, path) + ": invalid story field";
            return false;
        }
        record.storyDataIds      = std::move(dataIds);
        record.triggerType       = static_cast<StoryTriggerType>(record.triggerTypeValue);
        record.available         = available->GetBool();
        record.unavailableReason = std::string(unavailableReason->GetString(), unavailableReason->GetStringLength());
        if (record.triggerTypeValue != static_cast<std::int32_t>(StoryTriggerType::RoomState) &&
            record.triggerTypeValue != static_cast<std::int32_t>(StoryTriggerType::TaskStatus))
        {
            record.available = false;
            if (record.unavailableReason.empty())
                record.unavailableReason = "unsupported story trigger type";
        }
        if (!m_stories.emplace(record.id, std::move(record)).second)
        {
            error = context(kDefaultPath, path) + ".id: duplicate story ID";
            return false;
        }
    }

    for (auto& [id, story] : m_stories)
    {
        for (const StoryDataId dataId : story.storyDataIds)
        {
            if (dataId <= 0)
                continue;
            const auto* data = findStoryData(dataId);
            if (!data)
            {
                story.available = false;
                if (story.unavailableReason.empty())
                    story.unavailableReason = "missing story data reference";
                continue;
            }
            if (!data->available)
            {
                story.available = false;
                if (story.unavailableReason.empty())
                    story.unavailableReason = data->unavailableReason.empty() ? "unavailable story data"
                                                                                : data->unavailableReason;
            }
            if (data->textId > 0 && !findText(data->textId))
            {
                story.available = false;
                if (story.unavailableReason.empty())
                    story.unavailableReason = "missing story text";
            }
        }
    }

    for (const auto& [setId, set] : m_sets)
    {
        for (const StoryId storyId : set.storyIds)
        {
            if (storyId > 0 && !findStory(storyId))
            {
                error = std::string(kDefaultPath) + ".sets[" + std::to_string(setId) + "]: dangling story reference";
                m_sets.clear();
                m_stories.clear();
                m_storyData.clear();
                m_texts.clear();
                return false;
            }
        }
    }

    m_loaded = true;
    return true;
}

bool StoryMetadataStore::loadFromVfs(std::string_view path, std::string& error)
{
    std::string json;
    if (mugen::io::vfs()->readFile(path, json) != vfs::Error::OK || json.empty())
    {
        m_sets.clear();
        m_stories.clear();
        m_storyData.clear();
        m_texts.clear();
        error = "Failed to read story metadata file " + std::string(path);
        m_loaded = false;
        return false;
    }
    return load(json, error);
}

bool StoryMetadataStore::loaded() const noexcept
{
    return m_loaded;
}

const StorySetRecord* StoryMetadataStore::findSet(StorySetId id) const noexcept
{
    const auto found = m_sets.find(id);
    return found == m_sets.end() ? nullptr : &found->second;
}

const StoryRecord* StoryMetadataStore::findStory(StoryId id) const noexcept
{
    const auto found = m_stories.find(id);
    return found == m_stories.end() ? nullptr : &found->second;
}

const StoryDataRecord* StoryMetadataStore::findStoryData(StoryDataId id) const noexcept
{
    const auto found = m_storyData.find(id);
    return found == m_storyData.end() ? nullptr : &found->second;
}

const std::string* StoryMetadataStore::findText(StoryTextId id) const noexcept
{
    const auto found = m_texts.find(id);
    return found == m_texts.end() ? nullptr : &found->second;
}
}  // namespace game::model
