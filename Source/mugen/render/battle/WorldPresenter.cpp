#include "WorldPresenter.h"
#include "mugen/sim/present/ResourcePlanQuery.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/conf/tables/PetTables.h"
#    include "ui/progress/SessionFashionAppearance.h"

#    include <algorithm>
#    include <cmath>
#    include <span>
#    include <utility>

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
    const bool published = m_avatars->setEntityAppearance(entity.value, appearance);
    if (m_pending)
    {
        m_pending->avatars->setEntityAppearance(entity.value, appearance);
        // 新的外观请求重新核对身体失败；头顶包失败仍由本次 present 检查。
        m_pending->failed = false;
    }
    return published;
}

bool WorldPresenter::setEntityGhostColor(Entity entity, std::optional<ax::Color3B> color)
{
    const bool published = m_avatars->setEntityGhostColor(entity.value, color);
    if (m_pending)
        m_pending->avatars->setEntityGhostColor(entity.value, color);
    return published;
}

void WorldPresenter::setFollowEntity(Entity entity)
{
    m_followEntity = entity;
    m_avatars->setFollowEntity(entity);
    if (m_pending)
        m_pending->avatars->setFollowEntity(entity);
}

void WorldPresenter::setViewerContext(sim::view::ViewerContext viewer)
{
    m_avatars->setViewerContext(viewer);
    if (m_pending)
        m_pending->avatars->setViewerContext(viewer);
}

void WorldPresenter::applyCorrection(Entity entity, const VisualPos& shift)
{
    m_avatars->applyCorrection(entity, shift);
    if (m_pending)
        m_pending->avatars->applyCorrection(entity, shift);
}

void WorldPresenter::setPet(int32_t petId)
{
    setEntityPet(m_followEntity, petId);
}

void WorldPresenter::setEntityPet(Entity entity, int32_t petId)
{
    if (petId == 0)
    {
        m_avatars->clearEntityPet(entity);
        if (m_pending)
            m_pending->avatars->clearEntityPet(entity);
        return;
    }
    const auto* pet = conf::Config::instance().find<conf::PetConfig>(petId);
    if (!pet)
    {
        MG_LOG_W("WorldPresenter: pet {} not found", petId);
        m_avatars->clearEntityPet(entity);
        if (m_pending)
            m_pending->avatars->clearEntityPet(entity);
        return;
    }
    if (pet->spineId <= 0)
    {
        MG_LOG_W("WorldPresenter: pet {} has invalid spine {}", petId, pet->spineId);
        m_avatars->clearEntityPet(entity);
        if (m_pending)
            m_pending->avatars->clearEntityPet(entity);
        return;
    }
    m_avatars->setEntityPet(entity, petId, pet->spineId);
    if (m_pending)
        m_pending->avatars->setEntityPet(entity, petId, pet->spineId);
}

void WorldPresenter::clearEntityPet(Entity entity)
{
    m_avatars->clearEntityPet(entity);
    if (m_pending)
        m_pending->avatars->clearEntityPet(entity);
}

void WorldPresenter::setTownRemotePresentation(Entity entity, TownRemotePresentation presentation)
{
    m_avatars->setTownRemotePresentation(entity, presentation);
    if (m_pending)
        m_pending->avatars->setTownRemotePresentation(entity, presentation);
}

void WorldPresenter::clearTownRemotePresentation(Entity entity)
{
    m_avatars->clearTownRemotePresentation(entity);
    if (m_pending)
        m_pending->avatars->clearTownRemotePresentation(entity);
}

void WorldPresenter::setTownHotspots(const std::vector<Entity>& entities)
{
    m_avatars->setTownHotspots(entities);
    if (m_pending)
        m_pending->avatars->setTownHotspots(entities);
}

void WorldPresenter::setTownImportantEntity(Entity entity)
{
    m_avatars->setTownImportantEntity(entity);
    if (m_pending)
        m_pending->avatars->setTownImportantEntity(entity);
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
    // 跟随任意形态时，换装仍归原始角色持有。
    const auto owner = sim::view::readAppearanceOwner(world, m_followEntity);
    if (!owner)
        return false;
    FashionAppearance appearance = gameui::buildSessionFashionAppearance();
    if (appearance.roleId == 0)
        appearance.roleId = owner->roleId;
    return setEntityAppearance(owner->entity, appearance);
}

WorldPresenter::WorldPresenter(ax::Node& root)
    : WorldPresenter(root, *game::AudioManager::getInstance())
{}

