#include "SkillPresentation.h"

#include "axmol.h"
#include "rapidjson/document.h"
#include "rapidjson/error/en.h"

#include <unordered_set>

namespace gameui::skill_presentation
{
namespace
{
constexpr auto kTextPath = "/UI/skill_text.json";

class SkillTextCache
{
public:
    SkillTextCache()
    {
        const auto text = ax::FileUtils::getInstance()->getStringFromFile(kTextPath);
        if (text.empty())
        {
            AXLOGE("SkillPresentation: cannot read {}", kTextPath);
            m_document.SetObject();
            return;
        }
        m_document.Parse<rapidjson::kParseValidateEncodingFlag>(text.data(), text.size());
        if (m_document.HasParseError())
        {
            AXLOGE("SkillPresentation: cannot parse {} at offset {}: {}", kTextPath,
                   m_document.GetErrorOffset(), rapidjson::GetParseError_En(m_document.GetParseError()));
            m_document.SetObject();
        }
        else if (!m_document.IsObject())
        {
            AXLOGE("SkillPresentation: expected an object in {}", kTextPath);
            m_document.SetObject();
        }
    }

    std::string text(int32_t leafId, const char* field, const char* errorText)
    {
        const auto key = std::to_string(leafId);
        const auto record = m_document.FindMember(key.c_str());
        if (record != m_document.MemberEnd() && record->value.IsObject())
        {
            const auto value = record->value.FindMember(field);
            if (value != record->value.MemberEnd() && value->value.IsString() && value->value.GetStringLength() > 0)
                return {value->value.GetString(), value->value.GetStringLength()};
        }
        if (m_reportedMissing.insert(leafId).second)
            AXLOGE("SkillPresentation: missing or invalid text for leaf {} in {}", leafId, kTextPath);
        return errorText;
    }

private:
    rapidjson::Document m_document;
    std::unordered_set<int32_t> m_reportedMissing;
};

SkillTextCache& cache()
{
    static SkillTextCache instance;
    return instance;
}
}  // namespace

std::string name(int32_t leafId)
{
    return cache().text(leafId, "name", "技能名称加载失败");
}

std::string description(int32_t leafId)
{
    return cache().text(leafId, "description", "技能说明加载失败，请检查资源是否完整。");
}
}  // namespace gameui::skill_presentation
