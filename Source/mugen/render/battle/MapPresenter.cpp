#include "MapPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/conf/LayerLoader.h"
#    include "mugen/core/io/FileUtils.h"
#    include "mugen/render/LayerRuntimeLoader.h"
#    include "vfs/VirtualFileSystem.h"

#    include <utility>

NS_MG_BEGIN

MapPresenter::Prepared& MapPresenter::Prepared::operator=(Prepared&& other) noexcept
{
    if (this == &other)
        return *this;
    if (m_map)
        m_map->release();
    m_readFailed  = std::exchange(other.m_readFailed, false);
    m_map         = other.m_map;
    m_entityLayer = other.m_entityLayer;
    m_camera      = std::move(other.m_camera);
    m_mapKey      = std::move(other.m_mapKey);
    m_mapSize     = other.m_mapSize;
    m_soundId     = std::exchange(other.m_soundId, 0);
    other.m_map         = nullptr;
    other.m_entityLayer = nullptr;
    other.m_mapKey.clear();
    other.m_mapSize     = {};
    return *this;
}

MapPresenter::Prepared::~Prepared()
{
    if (m_map)
        m_map->release();
}

void MapPresenter::clearPublished()
{
    if (m_map)
        m_map->removeFromParent();
    m_map         = nullptr;
    m_entityLayer = nullptr;
    m_camera.reset();
    m_mapSize = {};
    m_soundId = 0;
    m_mapKey.clear();
}

void MapPresenter::bindCamera(std::unique_ptr<VirtualCamera> camera)
{
    m_camera = std::move(camera);
    m_camera->setCall([world = &m_world](float x, float y, float zoom) {
        world->setPosition(x, y);
        world->setScale(zoom);
    });
}

MapPresenter::Prepared MapPresenter::prepare(const std::string& mapKey)
{
    Prepared prepared;
    if (mapKey.empty())
        return prepared;

    const std::string path = mapKey.ends_with(".layer") ? mapKey : "/mugen/map/" + mapKey + ".layer";
    // 元数据读取能区分 IO 与无效文档，节点工厂只返回空指针。
    const auto metadata = LayerLoader::load(path);
    if (metadata.status != LayerLoadStatus::Success)
    {
        // ReadFailure 也包含已知空文件，空文档需要修复资源。
        prepared.m_readFailed = metadata.status == LayerLoadStatus::ReadFailure && io::vfs()->fileSize(path) != 0;
        MG_LOG_E("MapPresenter: failed to read map metadata '{}'", path);
        return prepared;
    }
    auto* stagedMap        = LayerRuntimeLoader::loadNode(path);
    if (!stagedMap)
    {
        MG_LOG_E("MapPresenter: failed to construct map node '{}'", path);
        return prepared;
    }
    stagedMap->retain();

    ax::Node* stagedEntity = LayerRuntimeLoader::findLayer(*stagedMap, "entity");
    if (!stagedEntity)
    {
        MG_LOG_E("MapPresenter: map '{}' has no entity layer", path);
        stagedMap->release();
        return prepared;
    }

    ax::Size stagedSize;
    if (metadata.size.x > 0 && metadata.size.y > 0)
        stagedSize = {static_cast<float>(metadata.size.x), static_cast<float>(metadata.size.y)};
    else
        MG_LOG_E("MapPresenter: map '{}' has no size, camera cannot scroll", path);

    auto stagedCamera = VirtualCamera::create();
    stagedCamera->setViewPortSize(ax::Director::getInstance()->getVisibleSize());
    stagedCamera->setRegion(stagedSize);

    prepared.m_map         = stagedMap;
    prepared.m_entityLayer = stagedEntity;
    prepared.m_camera      = std::move(stagedCamera);
    prepared.m_mapKey      = mapKey;
    prepared.m_mapSize     = stagedSize;
    prepared.m_soundId     = metadata.soundId;
    return prepared;
}

void MapPresenter::publish(Prepared prepared)
{
    if (!prepared)
        return;

    if (m_map)
        m_map->removeFromParent();
    m_world.addChild(prepared.m_map, 0);
    m_map         = prepared.m_map;
    m_entityLayer = prepared.m_entityLayer;
    m_mapSize     = prepared.m_mapSize;
    m_soundId     = prepared.m_soundId;
    m_mapKey      = std::move(prepared.m_mapKey);
    bindCamera(std::move(prepared.m_camera));
    prepared.m_map->release();
    prepared.m_map         = nullptr;
    prepared.m_entityLayer = nullptr;
}

void MapPresenter::load(const std::string& mapKey)
{
    if (m_mapKey == mapKey)
        return;
    if (mapKey.empty())
    {
        clearPublished();
        return;
    }
    publish(prepare(mapKey));
}

void MapPresenter::resetCamera()
{
    m_camera.reset();
    if (!m_map)
        return;
    auto camera = VirtualCamera::create();
    camera->setViewPortSize(ax::Director::getInstance()->getVisibleSize());
    camera->setRegion(m_mapSize);
    bindCamera(std::move(camera));
}

void MapPresenter::update(float delta)
{
    if (m_camera)
        m_camera->doUpdate(delta);
}

ax::Node* MapPresenter::layer(const std::string& name) const
{
    return m_map ? LayerRuntimeLoader::findLayer(*m_map, name) : nullptr;
}

NS_MG_END

#endif
