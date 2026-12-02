#include "mugen/sim/skill/SkillEntryKey.h"
#include "mugen/conf/ReflectedConfig.h"

namespace mugen::sim
{
// 按配置表顺序映射装配栏，避免把表下标当作槽位 id。
SkillEntryKey hotbarEntryKeyAtIndex(size_t index)
{
    const auto& slots = conf::Config::instance().table<conf::HotbarSlotConfig>();
    MG_ASSERT(index < slots.size());
    return hotbarEntryKey(slots[index].id);
}

// 只有装配栏按键依赖配置，固定动作直接映射到共享条目。
std::optional<SkillEntryKey> inputEntryKey(InputKey key)
{
    if (const auto index = hotbarIndex(key))
    {
        if (*index >= conf::Config::instance().table<conf::HotbarSlotConfig>().size())
            return std::nullopt;
        return hotbarEntryKeyAtIndex(*index);
    }
    if (key == InputKey::Attack)
        return basicActionKey(conf::EnumBasicAction::Attack);
    if (key == InputKey::Jump)
        return basicActionKey(conf::EnumBasicAction::Sprint);
    if (key == InputKey::Dodge)
        return basicActionKey(conf::EnumBasicAction::Dodge);
    if (key == InputKey::Crazy)
        return basicActionKey(conf::EnumBasicAction::Crazy);
    return std::nullopt;
}
}  // namespace mugen::sim
