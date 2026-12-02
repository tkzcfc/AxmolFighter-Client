#pragma once

#include <utility>

namespace mugen::test
{
// 测试临时覆盖配置行；断言提前退出时也恢复原值，不能跨越表的增删操作。
template <class T>
class ScopedConfigOverride
{
public:
    explicit ScopedConfigOverride(const T& value) : m_value(const_cast<T&>(value)), m_saved(value) {}
    ~ScopedConfigOverride() { m_value = std::move(m_saved); }
    ScopedConfigOverride(const ScopedConfigOverride&) = delete;
    ScopedConfigOverride& operator=(const ScopedConfigOverride&) = delete;

    T& value() { return m_value; }

private:
    // 本作用域借用的配置行。
    T& m_value;
    // 退出作用域时恢复的完整行。
    T m_saved;
};
}  // namespace mugen::test
