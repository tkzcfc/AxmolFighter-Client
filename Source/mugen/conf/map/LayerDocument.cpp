#include "LayerDocument.h"

#include <string>

NS_MG_BEGIN

LayerDocument::LayerDocument(const std::vector<uint8_t>& data)
{
    const std::string json(reinterpret_cast<const char*>(data.data()), data.size());
    m_document.Parse(json.c_str(), json.size());
    if (m_document.HasParseError())
        return;

    if (!m_document.IsObject() || !m_document.HasMember("root"))
        return;
    const rapidjson::Value* root = &m_document["root"];
    if (!root->IsObject())
        return;
    m_root = root;
}

NS_MG_END
