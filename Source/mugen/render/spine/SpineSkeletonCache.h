#pragma once

#include "mugen/render/spine/MgSkeletonData.h"

#ifdef RUNTIME_IN_AXMOL

#    include <functional>
#    include <memory>
#    include <string>
#    include <unordered_map>
#    include <vector>

NS_MG_BEGIN

// Spine 骨架数据共享缓存：缓存的数据均为 shared（只读），可换装的身体数据为 exclusive，不进本缓存。
// key = 骨架路径 + 规范化后的 atlas 列表（为空取骨架同名 .atlas）+ scale
class SpineSkeletonCache
{
public:
    using LoadCallback = std::function<void(MgSkeletonDataPtr)>;

    static SpineSkeletonCache* getInstance();
    static void destroy();

    // 同步获取；未缓存则立即加载
    MgSkeletonDataPtr getOrCreate(std::string_view skeletonFile,
                                  const std::vector<std::string>& atlasFiles = {},
                                  float scale                                = 1.0f);
    MgSkeletonDataPtr getOrCreate(int32_t resSpineId);

    // 异步获取；同一 key 的在途请求合并，回调在主线程
    void loadAsync(std::string_view skeletonFile,
                   const std::vector<std::string>& atlasFiles,
                   float scale,
                   LoadCallback onDone);
    void loadAsync(int32_t resSpineId, LoadCallback onDone);

    void clear();
    // 释放只被缓存引用的骨架，并在 TextureCache 仅剩自身引用时移除对应 atlas 页
    void purgeUnused();

private:
    friend class MgSpineLoadPipeline;

    // 关闭解析会话时撤销旧代等待者，不创建缓存，也不触碰纹理和已完成的条目。
    static void cancelPending();

    SpineSkeletonCache();
    ~SpineSkeletonCache();

    SpineSkeletonCache(const SpineSkeletonCache&)            = delete;
    SpineSkeletonCache& operator=(const SpineSkeletonCache&) = delete;

    static std::string makeKey(std::string_view skeletonFile, const std::vector<std::string>& atlasFiles, float scale);

    // 共享缓存项：骨架数据及其 atlas 页贴图路径（供 purgeUnused 精确释放 TextureCache）。
    struct CacheEntry
    {
        // 只读共享骨架数据。
        MgSkeletonDataPtr data;
        // atlas 引用的贴图路径，与 TextureCache 的 key 一致。
        std::vector<std::string> texturePaths;
    };

    // 写入缓存并记录 atlas 贴图路径。
    void store(const std::string& key, MgSkeletonDataPtr data, const std::vector<std::string>& atlases);
    // 释放已无外部引用的 atlas 页；仅当 TextureCache 自己还持有时才 removeTextureForKey。
    static void releaseOrphanTextures(const std::vector<std::string>& texturePaths);

    // 骨架数据缓存
    std::unordered_map<std::string, CacheEntry> m_map;
    // 在途异步请求的回调队列
    std::unordered_map<std::string, std::vector<LoadCallback>> m_pending;
    // 当前等待队列的令牌，关闭会话或销毁缓存均使已取出的回调失效。
    std::shared_ptr<char> m_pendingToken;

    static SpineSkeletonCache* s_instance;
};

NS_MG_END

#endif
