#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <variant>

namespace gameui
{
// 已物化的单条战斗提示；文本来源与提示编号属于不同的键空间。
struct FightTipTextRecord
{
    // 原始内容文本编号，仅保留来源身份，不触发另一张表的查询。
    std::int32_t textContentId;
    // 原样拥有解码后的 UTF-8 字节，允许嵌入 NUL。
    std::string text;
    // 作者给出的提示类型，不在存储层推断显示支持。
    std::int32_t type;
    // 有符号优先级。
    std::int32_t priority;
    // 有限 binary64 时间；存储层不解释为某种动画时长。
    double time;
    // 正值为作者后继 ID，可因源文案缺失而未物化，由实际消费方诊断；非正值为终止元数据。
    std::int32_t nextTips;
    // 整数零表示无图片；字符串保留作者给出的原始内容。
    std::variant<std::int32_t, std::string> image;
};

// 只拥有已验证的战斗提示数据，不读取文件或驱动表现。
class FightTipTextStore
{
public:
    // 任意载入尝试都会清空旧数据；只有完整文档通过验证后才可查询。
    bool load(std::string_view json, std::string& error);
    bool loaded() const noexcept;
    // 借用结果仅在下一次载入、赋值、移动或销毁之前有效。
    const FightTipTextRecord* find(std::int32_t fightTipsId) const noexcept;

private:
    // 成功载入空对象也属于已载入状态。
    bool m_loaded = false;
    // 编号与提示行由本实例独立拥有。
    std::map<std::int32_t, FightTipTextRecord> m_records;
};
}  // namespace gameui
