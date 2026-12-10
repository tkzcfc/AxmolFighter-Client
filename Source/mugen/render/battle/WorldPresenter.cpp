#include "WorldPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/conf/tables/PetTables.h"
#    include "ui/progress/SessionFashionAppearance.h"

#    include <algorithm>
#    include <cmath>
#    include <span>

NS_MG_BEGIN

namespace
{
ax::Node& createNamedChild(ax::Node& parent, const char* name, int zOrder = 0)
{
    auto* node = ax::Node::create();
    node->setName(name);
    parent.addChild(node, zOrder);
    return *node;
}
}  // namespace

bool WorldPresenter::setEntityAppearance(Entity entity, const FashionAppearance& appearance)
{
    return m_avatars.setEntityAppearance(entity.value, appearance);
}

bool WorldPresenter::setEntityGhostColor(Entity entity, std::optional<ax::Color3B> color)
{
    return m_avatars.setEntityGhostColor(entity.value, color);
}

void WorldPresenter::setFollowEntity(Entity entity)
{
    m_followEntity = entity;
    m_avatars.setFollowEntity(entity);
}

void WorldPresenter::setViewerContext(sim::view::ViewerContext viewer)
{
    m_avatars.setViewerContext(viewer);
}

void WorldPresenter::setPet(int32_t petId)
{
    setEntityPet(m_followEntity, petId);
}

void WorldPresenter::setEntityPet(Entity entity, int32_t petId)
{
    if (petId == 0)
    {
        m_avatars.clearEntityPet(entity);
        return;
    }
    const auto* pet = conf::Config::instance().find<conf::PetConfig>(petId);
    if (!pet)
    {
        MG_LOG_W("WorldPresenter: pet {} not found", petId);
        m_avatars.clearEntityPet(entity);
        return;
    }
    if (pet->spineId <= 0)
    {
        MG_LOG_W("WorldPresenter: pet {} has invalid spine {}", petId, pet->spineId);
        m_avatars.clearEntityPet(entity);
        return;
    }
    m_avatars.setEntityPet(entity, petId, pet->spineId);
}

void WorldPresenter::clearEntityPet(Entity entity)
{
    m_avatars.clearEntityPet(entity);
}

void WorldPresenter::setTownRemotePresentation(Entity entity, TownRemotePresentation presentation)
{
    m_avatars.setTownRemotePresentation(entity, presentation);
}

void WorldPresenter::clearTownRemotePresentation(Entity entity)
{
    m_avatars.clearTownRemotePresentation(entity);
}

void WorldPresenter::setTownHotspots(const std::vector<Entity>& entities)
{
    m_avatars.setTownHotspots(entities);
}

void WorldPresenter::setTownImportantEntity(Entity entity)
{
    m_avatars.setTownImportantEntity(entity);
}

ax::Rect WorldPresenter::visibleWorldRect() const
{
    const auto* director = ax::Director::getInstance();
    const ax::Vec2 origin = director->getVisibleOrigin();
    const ax::Size size = director->getVisibleSize();
    const std::array<ax::Vec2, 4> corners{
        origin, origin + ax::Vec2(size.width, 0.0f),
        origin + ax::Vec2(0.0f, size.height), origin + ax::Vec2(size.width, size.height)};
    const ax::Node& plane = m_map.camera() ? m_map.entityLayer() : m_world;
    ax::Vec2 minimum = plane.convertToNodeSpace(corners.front());
    ax::Vec2 maximum = minimum;
    for (const auto& corner : corners)
    {
        const ax::Vec2 point = plane.convertToNodeSpace(corner);
        minimum.x = std::min(minimum.x, point.x);
        minimum.y = std::min(minimum.y, point.y);
        maximum.x = std::max(maximum.x, point.x);
        maximum.y = std::max(maximum.y, point.y);
    }
    return {minimum.x, minimum.y, maximum.x - minimum.x, maximum.y - minimum.y};
}

