#include "DungeonText.h"

#include "rapidjson/document.h"
#include "rapidjson/error/en.h"
#include "rapidjson/memorystream.h"

#include <string>
#include <utility>

namespace gameui
{
namespace
{
std::string_view stringBytes(const rapidjson::Value& value)
{
    return {value.GetString(), value.GetStringLength()};
}

// 解码后的 NUL 属于原始文本；代理区码点则不是合法 Unicode 标量。
bool scalarString(const rapidjson::Value& value)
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

// 把一个域的数组条目收进候选表；任何条目非法即返回 false 并写出英文错误。
// parentField 为空时条目形如 {id,name}，否则形如 {id,parentField,name}。
bool collectDomain(const rapidjson::Value& array, const std::string& contextPrefix, const char* parentField,
                   std::map<std::int32_t, std::string>& candidate, std::string& error)
{
    if (!array.IsArray())
    {
        error = contextPrefix + " must be an array";
        return false;
    }
    for (rapidjson::SizeType index = 0; index < array.Size(); ++index)
    {
        const auto& entry         = array[index];
        const std::string context = contextPrefix + "[" + std::to_string(index) + "]";
        const bool shapeOk = entry.IsObject() && entry.MemberCount() == (parentField ? 3u : 2u) &&
                             entry.HasMember("id") && entry.HasMember("name") &&
                             (!parentField || entry.HasMember(parentField));
        if (!shapeOk)
        {
            error = context + " must be an object with exactly the frozen entry members";
            return false;
        }
        if (!entry["id"].IsInt())
        {
            error = context + ".id must be an int";
            return false;
        }
        const auto id = entry["id"].GetInt();
        if (parentField && !entry[parentField].IsInt())
        {
            error = context + "." + parentField + " must be an int";
            return false;
        }
        if (!scalarString(entry["name"]))
        {
            error = context + ".name must be a scalar UTF-8 string";
            return false;
        }
        if (candidate.contains(id))
        {
            error = context + ".id duplicates an earlier id in the same domain";
            return false;
        }
        candidate.emplace(id, std::string(stringBytes(entry["name"])));
    }
    return true;
}
}  // namespace

bool DungeonTextStore::load(std::string_view path, std::string_view json, std::string& error)
{
    m_chapters.clear();
    m_copies.clear();
    m_stages.clear();
    m_loaded = false;
    error.clear();
    if (json.empty())
    {
        error = std::string(path) + " at byte 0: expected a complete JSON object";
        return false;
    }
    const auto nul = json.find('\0');
    if (nul != std::string_view::npos)
    {
        error = std::string(path) + " at byte " + std::to_string(nul) + ": raw NUL in JSON source";
        return false;
    }
    rapidjson::Document document;
    document.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseFullPrecisionFlag>(json.data(),
                                                                                              json.size());
    if (document.HasParseError())
    {
        error = std::string(path) + " at byte " + std::to_string(document.GetErrorOffset()) + ": " +
                rapidjson::GetParseError_En(document.GetParseError());
        return false;
    }
    if (!document.IsObject())
    {
        error = std::string(path) + " at byte 0: root must be an object";
        return false;
    }

    // 顶层恰好三个域；缺失、重复或未知成员都拒绝整份文件。
    const rapidjson::Value* domains[3] = {nullptr, nullptr, nullptr};
    for (const auto& member : document.GetObj())
    {
        const auto name = stringBytes(member.name);
        size_t slot = 0;
        if (name == "chapters")
            slot = 0;
        else if (name == "copies")
            slot = 1;
        else if (name == "stages")
            slot = 2;
        else
        {
            error = std::string(path) + " root member '" + std::string(name) + "' is not a frozen domain";
            return false;
        }
        if (domains[slot] != nullptr)
        {
            error = std::string(path) + " root member '" + std::string(name) + "' duplicates a domain";
            return false;
        }
        domains[slot] = &member.value;
    }
    static constexpr const char* kDomainNames[3] = {"chapters", "copies", "stages"};
    for (size_t slot = 0; slot < 3; ++slot)
    {
        if (domains[slot] == nullptr)
        {
            error = std::string(path) + " root member '" + kDomainNames[slot] + "' is missing";
            return false;
        }
    }

    // 先全部校验为候选数据，任一域失败都不提交，保持旧数据为空。
    std::map<std::int32_t, std::string> candidateChapters;
    std::map<std::int32_t, std::string> candidateCopies;
    std::map<std::int32_t, std::string> candidateStages;
    if (!collectDomain(*domains[0], std::string(path) + " " + kDomainNames[0], nullptr, candidateChapters, error) ||
        !collectDomain(*domains[1], std::string(path) + " " + kDomainNames[1], "chapterId", candidateCopies,
                       error) ||
        !collectDomain(*domains[2], std::string(path) + " " + kDomainNames[2], "copyId", candidateStages, error))
        return false;

    m_chapters = std::move(candidateChapters);
    m_copies    = std::move(candidateCopies);
    m_stages    = std::move(candidateStages);
    m_loaded    = true;
    return true;
}

bool DungeonTextStore::loaded() const noexcept
{
    return m_loaded;
}

std::optional<std::string_view> DungeonTextStore::findChapter(std::int32_t chapterId) const noexcept
{
    const auto found = m_chapters.find(chapterId);
    if (found == m_chapters.end())
        return std::nullopt;
    return std::string_view(found->second.data(), found->second.size());
}

std::optional<std::string_view> DungeonTextStore::findCopy(std::int32_t copyId) const noexcept
{
    const auto found = m_copies.find(copyId);
    if (found == m_copies.end())
        return std::nullopt;
    return std::string_view(found->second.data(), found->second.size());
}

std::optional<std::string_view> DungeonTextStore::findStage(std::int32_t stageId) const noexcept
{
    const auto found = m_stages.find(stageId);
    if (found == m_stages.end())
        return std::nullopt;
    return std::string_view(found->second.data(), found->second.size());
}
}  // namespace gameui
