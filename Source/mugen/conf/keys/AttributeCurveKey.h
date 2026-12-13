#pragma once

#include <compare>
#include <cstdint>

namespace mugen::conf
{
// 属性曲线身份，不与等级或源行身份互换。
class AttributeProfileId
{
public:
    // 在配置读取边界显式接收原始有符号值。
    explicit constexpr AttributeProfileId(int32_t value) : m_value(value) {}
    // 仅在读取边界取出原始身份值。
    constexpr int32_t value() const { return m_value; }
    // 同域身份按原始有符号值排序。
    constexpr auto operator<=>(const AttributeProfileId&) const = default;

private:
    // 保留配置接受的全部有符号身份值。
    int32_t m_value;
};

// 属性曲线采样等级，零级及负值保持原有查询含义。
class AttributeLevel
{
public:
    // 等级校验仍由各调用边界负责。
    explicit constexpr AttributeLevel(int32_t value) : m_value(value) {}
    // 保留调用方原有的等级数值。
    constexpr int32_t value() const { return m_value; }
    // 同域等级按原始有符号值排序。
    constexpr auto operator<=>(const AttributeLevel&) const = default;

private:
    // 不在查询键中截断或归一化等级。
    int32_t m_value;
};

// 先按曲线身份，再按等级排序；字段次序就是表的查找次序。
struct AttributeCurveKey
{
    // 属性曲线身份。
    AttributeProfileId profileId;
    // 曲线内采样等级。
    AttributeLevel level;

    // 与配置表按曲线身份、等级的排序一致。
    constexpr auto operator<=>(const AttributeCurveKey&) const = default;
};
}  // namespace mugen::conf