WorldPresenter::WorldPresenter(ax::Node& root, game::AudioManager& audio)
    : m_world(createNamedChild(root, "world"))
    , m_displaySpineRoot(createNamedChild(root, "displaySpineScreen", 1))
    , m_overlay(createNamedChild(m_world, "overlay", 1000))
    , m_displaySpines(m_displaySpineRoot)
    , m_inkScreen(m_displaySpineRoot)
    , m_bossWarning(root)
    , m_map(m_world)
    , m_camera(m_map)
    , m_audio(audio)
    , m_hurtNumbers(m_overlay)
    , m_roleBubbles(m_overlay)
    , m_debugDraw(m_overlay)
{}

WorldPresenter::~WorldPresenter()
{
    m_audio.releaseMapBGM(m_mapMusic);
    dropPending();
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
    m_avatars->clear();
}

void WorldPresenter::loadMap(const std::string& mapKey)
{
    if (mapKey.empty())
        return;
    if (m_map.loadedKey() == mapKey)
        return;
    auto prepared = m_map.prepare(mapKey);
    if (!prepared)
        return;
    dropPending();
    releaseRoomVisuals(false);
    m_camera.clear();
    m_map.publish(std::move(prepared));
    m_avatars->setEntityLayer(m_map.entityLayer());
    m_mapPresentation.reset();
    m_lastWorldFrame.reset();
}

