#include "DungeonEntry.h"

#include "rapidjson/document.h"
#include "rapidjson/error/en.h"
#include "rapidjson/memorystream.h"

#include <algorithm>
#include <set>

namespace gameui
{
namespace
{
// 目录 JSON 的类别名必须显式解码，不从枚举序号推断。
std::optional<DungeonEntryCategory> categoryFromName(std::string_view name)
{
    if (name == "Stage")
        return DungeonEntryCategory::Stage;
    if (name == "Explore")
        return DungeonEntryCategory::Explore;
    if (name == "Challenge")
        return DungeonEntryCategory::Challenge;
    if (name == "Nest")
        return DungeonEntryCategory::Nest;
    if (name == "Activity")
        return DungeonEntryCategory::Activity;
    return std::nullopt;
}

// 名称、身份及说明必须是完整 Unicode 标量文本且不含嵌入 NUL。
bool validString(const rapidjson::Value& value, bool allowEmpty = false)
{
    if (!value.IsString() || (!allowEmpty && value.GetStringLength() == 0))
        return false;
    rapidjson::MemoryStream bytes(value.GetString(), value.GetStringLength());
    while (bytes.Tell() < value.GetStringLength())
    {
        unsigned scalar = 0;
        if (!rapidjson::UTF8<>::Decode(bytes, &scalar) || scalar == 0 || scalar > 0x10ffff ||
            (scalar >= 0xd800 && scalar <= 0xdfff))
            return false;
    }
    return true;
}

// 同一规则同时供列表和启动复核使用，查询不修改存储。
void evaluateEntry(const mugen::conf::Config& config, int32_t playerLevel, DungeonCopyEntry& entry)
{
    if (entry.openLevel == 0)
    {
        entry.status = DungeonEntryStatus::Disabled;
        entry.reason = "源功能尚未开放。";
        return;
    }
    if (playerLevel < entry.openLevel)
    {
        entry.status = DungeonEntryStatus::LevelLocked;
        entry.reason = "需要角色等级 " + std::to_string(entry.openLevel) + " 级。";
        return;
    }
    if (entry.kind == DungeonEntryKind::Unavailable)
    {
        entry.status = DungeonEntryStatus::Unsupported;
        return;
    }
    const auto missing = [&entry]() {
        entry.status = DungeonEntryStatus::MissingResource;
        entry.reason = "关卡或房间数据不可用。";
    };
    if (entry.kind == DungeonEntryKind::Copy)
    {
        const auto* chapter = config.find<mugen::conf::ChapterConfig>(entry.chapterId);
        const auto* copy    = config.find<mugen::conf::CopyConfig>(entry.copyId);
        if (!chapter || chapter->isHide != 0 ||
            std::find(chapter->mainCopys.begin(), chapter->mainCopys.end(), entry.copyId) == chapter->mainCopys.end() ||
            !copy || copy->stageId != entry.stageId)
        {
            missing();
            return;
        }
        entry.recommendFighting = copy->recommendFighting;
    }
    if (entry.stageId > 0)
    {
        const auto* stage = config.find<mugen::conf::StageConfig>(entry.stageId);
        if (!stage || stage->roomId != entry.roomId)
        {
            missing();
            return;
        }
    }
    const auto* room = config.find<mugen::conf::RoomConfig>(entry.roomId);
    if (!room || room->mapKey.empty())
    {
        missing();
        return;
    }
    entry.status = DungeonEntryStatus::Ready;
}
}  // namespace

std::optional<DungeonEntryCategory> dungeonCategoryFromFunctionCode(int32_t functionCode)
{
    switch (functionCode)
    {
    case 14:
        return DungeonEntryCategory::Stage;
    case 52:
    case 152:
        return DungeonEntryCategory::Explore;
    case 15:
    case 16:
    case 124:
    case 182:
    case 184:
    case 82:
    case 83:
    case 84:
    case 170:
        return DungeonEntryCategory::Challenge;
    case 19:
        return DungeonEntryCategory::Nest;
    case 228:
    case 237:
    case 239:
        return DungeonEntryCategory::Activity;
    }
    return std::nullopt;
}

bool DungeonEntryStore::load(std::string_view path, std::string_view json, std::string& error)
{
    m_entries.clear();
    m_loaded = false;
    error.clear();
    const auto reject = [&](const std::string& reason) {
        error = std::string(path) + ": " + reason;
        return false;
    };
    if (json.empty() || json.find('\0') != std::string_view::npos)
        return reject("expected complete JSON without raw NUL");
    rapidjson::Document document;
    document.Parse<rapidjson::kParseValidateEncodingFlag>(json.data(), json.size());
    if (document.HasParseError())
        return reject(rapidjson::GetParseError_En(document.GetParseError()));
    if (!document.IsObject() || document.MemberCount() != 2 || !document.HasMember("version") ||
        !document["version"].IsInt() || document["version"].GetInt() != 1 || !document.HasMember("entries") ||
        !document["entries"].IsArray())
        return reject("expected version 1 and entries array");
    std::vector<DungeonCopyEntry> candidate;
    std::set<std::string> identities;
    std::set<int32_t> copyIds;
    for (const auto& value : document["entries"].GetArray())
    {
        if (!value.IsObject() || value.MemberCount() != 14)
            return reject("entry must contain exactly 14 members");
        std::set<std::string> fields;
        for (const auto& member : value.GetObj())
            if (!validString(member.name) || !fields.insert(member.name.GetString()).second)
                return reject("invalid or duplicate entry member");
        for (const auto* field : {"entryId", "name", "groupName", "source", "category", "kind", "reason"})
            if (!value.HasMember(field) || !validString(value[field], std::string_view(field) == "reason"))
                return reject(std::string("invalid string member ") + field);
        for (const auto* field :
             {"systemId", "openLevel", "chapterId", "copyId", "stageId", "roomId", "recommendFighting"})
            if (!value.HasMember(field) || !value[field].IsInt() || value[field].GetInt() < 0)
                return reject(std::string("invalid nonnegative int32 member ") + field);
        const auto category = categoryFromName(value["category"].GetString());
        if (!category)
            return reject("unknown category");
        DungeonCopyEntry entry;
        entry.category              = *category;
        entry.entryId               = value["entryId"].GetString();
        entry.name                  = value["name"].GetString();
        entry.groupName             = value["groupName"].GetString();
        entry.source                = value["source"].GetString();
        entry.reason                = value["reason"].GetString();
        const std::string_view kind = value["kind"].GetString();
        if (kind == "Copy")
            entry.kind = DungeonEntryKind::Copy;
        else if (kind == "PracticeRoom")
            entry.kind = DungeonEntryKind::PracticeRoom;
        else if (kind == "Unavailable")
            entry.kind = DungeonEntryKind::Unavailable;
        else
            return reject("unknown entry kind");
        entry.systemId          = value["systemId"].GetInt();
        entry.openLevel         = value["openLevel"].GetInt();
        entry.chapterId         = value["chapterId"].GetInt();
        entry.copyId            = value["copyId"].GetInt();
        entry.stageId           = value["stageId"].GetInt();
        entry.roomId            = value["roomId"].GetInt();
        entry.recommendFighting = value["recommendFighting"].GetInt();
        if (!identities.insert(entry.entryId).second)
            return reject("duplicate entry identity");
        if (entry.kind == DungeonEntryKind::Copy)
        {
            if (entry.category != DungeonEntryCategory::Stage || entry.copyId <= 0 || entry.chapterId <= 0 ||
                entry.stageId <= 0 || !copyIds.insert(entry.copyId).second)
                return reject("invalid Copy identity or membership");
        }
        else if (entry.copyId != 0 || entry.chapterId != 0 || entry.category == DungeonEntryCategory::Stage)
            return reject("special entry cannot claim a Copy identity");
        if (entry.kind == DungeonEntryKind::PracticeRoom && (entry.roomId <= 0 || entry.reason.empty()))
            return reject("practice requires static room and disclosure");
        if (entry.kind == DungeonEntryKind::Unavailable && entry.reason.empty())
            return reject("unavailable entry requires reason");
        candidate.push_back(std::move(entry));
    }
    m_entries = std::move(candidate);
    m_loaded  = true;
    return true;
}

DungeonCatalog resolveDungeonCatalog(const mugen::conf::Config& config,
                                     const DungeonEntryStore& store,
                                     DungeonEntryCategory category,
                                     int32_t playerLevel)
{
    DungeonCatalog catalog;
    if (!store.loaded())
        return catalog;
    for (const auto& source : store.entries())
    {
        if (source.category != category)
            continue;
        auto entry = source;
        evaluateEntry(config, playerLevel, entry);
        catalog.entries.push_back(std::move(entry));
    }
    return catalog;
}

std::optional<DungeonCopyEntry> findRunnableEntry(const mugen::conf::Config& config,
                                                  const DungeonEntryStore& store,
                                                  DungeonEntryCategory category,
                                                  std::string_view entryId,
                                                  int32_t playerLevel)
{
    const auto catalog = resolveDungeonCatalog(config, store, category, playerLevel);
    const auto found   = std::find_if(catalog.entries.begin(), catalog.entries.end(), [&](const auto& entry) {
        return entry.entryId == entryId && entry.status == DungeonEntryStatus::Ready;
    });
    if (found == catalog.entries.end())
        return std::nullopt;
    return *found;
}
}  // namespace gameui
