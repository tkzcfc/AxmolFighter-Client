#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace gameui
{
// 副本入口名称文本：chapters/copies/stages 三个域的独立存储。
// 载入语义与 SceneNameTextStore 一致：任一条目或整体形状非法即整文件拒绝，不保留旧数据；
// 文件路径由调用方提供，本类不做任何 IO。find 只按各域 id 命中，
// 缺失名称由调用方走「副本数据不可用」，禁止用 nameId 数字顶替。
class DungeonTextStore
{
public:
    // path 仅用于错误上下文，json 为调用方读到的文件原始字节；失败清空旧数据，成功空对象仍为已载入。
    bool load(std::string_view path, std::string_view json, std::string& error);
    bool loaded() const noexcept;
    // 借用结果允许空字符串与嵌入控制字节，生命周期止于下一次载入、赋值、移动或销毁。
    std::optional<std::string_view> findChapter(std::int32_t chapterId) const noexcept;
    // 同上，键为 copy.id。
    std::optional<std::string_view> findCopy(std::int32_t copyId) const noexcept;
    // 同上，键为 stage.id。
    std::optional<std::string_view> findStage(std::int32_t stageId) const noexcept;

private:
    // 与空表区分的载入状态。
    bool m_loaded = false;
    // 章节 id 与独立拥有的原始 UTF-8 名称。
    std::map<std::int32_t, std::string> m_chapters;
    // 副本 id 与名称。
    std::map<std::int32_t, std::string> m_copies;
    // 关卡 id 与名称。
    std::map<std::int32_t, std::string> m_stages;
};
}  // namespace gameui
