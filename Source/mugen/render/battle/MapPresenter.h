#pragma once

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/render/VirtualCamera.h"

#    include <memory>
#    include <string>
#    include <utility>

NS_MG_BEGIN

class MapPresenter
{
public:
    // world 是随镜头平移/缩放的容器：地图 ParallaxNode 与顶层 overlay 都挂在它下面
    explicit MapPresenter(ax::Node& world) : m_world(world) {}

    // 离线装配完成、尚未挂入 world 的地图。析构释放未发布资源。
    class Prepared
    {
    public:
        Prepared() noexcept = default;
        Prepared(Prepared&& other) noexcept { *this = std::move(other); }
        Prepared& operator=(Prepared&& other) noexcept;
        ~Prepared();
        Prepared(const Prepared&)            = delete;
        Prepared& operator=(const Prepared&) = delete;

        // 节点、entity、成功元数据与相机均已暂存。
        explicit operator bool() const noexcept { return m_map != nullptr; }
        bool readFailed() const noexcept { return m_readFailed; }
        const std::string& mapKey() const { return m_mapKey; }
        int32_t soundId() const { return m_soundId; }
        // 仅在布尔值为真时有效；发布前不挂在 world 下。
        ax::Node& entityLayer() const { return *m_entityLayer; }
        VirtualCamera* camera() const { return m_camera.get(); }

    private:
        friend class MapPresenter;
        // 仅文件读取失败允许显式重试，格式与层结构错误不能靠重建修复。
        bool m_readFailed = false;
        ax::ParallaxNode* m_map         = nullptr;
        ax::Node* m_entityLayer         = nullptr;
        std::unique_ptr<VirtualCamera> m_camera;
        std::string m_mapKey;
        ax::Size m_mapSize;
        // 仅随成功地图元数据发布，预加载不触发音频。
        int32_t m_soundId = 0;
    };

    // 同步离线装配节点、entity、独立读取的元数据与相机；失败返回空句柄并保留已发布状态。
    Prepared prepare(const std::string& mapKey);
    // 把有效句柄挂入 world 并绑定相机；空句柄为 no-op。成功的零尺寸仍发布。
    void publish(Prepared prepared);
    // 已发布同键为 no-op；空键清除已发布；否则 prepare 成功后立即 publish。
    void load(const std::string& mapKey);
    // 地图树是加载键的唯一拥有者，房间入口身份由上层另行核对。
    const std::string& loadedKey() const { return m_mapKey; }
    int32_t soundId() const { return m_soundId; }
    // 不重载背景，重新建立视口、地图边界和相机状态。
    void resetCamera();
    void update(float delta);
    void addNode(ax::Node& node) { m_world.addChild(&node); }
    VirtualCamera* camera() const { return m_camera.get(); }
    // 已发布地图的 entity 层；仅在已发布非空地图时有效。
    ax::Node& entityLayer() const { return *m_entityLayer; }
    // 按层名取地图子层；不存在时返回空。
    ax::Node* layer(const std::string& name) const;

private:
    void clearPublished();
    void bindCamera(std::unique_ptr<VirtualCamera> camera);

    ax::Node& m_world;
    ax::ParallaxNode* m_map = nullptr;
    ax::Node* m_entityLayer = nullptr;
    std::unique_ptr<VirtualCamera> m_camera;
    std::string m_mapKey;
    // 由当前地图解析得到，供同图重入恢复相机边界。
    ax::Size m_mapSize;
    // 当前已发布地图的背景音乐；零表示静音地图。
    int32_t m_soundId = 0;
};

NS_MG_END

#endif