bool WorldPresenter::refreshLocalPlayerAppearance(sim::World& world)
{
    // 本地玩家即镜头跟随实体；联网对端玩家不套用本机会话时装。
    const Entity local = m_followEntity;
    if (local.value == 0)
        return false;
    const auto info = sim::view::readEntityRoleInfo(world, local);
    if (!info.valid)
        return false;
    FashionAppearance appearance = gameui::buildSessionFashionAppearance();
    if (appearance.roleId == 0)
        appearance.roleId = info.roleId;
    return setEntityAppearance(local, appearance);
}

WorldPresenter::WorldPresenter(ax::Node& root)
    : m_world(createNamedChild(root, "world"))
    , m_displaySpineRoot(createNamedChild(root, "displaySpineScreen", 1))
    , m_overlay(createNamedChild(m_world, "overlay", 1000))
    , m_displaySpines(m_displaySpineRoot)
    , m_inkScreen(m_displaySpineRoot)
    , m_bossWarning(root)
    , m_map(m_world)
    , m_camera(m_map)
    , m_hurtNumbers(m_overlay)
    , m_roleBubbles(m_overlay)
    , m_debugDraw(m_overlay)
{}

WorldPresenter::~WorldPresenter()
{
    // 先移除头顶生命条节点；独立包占用随成员析构在这些节点消失后释放。
    m_overheadHp.clear();
    m_bossWarning.clear();
    clearTownNpcs();
    m_sound.clear();
    m_displaySpines.clear();
    m_inkScreen.clear();
    m_hurtNumbers.clear();
    m_roleBubbles.clear();
    // 先拆掉角色/特效节点，让 MgSkeletonData 的节点引用在 ResourceLoader 释放之前掉干净。
    m_avatars.clear();
}

void WorldPresenter::loadMap(const std::string& mapKey)
{
    if (mapKey.empty())
        return;
    releaseRoomVisuals(false);
    m_camera.clear();
    m_map.load(mapKey);
    m_avatars.setEntityLayer(m_map.entityLayer());
    m_mapPresentation.reset();
    m_lastWorldFrame.reset();
}

bool WorldPresenter::setupTownNpcs(int32_t townId)
{
    const bool result = m_townNpcs.setup(townId, conf::Config::instance(), m_avatars);
    m_townNpcTownId = result ? townId : 0;
    return result;
}

void WorldPresenter::clearTownNpcs()
{
    m_townNpcs.clear();
    m_townNpcTownId = 0;
}

std::optional<TownNpcTarget> WorldPresenter::pickTownNpc(const ax::Vec2& worldPoint) const
{
    return m_townNpcs.pick(worldPoint);
}

std::optional<TownNpcTarget> WorldPresenter::queryTownNpc(const TownNpcHandle& handle) const
{
    return m_townNpcs.query(handle);
}

std::vector<TownNpcTarget> WorldPresenter::townNpcTargets() const
{
    return m_townNpcs.targets();
}

std::optional<TownNpcContact> WorldPresenter::queryTownNpcContact(const TownNpcHandle& handle,
                                                               const sim::VisualEntityView& hero) const
{
    return m_townNpcs.queryContact(handle, hero);
}

bool WorldPresenter::setTownNpcPressed(std::optional<TownNpcHandle> handle)
{
    return m_townNpcs.setPressed(std::move(handle));
}

std::optional<ax::Vec2> WorldPresenter::worldToMapPoint(const ax::Vec2& worldPoint) const
{
    if (m_map.loadedKey().empty() || !std::isfinite(worldPoint.x) || !std::isfinite(worldPoint.y))
        return std::nullopt;
    ax::Mat4 inverse = m_map.entityLayer().getNodeToWorldTransform();
    for (float value : inverse.m)
        if (!std::isfinite(value))
            return std::nullopt;
    if (!inverse.inverse())
        return std::nullopt;
    ax::Vec3 local(worldPoint.x, worldPoint.y, 0.0f);
    inverse.transformPoint(&local);
    if (!std::isfinite(local.x) || !std::isfinite(local.y))
        return std::nullopt;
    return ax::Vec2(local.x, local.y);
}

