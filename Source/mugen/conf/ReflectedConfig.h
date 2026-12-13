#pragma once

#include "ConfigFormat.h"

#include <array>

namespace mugen::conf
{
// 指定配置行类型的查找键策略。
template <class T>
struct ConfigTablePolicy;

#define MG_CONFIG_POLICY(kind, Type, Key) \
    template <>                           \
    struct ConfigTablePolicy<Type>        \
    {                                     \
        using Policy = Key;               \
    };
MG_CONFIG_TABLES(MG_CONFIG_POLICY)
#undef MG_CONFIG_POLICY

// 根据表策略推导配置行的查找键类型。
template <class T>
using ConfigKey = std::conditional_t<std::is_same_v<typename ConfigTablePolicy<T>::Policy, KeyByProfileAndLevel>,
                                     AttributeCurveKey,
                                     std::conditional_t<
                                         std::is_same_v<typename ConfigTablePolicy<T>::Policy, KeyByIdAndOccupation>,
                                         std::pair<int32_t, int32_t>, int32_t>>;

// 运行时已加载配置表的只读查询入口。
class Config
{
public:
    // 返回进程共享的配置实例。
    static Config& instance();

    // 从文件读取并验证配置归档。
    bool load(const std::string& path);
    // 从内存字节读取并验证配置归档；失败保留旧状态及行借用，成功使旧借用失效。
    bool loadBytes(std::vector<uint8_t> bytes);
    bool loaded() const { return m_loaded; }

    // 按表策略查找行，缺失时返回空指针。
    template <class T>
    const T* find(ConfigKey<T> key) const
    {
        const auto& rows = table<T>();
        using Policy     = typename ConfigTablePolicy<T>::Policy;
        if constexpr (std::is_same_v<Policy, KeyByOrdinal>)
        {
            // Ordinals retain the source Lua array's one-based identity.
            return key > 0 && static_cast<size_t>(key) <= rows.size() ? &rows[static_cast<size_t>(key - 1)] : nullptr;
        }
        else
        {
            const auto it =
                std::lower_bound(rows.begin(), rows.end(), key,
                                 [](const T& row, const ConfigKey<T>& value) { return Policy::get(row) < value; });
            return it != rows.end() && Policy::get(*it) == key ? &*it : nullptr;
        }
    }

    // 按表策略取得必需行，缺失时记录并断言。
    template <class T>
    const T& get(ConfigKey<T> key) const
    {
        const T* value = find<T>(key);
        if (!value)
        {
            if constexpr (std::is_same_v<ConfigKey<T>, AttributeCurveKey>)
                MG_LOG_E("Config row not found: type={} key=({}, {})", T::kMgTypeName,
                         key.profileId.value(), key.level.value());
            else if constexpr (std::is_same_v<ConfigKey<T>, std::pair<int32_t, int32_t>>)
                MG_LOG_E("Config row not found: type={} key=({}, {})", T::kMgTypeName, key.first, key.second);
            else
                MG_LOG_E("Config row not found: type={} key={}", T::kMgTypeName, key);
        }
        MG_ASSERT(value);
        return *value;
    }

    // 为 id 表提供语义明确的可空查找。
    template <class T>
        requires std::is_same_v<typename ConfigTablePolicy<T>::Policy, KeyById>
    const T* findById(decltype(T::id) id) const
    {
        return find<T>(static_cast<int32_t>(id));
    }

    // 为 id 表提供语义明确的必需查找。
    template <class T>
        requires std::is_same_v<typename ConfigTablePolicy<T>::Policy, KeyById>
    const T& getById(decltype(T::id) id) const
    {
        return get<T>(static_cast<int32_t>(id));
    }

    // 返回指定类型的完整配置行列表。
    template <class T>
    const std::vector<T>& table() const;

    // 返回承担该受击保护角色的 Buff id。role 不能为 None。
    int32_t hitProtectBuffId(battle::HitProtectRole role) const;

    // 返回承担该随机掉落角色的物品 id。role 不能为 None。
    int32_t goodsDropId(GoodsDropRole role) const;

private:
    // HitProtectRole 数值下标的槽数（None 占 0 号槽，不使用）。
    static constexpr size_t kHitProtectRoleSlots = static_cast<size_t>(battle::HitProtectRole::Wake) + 1;
    // GoodsDropRole 数值下标的槽数（None 占 0 号槽，不使用）。
    static constexpr size_t kGoodsDropRoleSlots = static_cast<size_t>(GoodsDropRole::EpPotion) + 1;

    // 填充候选受击保护索引，不发布；某角色缺失或重复时返回 false。
    static bool buildHitProtectIndex(const ConfigArchive& archive,
                                     std::array<int32_t, kHitProtectRoleSlots>& ids);
    // 填充候选随机掉落索引，不发布；某角色缺失或重复时返回 false。
    static bool buildGoodsDropIndex(const ConfigArchive& archive,
                                    std::array<int32_t, kGoodsDropRoleSlots>& ids);

    // 已通过验证的配置归档。
    ConfigArchive m_archive;
    // 受击保护角色到 Buff id 的只读索引，加载时建立一次；0 表示未建立。
    std::array<int32_t, kHitProtectRoleSlots> m_hitProtectBuffIds{};
    // 随机掉落角色到物品 id 的只读索引，加载时建立一次；0 表示未建立。
    std::array<int32_t, kGoodsDropRoleSlots> m_goodsDropIds{};
    // 归档是否已成功加载。
    bool m_loaded = false;
};

#define MG_CONFIG_TABLE_ACCESSOR(kind, Type, Key)               \
    template <>                                                 \
    inline const std::vector<Type>& Config::table<Type>() const \
    {                                                           \
        return m_archive.kind;                                  \
    }
MG_CONFIG_TABLES(MG_CONFIG_TABLE_ACCESSOR)
#undef MG_CONFIG_TABLE_ACCESSOR
}  // namespace mugen::conf
