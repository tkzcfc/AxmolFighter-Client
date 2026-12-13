#pragma once

#include "mugen/core/MacroDefinition.h"
#include "rapidjson/document.h"

#include <cstdint>
#include <vector>

NS_MG_BEGIN

// 持有层文件的 JSON 存储，使根节点在调用方解析期间保持有效。
class LayerDocument
{
public:
    // 只解析字节并校验对象根；读取、诊断和字段规则由调用方负责。
    explicit LayerDocument(const std::vector<uint8_t>& data);

    const rapidjson::Document& document() const { return m_document; }
    const rapidjson::Value* root() const { return m_root; }

private:
    // 文档独占节点及字符串的存储。
    rapidjson::Document m_document;
    // 仅在解析成功且 root 为对象时指向文档内节点。
    const rapidjson::Value* m_root = nullptr;
};

NS_MG_END