void WorldPresenter::releaseRoomVisuals(bool preserveContinuousIntent)
{
    resetTextPresentation();
    m_avatars.clearPortalDeniedOverrides();
    // 条节点挂在房间 entity 层，必须先于该层释放。
    m_overheadHp.clear();
    m_bossWarning.clear();
    clearTownNpcs();
    m_sound.clear();
    m_roleBubbles.clear();
    m_displaySpines.clear();
    m_inkScreen.clear();
    m_hurtNumbers.clear();
    m_avatars.releaseMapNodes(preserveContinuousIntent);
    m_avatars.clearPool();
    m_presented = false;
}

void WorldPresenter::reconcileTownNpcs(const sim::World& world)
{
    const auto& setup = world.setup();
    if (setup.mode != sim::WorldMode::Town || setup.roomId <= 0 ||
        !m_mapPresentation || m_mapPresentation->roomId != setup.roomId)
        return;
    const auto& town = conf::Config::instance().get<conf::TownConfig>(setup.roomId);
    if (town.mapKey == m_map.loadedKey() && m_townNpcTownId != setup.roomId)
        setupTownNpcs(setup.roomId);
}

void WorldPresenter::synchronizeMap(sim::World& world)
{
    const auto current = sim::view::readMapPresentation(world);
    const uint64_t frame = sim::view::worldFrame(world);
    const bool rewound = (m_lastWorldFrame && frame < *m_lastWorldFrame) ||
                         (m_mapPresentation && current.enteredFrame < m_mapPresentation->enteredFrame);
    if (rewound)
        m_lastEventSequence = 0;
    if (!rewound && m_mapPresentation && *m_mapPresentation == current && m_map.loadedKey() == current.mapKey)
    {
        m_lastWorldFrame = frame;
        return;
    }

    // 只有初始入口允许认领匹配的预加载树；后来入口的首份快照仍需清理房间节点。
    const bool adoptPreload = !m_mapPresentation && current.enteredFrame == 0 &&
                              !current.mapKey.empty() && m_map.loadedKey() == current.mapKey;
    if (!adoptPreload)
    {
        // 连续前进时仅携带已观察到的持续意图；回退和迟到快照没有足够的公开恢复事实。
        releaseRoomVisuals(m_mapPresentation.has_value() && !rewound);
        if (m_map.loadedKey() != current.mapKey)
            m_map.load(current.mapKey);
        if (!current.mapKey.empty())
            m_avatars.setEntityLayer(m_map.entityLayer());
    }
    m_mapPresentation = current;
    m_lastWorldFrame = frame;
    reconcileTownNpcs(world);
    m_camera.resetForMap(world, m_followEntity);
}

void WorldPresenter::present(sim::World& world, float interpolationAlpha, float renderDelta)
{
    synchronizeMap(world);
    m_bossWarning.reconcile(sim::view::readBossWarning(world));
    if (m_map.loadedKey().empty())
        return;
    m_avatars.present(world, std::clamp(interpolationAlpha, 0.0f, 1.0f), renderDelta);
    m_townNpcs.present(renderDelta);
    consumeEvents(sim::view::worldEvents(world), world, true);
    // 生命周期事件派发会退役生产者行；重新取得本帧借用行集后核对完整条集。
    const std::span<const OverheadHpRow> overheadRows = m_avatars.overheadHpRows();
    m_overheadHp.present(overheadRows, m_map.entityLayer());
    m_avatars.presentBuffSpines(renderDelta);
    m_hurtNumbers.update(renderDelta);
    m_roleBubbles.update(world, renderDelta, m_map.entityLayer());
    m_displaySpines.update(renderDelta);
    m_inkScreen.update(renderDelta);
    if (m_map.camera())
        m_map.camera()->setViewPortSize(ax::Director::getInstance()->getVisibleSize());
    m_camera.follow(world, m_followEntity);
    m_camera.update(renderDelta);
    m_debugDraw.present(world, &m_avatars, std::clamp(interpolationAlpha, 0.0f, 1.0f));
    m_presented = true;
}

bool WorldPresenter::presentationReady() const
{
    // 头顶生命包不可用时不得报告可呈现，避免消费方等待永远不会出现的条。
    return m_presented && m_map.camera() && m_avatars.presentationReady() && m_overheadHp.ready();
}

