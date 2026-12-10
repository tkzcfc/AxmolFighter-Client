#include "SceneNameTextStore.h"

#include "rapidjson/document.h"
#include "rapidjson/error/en.h"
#include "rapidjson/memorystream.h"

#include <algorithm>
#include <charconv>
#include <utility>

namespace gameui
{
namespace
{
constexpr std::string_view kSource = "/UI/scene_names.json";

std::string_view stringBytes(const rapidjson::Value& value)
{
    return {value.GetString(), value.GetStringLength()};
}

bool positiveKey(std::string_view key, std::int32_t& id)
{
    if (key.empty() || key.front() < '1' || key.front() > '9' ||
        !std::all_of(key.begin(), key.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
        return false;
    const auto parsed = std::from_chars(key.data(), key.data() + key.size(), id);
    return parsed.ec == std::errc{} && parsed.ptr == key.data() + key.size();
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
}  // namespace

bool SceneNameTextStore::load(std::string_view json, std::string& error)
{
    m_texts.clear();
    m_loaded = false;
    error.clear();
    if (json.empty())
    {
        error = std::string(kSource) + " at byte 0: expected a complete JSON object";
        return false;
    }
    const auto nul = json.find('\0');
    if (nul != std::string_view::npos)
    {
        error = std::string(kSource) + " at byte " + std::to_string(nul) + ": raw NUL in JSON source";
        return false;
    }
    rapidjson::Document document;
    document.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseFullPrecisionFlag>(json.data(),
                                                                                          json.size());
    if (document.HasParseError())
    {
        error = std::string(kSource) + " at byte " + std::to_string(document.GetErrorOffset()) + ": " +
                rapidjson::GetParseError_En(document.GetParseError());
        return false;
    }
    if (!document.IsObject())
    {
        error = std::string(kSource) + " at byte 0: root must be an object";
        return false;
    }

    std::map<std::int32_t, std::string> candidate;
    std::size_t memberIndex = 0;
    for (const auto& member : document.GetObj())
    {
        std::int32_t id = 0;
        if (!positiveKey(stringBytes(member.name), id))
        {
            error = std::string(kSource) + " member[" + std::to_string(memberIndex) +
                    "].key must be a canonical positive int32 decimal";
            return false;
        }
        const std::string context = std::string(kSource) + "[" + std::to_string(id) + "]";
        if (candidate.contains(id))
        {
            error = context + ".key duplicates a decoded name ID";
            return false;
        }
        if (!scalarString(member.value))
        {
            error = context + ".text must be a scalar UTF-8 string";
            return false;
        }
        candidate.emplace(id, std::string(stringBytes(member.value)));
        ++memberIndex;
    }
    m_texts = std::move(candidate);
    m_loaded = true;
    return true;
}

bool SceneNameTextStore::loaded() const noexcept
{
    return m_loaded;
}

std::optional<std::string_view> SceneNameTextStore::find(std::int32_t nameTextId) const noexcept
{
    const auto found = m_texts.find(nameTextId);
    if (found == m_texts.end())
        return std::nullopt;
    return std::string_view(found->second.data(), found->second.size());
}
}  // namespace gameui
