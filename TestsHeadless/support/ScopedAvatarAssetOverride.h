#pragma once

#include "mugen/avatar/data/AvatarAssetCache.h"

#include <utility>

namespace mugen::test
{
// 单项测试替换；调用方保证预绑定时间轴活到替换析构之后，期间不重载缓存。
class ScopedAvatarAssetOverride
{
public:
    // 保留原节点的地址和绑定，不对传入动作图重新绑定。
    ScopedAvatarAssetOverride(AvatarAssetCache& cache, std::string path, MotionMap value)
        : m_cache(cache), m_path(std::move(path)), m_original(cache.m_archive.motionMaps.extract(m_path))
    {
        m_cache.m_archive.motionMaps.emplace(m_path, std::move(value));
    }

    // 只恢复该路径，其他资源和加载标记不变。
    ~ScopedAvatarAssetOverride()
    {
        m_cache.m_archive.motionMaps.erase(m_path);
        if (!m_original.empty())
            m_cache.m_archive.motionMaps.insert(std::move(m_original));
    }

    ScopedAvatarAssetOverride(const ScopedAvatarAssetOverride&) = delete;
    ScopedAvatarAssetOverride& operator=(const ScopedAvatarAssetOverride&) = delete;

    // 验证失败加载清空了全部资源，不向测试返回可变数据。
    static bool isEmpty(const AvatarAssetCache& cache)
    {
        return cache.m_archive.aniDatas.empty() && cache.m_archive.combatTimelines.empty() &&
               cache.m_archive.motionMaps.empty();
    }

private:
    // 替换期间必须存活的缓存。
    AvatarAssetCache& m_cache;
    // 唯一被替换的路径。
    std::string m_path;
    // 原节点保留原始对象地址与预绑定时间轴指针。
    std::map<std::string, MotionMap>::node_type m_original;
};
}
