#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace gameui
{
// 内容文本键空间的独立存储，不执行占位符格式化或其它域的回退。
class ContentTextStore
{
public:
    // 每次尝试清空旧状态；完整裸对象通过验证后才提交数据。
    bool load(std::string_view json, std::string& error);
    bool loaded() const noexcept;
    // 借用结果保留完整长度，至下一次载入、赋值、移动或销毁为止。
    std::optional<std::string_view> find(std::int32_t contentTextId) const noexcept;

private:
    // 成功的空表与尚未载入、失败状态分别表示。
    bool m_loaded = false;
    // 编号与包含嵌入控制字节的原样文本。
    std::map<std::int32_t, std::string> m_texts;
};
}  // namespace gameui
