#include "WorldPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/conf/tables/PetTables.h"
#    include "ui/progress/SessionFashionAppearance.h"

#    include <algorithm>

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

void WorldPresenter::setFollowEntity(Entity entity)
{
    m_followEntity = entity;
    m_avatars.setFollowEntity(entity);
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
    , m_map(m_world)
    , m_camera(m_map)
    , m_hurtNumbers(m_overlay)
    , m_roleBubbles(m_overlay)
    , m_debugDraw(m_overlay)
{}

WorldPresenter::~WorldPresenter()
{
    m_sound.clear();
    m_displaySpines.clear();
    m_hurtNumbers.clear();
    m_roleBubbles.clear();
    // 先拆掉角色/特效节点，让 MgSkeletonData 的节点引用在 ResourceLoader 释放之前掉干净。
    m_avatars.clear();
}

void WorldPresenter::loadMap(const std::string& mapKey)
{
    if (mapKey.empty())
        return;
    m_presented = false;
    // 换图会销毁旧地图树（含 entity 层上的角色节点），先摘下显示节点再加载。
    m_avatars.clear();
    m_roleBubbles.clear();
    m_displaySpines.clear();
    m_map.load(mapKey);
    m_avatars.setEntityLayer(m_map.entityLayer());
    m_avatars.clearPool();
}

void WorldPresenter::present(sim::World& world, float interpolationAlpha, float renderDelta)
{
    m_avatars.present(world, std::clamp(interpolationAlpha, 0.0f, 1.0f), renderDelta);
    consumeEvents(sim::view::worldEvents(world), world, true);
    m_avatars.presentBuffSpines(renderDelta);
    m_hurtNumbers.update(renderDelta);
    m_roleBubbles.update(world, renderDelta, m_map.entityLayer());
    m_displaySpines.update(renderDelta);
    if (m_map.camera())
        m_map.camera()->setViewPortSize(ax::Director::getInstance()->getVisibleSize());
    m_camera.follow(world, m_followEntity);
    m_camera.update(renderDelta);
    m_debugDraw.present(world, &m_avatars, std::clamp(interpolationAlpha, 0.0f, 1.0f));
    m_presented = true;
}

bool WorldPresenter::presentationReady() const
{
    return m_presented && m_map.camera() && m_avatars.presentationReady();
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
    m_avatars.present(world, std::clamp(interpolationAlpha, 0.0f, 1.0f), renderDelta);
    consumeEvents(events, world, false);
    m_avatars.presentBuffSpines(renderDelta);
    m_hurtNumbers.update(renderDelta);
    m_roleBubbles.update(world, renderDelta, m_map.entityLayer());
    m_displaySpines.update(renderDelta);
    if (m_map.camera())
        m_map.camera()->setViewPortSize(ax::Director::getInstance()->getVisibleSize());
    m_camera.follow(world, m_followEntity);
    m_camera.update(renderDelta);
    m_debugDraw.present(world, &m_avatars, std::clamp(interpolationAlpha, 0.0f, 1.0f));
    m_presented = true;
}

void WorldPresenter::consumeEvents(const std::vector<sim::PresentationEvent>& events,
                                   sim::World& world,
                                   bool dedupeBySeq)
{
    for (const auto& event : events)
    {
        if (dedupeBySeq && event.seq < m_lastEventSequence)
            continue;
        m_camera.consume(event);
        m_sound.consume(event);
        if (const auto* displaySpine = std::get_if<sim::DisplaySpine>(&event.payload))
            m_displaySpines.consume(*displaySpine);
        m_hurtNumbers.consume(event, world);
        m_roleBubbles.consume(event, world);
        m_avatars.consumeVisualEffect(event);
        if (const auto* intensity = std::get_if<sim::RoleIntensity>(&event.payload))
            m_avatars.setEntityIntensity(event.entity.value, intensity->value.toFloatForRender());
        if (dedupeBySeq)
            m_lastEventSequence = event.seq + 1;
    }
}

NS_MG_END

#endif