void WorldPresenter::prewarmEffects(const sim::WorldSetup& setup)
{
    m_avatars.prewarmEffects(sim::view::collectBattleEffectIds(setup));
}

void WorldPresenter::presentEvents(const std::vector<sim::PresentationEvent>& events,
                                   sim::World& world,
                                   float interpolationAlpha,
                                   float renderDelta)
{
    synchronizeMap(world);
    m_bossWarning.reconcile(sim::view::readBossWarning(world));
    if (m_map.loadedKey().empty())
        return;
    m_avatars.present(world, std::clamp(interpolationAlpha, 0.0f, 1.0f), renderDelta);
    m_townNpcs.present(renderDelta);
    consumeEvents(events, world, false);
    // 联机批次同样先消费已接受的退役事件，再重新取得行集进行对账。
    const std::span<const OverheadHpRow> overheadRows = m_avatars.overheadHpRows();
    m_overheadHp.present(overheadRows, m_map.entityLayer());
    m_avatars.presentBuffSpines(renderDelta);
    m_hurtNumbers.update(renderDelta);
    m_roleBubbles.update(world, renderDelta, m_map.entityLayer());
    m_displaySpines.update(renderDelta);
    m_inkScreen.update(renderDelta);
    if (m_map.camera())
        m_map.camera()->setViewPortSize(ax::Director::getInstance()->getVisibleSize());
    m_camera.follow(world, m_followEntity);
    m_camera.update(renderDelta);
    m_debugDraw.present(world, &m_avatars, std::clamp(interpolationAlpha, 0.0f, 1.0f));
    m_presented = true;
}

std::vector<sim::PresentationEvent> WorldPresenter::takeTextBatch()
{
    std::vector<sim::PresentationEvent> batch;
    batch.swap(m_textBatch);
    return batch;
}

void WorldPresenter::resetTextPresentation()
{
    m_textBatch.clear();
    ++m_textEpoch;
}

void WorldPresenter::resetPortalDeniedPresentation()
{
    m_avatars.clearPortalDeniedOverrides();
}

void WorldPresenter::consumeEvents(const std::vector<sim::PresentationEvent>& events,
                                   sim::World& world,
                                   bool dedupeBySeq)
{
    const uint64_t frame = sim::view::worldFrame(world);
    const uint64_t enteredFrame = m_mapPresentation->enteredFrame;
    for (const auto& event : events)
    {
        if (dedupeBySeq && event.seq < m_lastEventSequence)
            continue;
        // 本地游标也越过被入口或未来帧边界丢弃的事件；联机批次的序号由会话拥有。
        if (dedupeBySeq)
            m_lastEventSequence = std::max(m_lastEventSequence, event.seq + 1);
        // 换房在 P12，入口帧 P11 产生的事件仍属于离开的房间；初始入口允许引导帧零。
        if (event.frame > frame || (enteredFrame > 0 && event.frame <= enteredFrame))
            continue;
        if (std::holds_alternative<sim::FightTip>(event.payload) ||
            std::holds_alternative<sim::SceneTitle>(event.payload) ||
            std::holds_alternative<sim::PortalDenied>(event.payload))
            m_textBatch.push_back(event);
        if (const auto* denied = std::get_if<sim::PortalDenied>(&event.payload))
            m_avatars.presentPortalDenied(denied->portalEntity);
        m_camera.consume(event);
        m_sound.consume(event);
        if (const auto* displaySpine = std::get_if<sim::DisplaySpine>(&event.payload))
            m_displaySpines.consume(*displaySpine);
        if (const auto* ink = std::get_if<sim::InkScreen>(&event.payload);
            ink && m_followEntity.value != 0 && event.entity == m_followEntity)
            m_inkScreen.consume(*ink);
        m_hurtNumbers.consume(event, world);
        m_roleBubbles.consume(event, world);
        m_avatars.consumeVisualEffect(event);
        if (const auto* intensity = std::get_if<sim::RoleIntensity>(&event.payload))
            m_avatars.setEntityIntensity(event.entity.value, intensity->value.toFloatForRender());
    }
}

NS_MG_END

#endif
