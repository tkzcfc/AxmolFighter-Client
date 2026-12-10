#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace gameui
{
// 独立拥有场景名称字节，不读取资源或推断名称所属场景。
class SceneNameTextStore
{
public:
    // 失败清空旧数据，成功空对象仍为已载入；文本不作裁剪或替换。
    bool load(std::string_view json, std::string& error);
    bool loaded() const noexcept;
    // 借用结果允许空字符串和嵌入 NUL，生命周期止于下一次载入、赋值、移动或销毁。
    std::optional<std::string_view> find(std::int32_t nameTextId) const noexcept;

private:
    // 与空表区分的载入状态。
    bool m_loaded = false;
    // 名称编号与独立拥有的原始 UTF-8 文本。
    std::map<std::int32_t, std::string> m_texts;
};
}  // namespace gameui
