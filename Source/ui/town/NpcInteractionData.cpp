#include "NpcInteractionData.h"

#include "rapidjson/document.h"
#include "rapidjson/error/en.h"
#include "rapidjson/memorystream.h"

#include <algorithm>
#include <charconv>
#include <initializer_list>
#include <unordered_set>
#include <utility>

namespace gameui
{
namespace
{

// These authored semantic codes are separate from FeatureId ordinals.
enum class NpcFunctionCode : int32_t
{
    Dress = 2,
    PetGroup = 7,
    SkillGroup = 21,
    Pet = 23,
    SkillMain = 32,
    SkillUpgrade = 33,
    Profession = 85,
    Weapon = 128,
};

std::optional<NpcFunctionCode> functionCode(int32_t sourceCode)
{
    switch (sourceCode)
    {
    case static_cast<int32_t>(NpcFunctionCode::Dress):
        return NpcFunctionCode::Dress;
    case static_cast<int32_t>(NpcFunctionCode::PetGroup):
        return NpcFunctionCode::PetGroup;
    case static_cast<int32_t>(NpcFunctionCode::SkillGroup):
        return NpcFunctionCode::SkillGroup;
    case static_cast<int32_t>(NpcFunctionCode::Pet):
        return NpcFunctionCode::Pet;
    case static_cast<int32_t>(NpcFunctionCode::SkillMain):
        return NpcFunctionCode::SkillMain;
    case static_cast<int32_t>(NpcFunctionCode::SkillUpgrade):
        return NpcFunctionCode::SkillUpgrade;
    case static_cast<int32_t>(NpcFunctionCode::Profession):
        return NpcFunctionCode::Profession;
    case static_cast<int32_t>(NpcFunctionCode::Weapon):
        return NpcFunctionCode::Weapon;
    }
    return std::nullopt;
}

std::optional<FeatureId> featureFor(NpcFunctionCode code)
{
    switch (code)
    {
    case NpcFunctionCode::Dress:
        return FeatureId::Dress;
    case NpcFunctionCode::Pet:
        return FeatureId::Pet;
    case NpcFunctionCode::SkillMain:
    case NpcFunctionCode::SkillUpgrade:
        return FeatureId::Skill;
    case NpcFunctionCode::Profession:
        return FeatureId::Profession;
    case NpcFunctionCode::Weapon:
        return FeatureId::Weapon;
    case NpcFunctionCode::PetGroup:
    case NpcFunctionCode::SkillGroup:
        return std::nullopt;
    }
    return std::nullopt;
}

bool parseDocument(std::string_view json, const char* source, rapidjson::Document& document, std::string& error)
{
    if (json.empty() || json.find('\0') != std::string_view::npos)
    {
        error = std::string(source) + " must contain a complete JSON document without raw NUL bytes";
        return false;
    }
    document.Parse<rapidjson::kParseValidateEncodingFlag>(json.data(), json.size());
    if (document.HasParseError())
    {
        error = std::string(source) + ": " + rapidjson::GetParseError_En(document.GetParseError()) +
                " at byte " + std::to_string(document.GetErrorOffset());
        return false;
    }
    return true;
}

std::string_view stringView(const rapidjson::Value& value)
{
    return {value.GetString(), value.GetStringLength()};
}

bool requireFields(const rapidjson::Value& object, std::initializer_list<std::string_view> fields,
                   const std::string& context, std::string& error)
{
    if (!object.IsObject() || object.MemberCount() != fields.size())
    {
        error = context + " must be an object containing exactly the required fields";
        return false;
    }
    for (const auto field : fields)
    {
        size_t count = 0;
        for (const auto& member : object.GetObject())
            count += stringView(member.name) == field;
        if (count != 1)
        {
            error = context + " must contain exactly one " + std::string(field) + " field";
            return false;
        }
    }
    return true;
}

bool positiveKey(std::string_view key, int32_t& id)
{
    if (key.empty() || key.front() < '1' || key.front() > '9' ||
        !std::all_of(key.begin(), key.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
        return false;
    const auto parsed = std::from_chars(key.data(), key.data() + key.size(), id);
    return parsed.ec == std::errc{} && parsed.ptr == key.data() + key.size();
}

bool validString(const rapidjson::Value& value)
{
    if (!value.IsString() || stringView(value).find('\0') != std::string_view::npos)
        return false;
    // Validate decoded escapes too: a standalone surrogate must not become invalid UTF-8 in storage.
    rapidjson::MemoryStream bytes(value.GetString(), value.GetStringLength());
    while (bytes.Tell() < value.GetStringLength())
    {
        unsigned codepoint = 0;
        if (!rapidjson::UTF8<>::Decode(bytes, &codepoint))
            return false;
    }
    return true;
}

bool parseTextTable(const rapidjson::Value& table, const char* name, std::map<int32_t, std::string>& texts,
                    std::string& error)
{
    if (!table.IsObject())
    {
        error = std::string("npc_text.") + name + " must be an object";
        return false;
    }
    for (const auto& member : table.GetObject())
    {
        int32_t id = 0;
        if (!positiveKey(stringView(member.name), id))
        {
            error = std::string("npc_text.") + name + " keys must be canonical positive int32 decimals";
            return false;
        }
        if (!validString(member.value))
        {
            error = std::string("npc_text.") + name + " values must be UTF-8 strings without NUL characters";
            return false;
        }
        if (!texts.emplace(id, std::string(stringView(member.value))).second)
        {
            error = std::string("npc_text.") + name + " contains a duplicate key";
            return false;
        }
    }
    return true;
}

bool parseFunctions(const rapidjson::Value& table, std::map<int32_t, NpcFunctionFacts>& functions,
                    std::string& error)
{
    if (!table.IsObject())
    {
        error = "npc_functions.functions must be an object";
        return false;
    }
    for (const auto& member : table.GetObject())
    {
        int32_t sourceCode = 0;
        if (!positiveKey(stringView(member.name), sourceCode))
        {
            error = "npc_functions keys must be canonical positive int32 decimals";
            return false;
        }
        const auto context = "npc_functions.functions[" + std::to_string(sourceCode) + "]";
        const auto& row = member.value;
        if (!requireFields(row, {"name", "openLevel", "subsystems"}, context, error))
            return false;
        if (!validString(row["name"]))
        {
            error = context + ".name must be a UTF-8 string without NUL characters";
            return false;
        }
        if (!row["openLevel"].IsInt() || row["openLevel"].GetInt() < 0)
        {
            error = context + ".openLevel must be a nonnegative int32 integer";
            return false;
        }
        if (!row["subsystems"].IsArray())
        {
            error = context + ".subsystems must be an array of int32 integers";
            return false;
        }
        NpcFunctionFacts facts;
        facts.sourceCode = sourceCode;
        facts.name = std::string(stringView(row["name"]));
        facts.openLevel = row["openLevel"].GetInt();
        for (const auto& subsystem : row["subsystems"].GetArray())
        {
            if (!subsystem.IsInt())
            {
                error = context + ".subsystems must contain only int32 integers";
                return false;
            }
            facts.subsystems.push_back(subsystem.GetInt());
        }
        if (!functions.emplace(sourceCode, std::move(facts)).second)
        {
            error = "npc_functions contains a duplicate function key";
            return false;
        }
    }
    return true;
}

bool whitespace(uint32_t codepoint)
{
    // Unicode White_Space includes the ideographic spaces used for intentionally blank labels.
    return (codepoint >= 0x09 && codepoint <= 0x0d) || codepoint == 0x20 || codepoint == 0x85 ||
           codepoint == 0xa0 || codepoint == 0x1680 || (codepoint >= 0x2000 && codepoint <= 0x200a) ||
           codepoint == 0x2028 || codepoint == 0x2029 || codepoint == 0x202f || codepoint == 0x205f ||
           codepoint == 0x3000;
}

std::optional<std::string_view> resolvedText(std::string_view text)
{
    // All stored strings have already passed UTF-8 validation; keep meaningful text byte-for-byte.
    rapidjson::MemoryStream bytes(text.data(), text.size());
    while (bytes.Tell() < text.size())
    {
        unsigned codepoint = 0;
        (void)rapidjson::UTF8<>::Decode(bytes, &codepoint);
        if (!whitespace(codepoint))
            return text;
    }
    return std::nullopt;
}

std::optional<std::string_view> findText(const std::map<int32_t, std::string>& table, int32_t id)
{
    const auto found = table.find(id);
    return found == table.end() ? std::nullopt : resolvedText(found->second);
}

}  // namespace

bool NpcInteractionData::load(std::string_view textJson, std::string_view functionsJson, std::string& error)
{
    *this = {};
    error.clear();
    rapidjson::Document text;
    rapidjson::Document functions;
    if (!parseDocument(textJson, "npc_text.json", text, error) ||
        !parseDocument(functionsJson, "npc_functions.json", functions, error) ||
        !requireFields(text, {"names", "speech", "chat"}, "npc_text", error) ||
        !requireFields(functions, {"functions"}, "npc_functions", error))
        return false;

    NpcInteractionData next;
    if (!parseTextTable(text["names"], "names", next.m_names, error) ||
        !parseTextTable(text["speech"], "speech", next.m_speech, error) ||
        !parseTextTable(text["chat"], "chat", next.m_chat, error) ||
        !parseFunctions(functions["functions"], next.m_functions, error))
        return false;
    next.m_loaded = true;
    *this = std::move(next);
    return true;
}

std::optional<std::string_view> NpcInteractionData::name(int32_t npcId) const
{
    return findText(m_names, npcId);
}

std::optional<std::string_view> NpcInteractionData::speech(int32_t textId) const
{
    return findText(m_speech, textId);
}

std::optional<std::string_view> NpcInteractionData::chat(int32_t textContentId) const
{
    return findText(m_chat, textContentId);
}

const NpcFunctionFacts* NpcInteractionData::functionFacts(int32_t sourceCode) const
{
    const auto found = m_functions.find(sourceCode);
    return found == m_functions.end() ? nullptr : &found->second;
}

NpcFunctionResolution NpcInteractionData::resolve(std::span<const int32_t> systemId, int32_t roleLevel) const
{
    NpcFunctionResolution result;
    if (systemId.empty())
        return result;
    result.resolvedSourceCode = systemId.front();
    if (systemId.size() != 1)
    {
        result.status = NpcFunctionStatus::UnsupportedArguments;
        return result;
    }
    if (systemId.front() == 0)
        return result;
    if (systemId.front() < 0 || roleLevel < 0)
    {
        result.status = NpcFunctionStatus::MalformedFunction;
        return result;
    }
    if (!m_loaded)
    {
        result.status = NpcFunctionStatus::DataUnavailable;
        return result;
    }

    std::unordered_set<int32_t> visited;
    while (true)
    {
        result.label.reset();
        if (!visited.insert(result.resolvedSourceCode).second)
        {
            result.status = NpcFunctionStatus::MalformedFunction;
            return result;
        }
        const auto* facts = functionFacts(result.resolvedSourceCode);
        if (!facts)
        {
            result.status = NpcFunctionStatus::UnknownFunction;
            return result;
        }
        result.label = resolvedText(facts->name);
        const auto code = functionCode(facts->sourceCode);
        if (!code)
        {
            result.status = NpcFunctionStatus::UnsupportedFunction;
            result.requiredLevel = facts->openLevel;
            return result;
        }
        // Signed facts are retained as authored, but a negative route is never actionable.
        if (std::any_of(facts->subsystems.begin(), facts->subsystems.end(), [](int32_t id) { return id < 0; }))
        {
            result.status = NpcFunctionStatus::MalformedFunction;
            return result;
        }
        const auto child = std::find_if(facts->subsystems.begin(), facts->subsystems.end(),
                                        [](int32_t id) { return id > 0; });
        if (child != facts->subsystems.end())
        {
            // The leaf gate is authoritative, even when the group has a different open level.
            result.resolvedSourceCode = *child;
            continue;
        }
        result.feature = featureFor(*code);
        if (!result.feature)
        {
            // A group without a positive child cannot fall back to an arbitrary screen.
            result.status = NpcFunctionStatus::MalformedFunction;
            return result;
        }
        result.requiredLevel = facts->openLevel;
        if (facts->openLevel == 0)
            result.status = NpcFunctionStatus::Disabled;
        else if (roleLevel < facts->openLevel)
            result.status = NpcFunctionStatus::Locked;
        else
            result.status = NpcFunctionStatus::Ready;
        return result;
    }
}

}  // namespace gameui
