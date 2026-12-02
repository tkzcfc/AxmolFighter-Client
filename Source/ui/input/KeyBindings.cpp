#include "ui/input/KeyBindings.h"

#include <algorithm>
#include <iterator>
#include <string_view>
#include <utility>

namespace gameui
{
namespace
{
using Key = ax::EventKeyboard::KeyCode;

// 持久化名字不随引擎枚举数值变化；别名统一为同一个物理键。
constexpr std::pair<std::string_view, Key> kPhysicalKeys[] = {
#define KEY_NAME(name) {#name, Key::name},
#include "ui/input/KeyNames.inc"
#undef KEY_NAME
};

constexpr const char* kStorageKey = "input.keyBindings";

// 只接受已经通过纯数据层校验的整套键位。
std::map<Key, BoundInput> runtimeBindings(const NamedKeyBindings& names)
{
    std::map<Key, BoundInput> bindings;
    for (const auto& [name, code] : kPhysicalKeys)
        if (const auto it = names.find(name); it != names.end())
            bindings.emplace(code, it->second);
    return bindings;
}
}  // namespace

KeyBindings KeyBindings::defaults()
{
    KeyBindings bindings;
    bindings.m_bindings = runtimeBindings(defaultKeyBindings());
    return bindings;
}

bool KeyBindings::save() const
{
    NamedKeyBindings names;
    for (const auto& [code, input] : m_bindings)
    {
        const auto physical = std::find_if(std::begin(kPhysicalKeys), std::end(kPhysicalKeys),
                                          [code](const auto& entry) { return entry.second == code; });
        if (physical == std::end(kPhysicalKeys))
        {
            AXLOGE("KeyBindings: cannot save unknown physical key code {}", static_cast<int>(code));
            return false;
        }
        names.emplace(physical->first, input);
    }
    std::string error;
    const auto text = serializeKeyBindings(names, error);
    if (!text)
    {
        AXLOGE("KeyBindings: cannot save bindings: {}", error);
        return false;
    }
    auto* storage = ax::UserDefault::getInstance();
    storage->setStringForKey(kStorageKey, *text);
    storage->flush();
    return true;
}

bool KeyBindings::load()
{
    // 缺少存储与损坏的空串分开处理；默认值也经过同一解析与校验路径。
    std::string error;
    const auto defaultText = serializeKeyBindings(defaultKeyBindings(), error);
    const auto text        = ax::UserDefault::getInstance()->getStringForKey(kStorageKey, *defaultText);
    auto result            = parseKeyBindings(text);
    if (!result.error.empty())
    {
        AXLOGE("KeyBindings: rejected saved binding set: {}; resetting the entire set to defaults", result.error);
        resetToDefault();
        return false;
    }
    m_bindings = runtimeBindings(result.bindings);
    return true;
}

void KeyBindings::resetToDefault()
{
    *this = defaults();
    save();
}

std::optional<BoundInput> KeyBindings::find(ax::EventKeyboard::KeyCode code) const
{
    const auto it = m_bindings.find(code);
    if (it == m_bindings.end())
        return std::nullopt;
    return it->second;
}

void KeyBindings::apply(mugen::sim::InputSampler& sampler, ax::EventKeyboard::KeyCode code, bool down) const
{
    const auto bound = find(code);
    if (!bound)
        return;
    const auto physicalId = static_cast<uint32_t>(code);
    if (bound->isDirection)
        sampler.setDirectionKey(bound->direction, down, mugen::sim::InputSource::Keyboard, physicalId);
    else
        sampler.setKey(bound->key, down, mugen::sim::InputSource::Keyboard, physicalId);
}
}  // namespace gameui
