#include "ui/town/TownSync.h"

#include "mugen/conf/CharacterClassRules.h"
#include "mugen/sim/view/WorldView.h"
#include "ui/progress/SessionFashionAppearance.h"
#include "ui/town/TownFixed.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace gameui
{

namespace
{
// 服务端广播 tick（默认 10 Hz），与 game/town/town.toml [sync].tick_ms 对应。
constexpr float kTickMs = 100.0f;
// 渲染远端玩家时回放的插值延迟：约 2.5 × tick，留出足够缓冲平滑网络抖动。
constexpr float kInterpDelayMs = 2.5f * kTickMs;
// 缓冲不足时的外推上限：1 个 tick。
constexpr float kExtrapolationMs = kTickMs;
// 两个快照时间间隔超过该值视为状态缺口，直接吸附而非跨缺口插值。
constexpr float kSnapGapMs = 3.0f * kTickMs;
// 每个玩家保留的快照数量上限。
constexpr size_t kMaxSnapshots = 32;
// 时钟偏移的 EMA 平滑系数。
constexpr double kClockSmoothing = 0.1;
// 入场编号进程内单调计数器：本地请求与服务器代发的返城共用，避免撞号。
uint64_t s_nextEnterId = 0;

int64_t monotonicNowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

mugen::FixedVec3 movementPos(const PB::Types::TownMovement& movement)
{
    if (!movement.has_pos())
        return {};
    return {townFromFixedPoint(movement.pos().x()),
            townFromFixedPoint(movement.pos().y()),
            townFromFixedPoint(movement.pos().z())};
}
}  // namespace

TownSync::TownSync(mugen::sim::World& world, mugen::WorldPresenter& presenter, net::NetAgent& agent)
    : m_world(world)
    , m_presenter(presenter)
    , m_agent(agent)
{
}

void TownSync::start()
{
    m_agent.listenPush([this](PB::Town::ScenePlayerEnterPush& push) { receivePush(std::move(push)); });
    m_agent.listenPush([this](PB::Town::ScenePlayerLeavePush& push) { receivePush(std::move(push)); });
    m_agent.listenPush([this](PB::Town::ScenePlayerAppearancePush& push) { receivePush(std::move(push)); });
    m_agent.listenPush([this](PB::Town::ScenePlayerStatesPush& push) { receivePush(std::move(push)); });
}

void TownSync::receivePush(PendingPush push)
{
    const uint64_t enterId = std::visit([](const auto& message) { return message.enter_id(); }, push);
    if (!isCurrentEnterAttempt(enterId))
        return;
    if (!m_enterPlayersReady)
    {
        m_pendingPushes.push_back(std::move(push));
        return;
    }
    std::visit([this](const auto& message) { handlePush(message); }, push);
}

void TownSync::handlePush(const PB::Town::ScenePlayerEnterPush& push)
{
    if (push.has_player())
        addRemotePlayer(push.player());
}

void TownSync::handlePush(const PB::Town::ScenePlayerLeavePush& push)
{
    removeRemotePlayer(push.player_id());
}

void TownSync::handlePush(const PB::Town::ScenePlayerAppearancePush& push)
{
    const auto it = m_players.find(push.player_id());
    if (it == m_players.end())
        return;
    if (push.has_appearance())
    {
        rememberAppearance(it->second, push.appearance());
        applyAppearance(it->second.entity, push.appearance());
    }
}

void TownSync::handlePush(const PB::Town::ScenePlayerStatesPush& push)
{
    for (const auto& entry : push.players())
    {
        if (entry.player_id() == m_localPlayerId || !entry.has_movement())
            continue;
        updateClockOffset(entry.server_time_ms());
        pushSnapshot(entry.player_id(), entry.server_time_ms(), entry.movement(), SnapshotSource::Server);
    }
}

uint64_t TownSync::beginEnterAttempt()
{
    // 网络回调与请求入口均在主线程，计数器跨城镇界面生命周期保留。
    ++s_nextEnterId;
    if (s_nextEnterId == 0)
        ++s_nextEnterId;
    clear();
    m_enterId = s_nextEnterId;
    return m_enterId;
}

uint64_t TownSync::beginServerEnterAttempt(uint64_t acceptedEnterId)
{
    // 采用服务端接受的编号，并把本地计数推进到不小于它，避免后续请求撞号。
    if (acceptedEnterId > s_nextEnterId)
        s_nextEnterId = acceptedEnterId;
    clear();
    m_enterId = acceptedEnterId;
    return m_enterId;
}

void TownSync::abortEnterAttempt(uint64_t enterId)
{
    if (isCurrentEnterAttempt(enterId))
        clear();
}

bool TownSync::isCurrentEnterAttempt(uint64_t enterId) const
{
    return enterId != 0 && enterId == m_enterId;
}

bool TownSync::applyEnterPlayers(const PB::Game::EnterSceneResp& resp)
{
    if (!isCurrentEnterAttempt(resp.enter_id()) || resp.code() != 0 || m_enterPlayersReady)
        return false;
    for (const auto& player : resp.players())
        addRemotePlayer(player);
    for (const auto& push : m_pendingPushes)
        std::visit([this](const auto& message) { handlePush(message); }, push);
    m_pendingPushes.clear();
    m_enterPlayersReady = true;
    return true;
}

bool TownSync::applyReturnPlayers(uint64_t enterId, const std::vector<PB::Types::TownPlayerInfo>& players)
{
    if (!isCurrentEnterAttempt(enterId) || m_enterPlayersReady)
        return false;
    for (const auto& player : players)
        addRemotePlayer(player);
    for (const auto& push : m_pendingPushes)
        std::visit([this](const auto& message) { handlePush(message); }, push);
    m_pendingPushes.clear();
    m_enterPlayersReady = true;
    return true;
}

void TownSync::tick(float /*logicDt*/)
{
    const uint64_t now   = estimatedServerNowMs();
    const uint64_t delay = static_cast<uint64_t>(kInterpDelayMs);
    const uint64_t renderTime = now > delay ? now - delay : 0;

    for (auto& entry : m_players)
    {
        Snapshot out;
        if (!sampleRemote(entry.second, renderTime, &out))
            continue;
        mugen::sim::PuppetUpdate update;
        update.entity     = entry.second.entity;
        update.position   = toFixedVec3(out.x, out.y, out.z);
        update.towardX    = out.towardX;
        update.status     = out.moving ? mugen::EntityRoleStatus::Walk : mugen::EntityRoleStatus::Idle;
        update.motionName = out.motionName;
        m_pendingPuppetUpdates.push_back(update);
    }
}

std::vector<mugen::sim::PuppetUpdate> TownSync::takePuppetUpdates()
{
    std::vector<mugen::sim::PuppetUpdate> result;
    result.swap(m_pendingPuppetUpdates);
    return result;
}

void TownSync::updatePresentation(mugen::Entity localEntity, int64_t selectedPlayerId, int64_t interactingPlayerId)
{
    const auto interacting = m_players.find(interactingPlayerId);
    const auto selected    = m_players.find(selectedPlayerId);
    mugen::Entity important;
    if (interacting != m_players.end())
        important = interacting->second.entity;
    else if (selected != m_players.end())
        important = selected->second.entity;
    m_presenter.setTownImportantEntity(important);
    const auto local = mugen::sim::view::readTownMovement(m_world, localEntity);
    const auto rect  = m_presenter.visibleWorldRect();
    const TownCrowdViewport viewport{rect.getMinX(), rect.getMinY(), rect.getMaxX(), rect.getMaxY()};
    const TownCrowdPoint focus{local.position.x.toFloatForRender(),
                              local.position.y.toFloatForRender() + local.position.z.toFloatForRender()};
    std::vector<TownCrowdCandidate> candidates;
    candidates.reserve(m_players.size());
    for (auto& [playerId, player] : m_players)
    {
        const auto movement = mugen::sim::view::readTownMovement(m_world, player.entity);
        if (!movement.valid)
        {
            player.presentation = {};
            m_presenter.setTownRemotePresentation(player.entity, player.presentation);
            continue;
        }
        candidates.push_back({playerId,
                              {movement.position.x.toFloatForRender(),
                               movement.position.y.toFloatForRender() + movement.position.z.toFloatForRender()},
                              playerId == selectedPlayerId || playerId == interactingPlayerId, movement.moving});
    }
    const auto selection = m_crowdSelection.update(static_cast<uint64_t>(monotonicNowMs()), viewport, focus, candidates);
    for (const auto& presentation : selection)
    {
        auto& player = m_players.at(presentation.playerId);
        const bool wasHidden = player.presentation.detail == mugen::TownRemoteDetail::Hidden;
        player.presentation.detail = mugen::TownRemoteDetail::Hidden;
        if (presentation.visible)
            player.presentation.detail = presentation.fullAnimation ? mugen::TownRemoteDetail::Full
                                                                   : mugen::TownRemoteDetail::Reduced;
        player.presentation.decorations = presentation.decorations;
        m_presenter.setTownRemotePresentation(player.entity, player.presentation);
        if (wasHidden && presentation.visible)
            applyAppearance(player.entity, player.appearance);
    }
}

void TownSync::clear()
{
    for (auto& entry : m_players)
    {
        m_presenter.clearEntityPet(entry.second.entity);
        mugen::sim::view::destroyTownEntity(m_world, entry.second.entity);
        m_presenter.clearTownRemotePresentation(entry.second.entity);
    }
    m_players.clear();
    m_pendingPushes.clear();
    m_enterId           = 0;
    m_enterPlayersReady = false;
    m_clockOffsetMs     = 0.0;
    m_hasOffset         = false;
    m_pendingPuppetUpdates.clear();
    m_crowdSelection.clear();
    m_presenter.setTownImportantEntity({});
}

std::vector<TownSync::RemotePlayerInfo> TownSync::remotePlayers() const
{
    std::vector<RemotePlayerInfo> out;
    out.reserve(m_players.size());
    for (const auto& [playerId, player] : m_players)
        out.push_back({playerId, player.appearance.name(), player.appearance.class_id(), player.appearance.level()});
    return out;
}

void TownSync::rememberAppearance(RemotePlayer& player, const PB::Types::TownAppearance& appearance)
{
    player.appearance.CopyFrom(appearance);
}

void TownSync::addRemotePlayer(const PB::Types::TownPlayerInfo& info)
{
    if (info.player_id() == m_localPlayerId)
        return;

    const auto existing = m_players.find(info.player_id());
    if (existing != m_players.end())
    {
        if (info.has_appearance())
        {
            rememberAppearance(existing->second, info.appearance());
            applyAppearance(existing->second.entity, info.appearance());
        }
        if (info.has_movement())
            pushSnapshot(info.player_id(), estimatedServerNowMs(), info.movement(), SnapshotSource::Entry);
        return;
    }

    const auto& appearance = info.appearance();
    const auto cls = mugen::character_class::fromId(appearance.class_id());
    if (!cls)
    {
        AXLOGE("TownSync: refusing remote player with invalid class {}", appearance.class_id());
        return;
    }
    const auto roleId = mugen::character_class::defaultRoleId(*cls);
    if (!roleId)
    {
        AXLOGE("TownSync: refusing remote player without default role");
        return;
    }
    const int32_t toward = info.movement().facing() == 0 ? -1 : 1;

    const mugen::Entity entity =
        mugen::sim::view::spawnTownPuppet(m_world, info.player_id(), *roleId, movementPos(info.movement()), toward);
    if (entity.value == 0)
        return;

    // 必须先标记隐藏，再登记外观和宠物，避免全量进入时提前创建显示资源。
    m_presenter.setTownRemotePresentation(entity, {});
    RemotePlayer player;
    player.entity = entity;
    rememberAppearance(player, appearance);
    m_players.emplace(info.player_id(), std::move(player));

    applyAppearance(entity, appearance);
    // 进入快照没有 server_time_ms，用「估计服务端现在」作为基准时间。
    pushSnapshot(info.player_id(), estimatedServerNowMs(), info.movement(), SnapshotSource::Entry);
}

void TownSync::removeRemotePlayer(int64_t playerId)
{
    const auto it = m_players.find(playerId);
    if (it == m_players.end())
        return;
    m_presenter.clearEntityPet(it->second.entity);
    mugen::sim::view::destroyTownEntity(m_world, it->second.entity);
    m_presenter.clearTownRemotePresentation(it->second.entity);
    m_crowdSelection.forget(playerId);
    m_players.erase(it);
}

void TownSync::applyAppearance(mugen::Entity entity, const PB::Types::TownAppearance& appearance)
{
    m_presenter.setEntityAppearance(entity, fashionAppearanceFromTown(appearance));
    m_presenter.setEntityPet(entity, appearance.pet_id());
}

void TownSync::pushSnapshot(int64_t playerId,
                           uint64_t serverTimeMs,
                           const PB::Types::TownMovement& movement,
                           SnapshotSource source)
{
    const auto it = m_players.find(playerId);
    if (it == m_players.end())
        return;

    auto& player    = it->second;
    auto& snapshots = player.snapshots;
    if (source == SnapshotSource::Entry || !player.hasServerSnapshot)
    {
        // 入场估计时间可能晚于先到的真实状态；首次真实状态必须替换估计样本。
        snapshots.clear();
        player.hasServerSnapshot = source == SnapshotSource::Server;
    }
    if (!snapshots.empty() && serverTimeMs <= snapshots.rbegin()->first)
        return;  // 过期/重复快照忽略

    Snapshot snapshot;
    snapshot.serverTimeMs = serverTimeMs;
    if (movement.has_pos())
    {
        snapshot.x = movement.pos().x() / 1000.0f;
        snapshot.y = movement.pos().y() / 1000.0f;
        snapshot.z = movement.pos().z() / 1000.0f;
    }
    if (movement.has_vel())
    {
        snapshot.vx = movement.vel().x();
        snapshot.vy = movement.vel().y();
        snapshot.vz = movement.vel().z();
    }
    snapshot.towardX    = movement.facing() == 0 ? -1 : 1;
    snapshot.moving     = movement.moving();
    snapshot.motionName = movement.state();

    snapshots.emplace(serverTimeMs, std::move(snapshot));
    while (snapshots.size() > kMaxSnapshots)
        snapshots.erase(snapshots.begin());
}

void TownSync::updateClockOffset(uint64_t serverTimeMs)
{
    const double sample = static_cast<double>(serverTimeMs) - static_cast<double>(monotonicNowMs());
    if (!m_hasOffset)
    {
        m_clockOffsetMs = sample;
        m_hasOffset     = true;
    }
    else
    {
        m_clockOffsetMs += (sample - m_clockOffsetMs) * kClockSmoothing;
    }
}

uint64_t TownSync::estimatedServerNowMs() const
{
    const int64_t now  = monotonicNowMs();
    const int64_t est  = now + static_cast<int64_t>(m_clockOffsetMs);
    return est > 0 ? static_cast<uint64_t>(est) : 0;
}

bool TownSync::sampleRemote(const RemotePlayer& player, uint64_t renderTimeMs, Snapshot* out) const
{
    if (player.snapshots.empty())
        return false;

    const auto first = player.snapshots.begin();
    const auto last  = std::prev(player.snapshots.end());

    if (renderTimeMs <= first->first)
    {
        *out = first->second;
        return true;
    }
    if (renderTimeMs >= last->first)
    {
        // 缓冲不足：沿最近速度外推，最多 1 个 tick。
        const double dtMs = std::min<double>(renderTimeMs - last->first, kExtrapolationMs);
        const double dtSec = dtMs / 1000.0;
        Snapshot s         = last->second;
        s.x += static_cast<float>(s.vx * dtSec);
        s.y += static_cast<float>(s.vy * dtSec);
        s.z += static_cast<float>(s.vz * dtSec);
        *out = s;
        return true;
    }

    const auto upper = player.snapshots.upper_bound(renderTimeMs);
    if (upper == player.snapshots.end() || upper == player.snapshots.begin())
    {
        *out = (upper == player.snapshots.end() ? last->second : upper->second);
        return true;
    }

    const auto lower = std::prev(upper);
    const uint64_t gap = upper->first - lower->first;
    if (gap > static_cast<uint64_t>(kSnapGapMs))
    {
        // 状态缺口：直接吸附到新快照，避免跨缺口插值拖尾。
        *out = upper->second;
        return true;
    }

    const float alpha = static_cast<float>(static_cast<double>(renderTimeMs - lower->first) / static_cast<double>(gap));
    Snapshot s;
    s.x = lower->second.x + (upper->second.x - lower->second.x) * alpha;
    s.y = lower->second.y + (upper->second.y - lower->second.y) * alpha;
    s.z = lower->second.z + (upper->second.z - lower->second.z) * alpha;
    s.towardX    = upper->second.towardX;
    s.moving     = upper->second.moving;
    s.motionName = upper->second.motionName;
    *out         = s;
    return true;
}

mugen::FixedVec3 TownSync::toFixedVec3(float x, float y, float z)
{
    return {townPxToFixed(x), townPxToFixed(y), townPxToFixed(z)};
}

}  // namespace gameui
