#pragma once

#include "AvatarAssetArchive.h"

NS_MG_BEGIN

namespace test
{
// 测试仅临时替换单个动作图，不向运行时开放可变归档。
class ScopedAvatarAssetOverride;
}

// 缓存动作图与战斗时间轴资源的进程只读数据。
class AvatarAssetCache
{
public:
    // 返回进程共享的资源缓存实例。
    static AvatarAssetCache* getInstance();
    // 销毁进程共享的资源缓存实例。
    static void destroy();

    // 清空全部已缓存资源和加载状态。
    void clear();
    // 从 VFS 加载归档数据，路径必须是虚拟路径（例如 /mugen/config/avatar.bin）。
    bool load(const std::string& path);
    // 返回归档是否已成功加载。
    bool isLoaded() const;

    // 按路径查询帧动画、战斗时间轴和动作图。
    const AniData* getAniData(const std::string& path) const;
    const CombatTimeline* getCombatTimeline(const std::string& path) const;
    const MotionMap* getMotionMap(const std::string& path) const;

private:
    friend class test::ScopedAvatarAssetOverride;

    // 在路径键映射中查找资源。
    template <typename T>
    const T* findByPath(const std::map<std::string, T>& map, const std::string& path) const;
    // 将动作图片段绑定到对应战斗时间轴。
    bool bindTimelines();

    // 持有查询返回对象及已绑定时间轴的完整存储。
    AvatarAssetArchive m_archive;
    // 当前缓存是否包含有效归档数据。
    bool m_isLoaded = false;
};

NS_MG_END