bool WorldPresenter::setupTownNpcs(int32_t townId)
{
    const bool result = m_townNpcs.setup(townId, conf::Config::instance(), *m_avatars);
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

std::optional<sim::MapPresentationView> WorldPresenter::pendingIdentity() const
{
    return m_pending ? std::optional<sim::MapPresentationView>(m_pending->identity) : std::nullopt;
}

bool WorldPresenter::pendingFailed() const noexcept
{
    return m_pending && m_pending->failed;
}

void WorldPresenter::invalidatePending()
{
    dropPending();
    m_rollbackPending = true;
    m_lastDelivery = PresentationStatus::Preparing;
}

bool WorldPresenter::mapPreparationFailed() const
{
    return m_lastDelivery == PresentationStatus::Failed && m_pending && !m_pending->failed &&
           !m_pending->sameKey && !m_pending->identity.mapKey.empty() && !m_pending->prepared;
}

bool WorldPresenter::canRebuildPresentation() const
{
    // 身体失败也可能是无效动作、骨架或外观，不能把它当作临时 IO 错误。
    return mapPreparationFailed() && m_pending->prepared.readFailed() && m_overheadHp.ready();
}

bool WorldPresenter::rebuildFailedPresentation()
{
    if (!canRebuildPresentation())
        return false;
    const auto identity = m_pending->identity;
    const auto frame = m_pending->lastFrame;
    // 快照重置由这次显式重建承接，避免下一次同步再次丢弃新候选。
    const bool resetSequence = std::exchange(m_resetPublication, false) || m_pending->resetSequence;
    stagePending(identity, false, m_mapPresentation.has_value() && !resetSequence);
    m_pending->lastFrame = frame;
    m_pending->resetSequence = resetSequence;
    m_lastDelivery = PresentationStatus::Preparing;
    return true;
}

void WorldPresenter::dropPending()
{
    if (!m_pending)
        return;
    // 候选 Avatar 的 tier/aura/宠物节点是根的子孙。先拆拥有者，再释放离线根或 Prepared 地图。
    m_pending->avatars->clear();
    m_pending->avatars.reset();
    if (m_pending->detachedRoot)
    {
        m_pending->detachedRoot->release();
        m_pending->detachedRoot = nullptr;
    }
    m_pending->prepared = MapPresenter::Prepared{};
    m_pending.reset();
}

void WorldPresenter::stagePending(const sim::MapPresentationView& identity, bool sameKey,
                                  bool preserveContinuousClocks)
{
    dropPending();
    m_pending = std::make_unique<PendingEntry>();
    m_pending->identity = identity;
    m_pending->sameKey  = sameKey;
    m_pending->avatars->copyGuardedIntentsFrom(*m_avatars);
    m_pending->avatars->setFollowEntity(m_followEntity);
    // 在候选采样前交接，已核对就绪的姿态和行集不能在提交后再被旧时钟覆盖。
    if (preserveContinuousClocks)
        m_pending->avatars->takeContinuousClocksFrom(*m_avatars);
    if (sameKey)
    {
        m_pending->detachedRoot = ax::Node::create();
        m_pending->detachedRoot->retain();
        m_pending->avatars->setEntityLayer(*m_pending->detachedRoot);
        return;
    }
}

void WorldPresenter::reconstructPending()
{
    // 同一入口内的候选回退：丢掉已放弃未来的身体/失败/时钟，保留离线地图或同图根。
    m_pending->avatars->clear();
    m_pending->avatars = std::make_unique<AvatarPresenter>();
    m_pending->failed = false;
    m_pending->resetSequence = true;
    m_pending->avatars->copyGuardedIntentsFrom(*m_avatars);
    m_pending->avatars->setFollowEntity(m_followEntity);
    if (m_pending->sameKey)
    {
        m_pending->avatars->setEntityLayer(*m_pending->detachedRoot);
        return;
    }
    if (m_pending->prepared)
        m_pending->avatars->setEntityLayer(m_pending->prepared.entityLayer());
}

void WorldPresenter::commitPending(sim::World& world)
{
    if (m_pending->resetSequence || m_mapPresentation != m_pending->identity)
        resetTextPresentation();
    if (m_pending->resetSequence)
        m_lastEventSequence = 0;
    m_overheadHp.clear();
    m_bossWarning.clear();
    clearTownNpcs();
    m_sound.clear();
    m_roleBubbles.clear();
    m_displaySpines.clear();
    m_inkScreen.clear();
    m_hurtNumbers.clear();
    // 只有预加载地图首次采用入口时才交接空闲特效。候选失败或丢弃不能消耗预热池。
    if (m_pending->sameKey && !m_mapPresentation)
        m_pending->avatars->takePrewarmedEffectsFrom(*m_avatars);
    m_avatars->clear();
    if (m_pending->sameKey)
    {
        m_pending->avatars->rebindEntityLayer(m_map.entityLayer());
        if (m_pending->detachedRoot)
        {
            m_pending->detachedRoot->release();
            m_pending->detachedRoot = nullptr;
        }
    }
    else
        m_map.publish(std::move(m_pending->prepared));
    m_avatars = std::move(m_pending->avatars);
    m_mapPresentation = m_pending->identity;
    m_lastWorldFrame = m_pending->lastFrame;
    ++m_publishedRevision;
    m_mapMusic = m_audio.claimMapBGM(m_map.soundId());
    m_presented = false;
    m_pending.reset();
    reconcileTownNpcs(world);
    m_camera.resetForMap(world, m_followEntity);
}

void WorldPresenter::releaseRoomVisuals(bool preserveContinuousIntent)
{
    resetTextPresentation();
    m_avatars->clearPortalDeniedOverrides();
    // 条节点挂在房间 entity 层，必须先于该层释放。
    m_overheadHp.clear();
    m_bossWarning.clear();
    clearTownNpcs();
    m_sound.clear();
    m_roleBubbles.clear();
    m_displaySpines.clear();
    m_inkScreen.clear();
    m_hurtNumbers.clear();
    m_avatars->releaseMapNodes(preserveContinuousIntent);
    m_avatars->clearPool();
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
    const bool resetPublication = std::exchange(m_resetPublication, false);
    const bool rollback = std::exchange(m_rollbackPending, false);
    const bool resetSequence = resetPublication || (m_pending && m_pending->resetSequence);

    if (m_pending)
    {
        if (!resetPublication && m_pending->identity == current)
        {
            if (m_pending->lastFrame && frame < *m_pending->lastFrame)
                reconstructPending();
            m_pending->lastFrame = frame;
            return;
        }
        dropPending();
    }

    const bool publishedRewound = !rollback &&
        ((m_lastWorldFrame && frame < *m_lastWorldFrame) ||
         (m_mapPresentation && current.enteredFrame < m_mapPresentation->enteredFrame));
    // 已发布树上仍在准备或失败的身体也可能属于旧预测。已就绪时原地保留纠正轨迹。
    const bool replaceBodies = rollback && (!m_avatars->presentationReady() || m_avatars->hasSettledFailure());
    if (!resetPublication && !publishedRewound && !replaceBodies && m_mapPresentation &&
        *m_mapPresentation == current && m_map.loadedKey() == current.mapKey)
    {
        m_lastWorldFrame = frame;
        return;
    }

    // 预加载同样先用分离 entity 层核对普通角色；只有提交才能发布入口身份。
    const bool sameKey = !current.mapKey.empty() && m_map.loadedKey() == current.mapKey;
    stagePending(current, sameKey, m_mapPresentation.has_value() && !publishedRewound && !resetSequence);
    m_pending->resetSequence = publishedRewound || resetSequence;
    m_pending->lastFrame = frame;
}

PresentationStatus WorldPresenter::present(sim::World& world, float interpolationAlpha, float renderDelta)
{
    return presentBatch(world, interpolationAlpha, renderDelta, EventPolicy::LiveWorldSequence);
}

PresentationStatus WorldPresenter::presentEvents(const std::vector<sim::PresentationEvent>& events,
                                                 sim::World& world,
                                                 float interpolationAlpha,
                                                 float renderDelta)
{
    return presentBatch(world, interpolationAlpha, renderDelta, EventPolicy::DeliveredBatch, events);
}

PresentationStatus WorldPresenter::presentBatch(sim::World& world, float interpolationAlpha, float renderDelta,
                                                EventPolicy policy,
                                                const std::vector<sim::PresentationEvent>& deliveredEvents)
{
    synchronizeMap(world);

    if (!m_overheadHp.ready())
    {
        if (m_pending)
            m_pending->failed = true;
        m_lastDelivery = PresentationStatus::Failed;
        return m_lastDelivery;
    }

    if (m_pending)
    {
        if (m_pending->failed)
        {
            m_lastDelivery = PresentationStatus::Failed;
            return m_lastDelivery;
        }
        if (!m_pending->sameKey && !m_pending->identity.mapKey.empty() && !m_pending->prepared)
        {
            m_pending->prepared = m_map.prepare(m_pending->identity.mapKey);
            if (m_pending->prepared)
                m_pending->avatars->setEntityLayer(m_pending->prepared.entityLayer());
            else
            {
                m_lastDelivery = PresentationStatus::Failed;
                return m_lastDelivery;
            }
        }
        if (m_pending->identity.mapKey.empty() && !m_pending->sameKey)
        {
            m_lastDelivery = PresentationStatus::Preparing;
            return m_lastDelivery;
        }

        m_pending->avatars->present(world, std::clamp(interpolationAlpha, 0.0f, 1.0f), renderDelta);
        if (m_pending->avatars->hasSettledFailure())
        {
            m_pending->failed = true;
            m_lastDelivery = PresentationStatus::Failed;
            return m_lastDelivery;
        }

        const bool cameraReady = m_pending->sameKey ? m_map.camera() != nullptr
                                                    : m_pending->prepared.camera() != nullptr;
        if (!cameraReady || !m_pending->avatars->presentationReady())
        {
            m_lastDelivery = PresentationStatus::Preparing;
            return m_lastDelivery;
        }
        commitPending(world);
        m_bossWarning.reconcile(sim::view::readBossWarning(world));
        // 候选已完成本次唯一的 Avatar 采样。提交只搬迁树，不能再次变更加载/时钟或否决确认。
        m_townNpcs.present(renderDelta);
        ackPublishedBatch(world, interpolationAlpha, renderDelta, policy, deliveredEvents);
        return m_lastDelivery;
    }

    return presentPublished(world, interpolationAlpha, renderDelta, policy, deliveredEvents);
}

PresentationStatus WorldPresenter::presentPublished(sim::World& world, float interpolationAlpha, float renderDelta,
                                                    EventPolicy policy,
                                                    const std::vector<sim::PresentationEvent>& deliveredEvents)
{
    m_bossWarning.reconcile(sim::view::readBossWarning(world));
    if (m_map.loadedKey().empty())
    {
        m_lastDelivery = PresentationStatus::Preparing;
        return m_lastDelivery;
    }
    m_avatars->present(world, std::clamp(interpolationAlpha, 0.0f, 1.0f), renderDelta);
    m_townNpcs.present(renderDelta);
    if (m_avatars->hasSettledFailure())
    {
        m_lastDelivery = PresentationStatus::Failed;
        return m_lastDelivery;
    }
    if (!m_map.camera() || !m_avatars->presentationReady())
    {
        m_lastDelivery = PresentationStatus::Preparing;
        return m_lastDelivery;
    }
    ackPublishedBatch(world, interpolationAlpha, renderDelta, policy, deliveredEvents);
    return m_lastDelivery;
}

void WorldPresenter::ackPublishedBatch(sim::World& world, float interpolationAlpha, float renderDelta,
                                       EventPolicy policy,
                                       const std::vector<sim::PresentationEvent>& deliveredEvents)
{
    switch (policy)
    {
    case EventPolicy::LiveWorldSequence:
        consumeEvents(sim::view::worldEvents(world), world, policy);
        break;
    case EventPolicy::DeliveredBatch:
        consumeEvents(deliveredEvents, world, policy);
        break;
    }
    // 生命周期事件派发会退役生产者行；重新取得本帧借用行集后核对完整条集。
    const std::span<const OverheadHpRow> overheadRows = m_avatars->overheadHpRows();
    m_overheadHp.present(overheadRows, m_map.entityLayer());
    m_avatars->presentBuffSpines(renderDelta);
    m_hurtNumbers.update(renderDelta);
    m_roleBubbles.update(world, renderDelta, m_map.entityLayer());
    m_displaySpines.update(renderDelta);
    m_inkScreen.update(renderDelta);
    if (m_map.camera())
        m_map.camera()->setViewPortSize(ax::Director::getInstance()->getVisibleSize());
    m_camera.follow(world, m_followEntity);
    m_camera.update(renderDelta);
    m_debugDraw.present(world, m_avatars.get(), std::clamp(interpolationAlpha, 0.0f, 1.0f));
    m_presented = true;
    m_lastDelivery = PresentationStatus::Presented;
}

bool WorldPresenter::presentationReady() const
{
    // 头顶生命包不可用时不得报告可呈现，避免消费方等待永远不会出现的条。
    return m_presented && m_map.camera() && m_avatars->presentationReady() && m_overheadHp.ready();
}

void WorldPresenter::prewarmEffects(const sim::WorldSetup& setup)
{
    m_avatars->prewarmEffects(sim::present::collectBattleEffectIds(setup));
    if (m_pending)
        m_pending->avatars->prewarmEffects(sim::present::collectBattleEffectIds(setup));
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
    m_avatars->clearPortalDeniedOverrides();
    // 临时读失败时尚未挂层或采样。保留读取凭据，入口改变时由上层撤销。
    if (canRebuildPresentation())
    {
        reconstructPending();
        m_pending->lastFrame.reset();
    }
    else
        dropPending();
    m_resetPublication = true;
}

void WorldPresenter::consumeEvents(const std::vector<sim::PresentationEvent>& events,
                                   sim::World& world,
                                   EventPolicy policy)
{
    const uint64_t frame = sim::view::worldFrame(world);
    const uint64_t enteredFrame = m_mapPresentation ? m_mapPresentation->enteredFrame : 0;
    for (const auto& event : events)
    {
        if (policy == EventPolicy::LiveWorldSequence && event.seq < m_lastEventSequence)
            continue;
        // 世界队列游标也越过被入口或未来帧边界丢弃的事件；交付批次的序号由调用方拥有。
        if (policy == EventPolicy::LiveWorldSequence)
            m_lastEventSequence = std::max(m_lastEventSequence, event.seq + 1);
        // 换房在 P12，入口帧 P11 产生的事件仍属于离开的房间；初始入口允许引导帧零。
        if (event.frame > frame || (enteredFrame > 0 && event.frame <= enteredFrame))
            continue;
        if (std::holds_alternative<sim::FightTip>(event.payload) ||
            std::holds_alternative<sim::SceneTitle>(event.payload) ||
            std::holds_alternative<sim::PortalDenied>(event.payload))
            m_textBatch.push_back(event);
        if (const auto* denied = std::get_if<sim::PortalDenied>(&event.payload))
            m_avatars->presentPortalDenied(denied->portalEntity);
        m_camera.consume(event);
        m_sound.consume(event);
        if (const auto* displaySpine = std::get_if<sim::DisplaySpine>(&event.payload))
            m_displaySpines.consume(*displaySpine);
        if (const auto* ink = std::get_if<sim::InkScreen>(&event.payload);
            ink && m_followEntity.value != 0 && event.entity == m_followEntity)
            m_inkScreen.consume(*ink);
        m_hurtNumbers.consume(event, world);
        m_roleBubbles.consume(event, world);
        m_avatars->consumeVisualEffect(event);
        if (const auto* intensity = std::get_if<sim::RoleIntensity>(&event.payload))
            m_avatars->setEntityIntensity(event.entity.value, intensity->value.toFloatForRender());
    }
}

NS_MG_END

#endif
