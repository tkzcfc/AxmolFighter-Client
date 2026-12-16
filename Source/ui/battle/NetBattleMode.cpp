#include "ui/battle/NetBattleMode.h"

#include "axmol.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/render/battle/WorldPresenter.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/net/NetCodec.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/view/WorldView.h"
#include "mugen/core/serialize/ByteBuffer.h"
#include "AppContext.h"
#include "core/event/EventDispatcher.h"
#include "core/event/GameEvents.h"
#include "net/NetAgent.h"
#include "ui/progress/SessionFashionAppearance.h"
#include "ui/widgets/pet/PetLocalState.h"
#include "ui/party/PartyClient.h"
#include "ui/party/PartyWire.h"

#include "imgui.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <set>
#include <utility>

namespace battle_sim = mugen::sim;

namespace gameui
{
namespace
{
// 逻辑帧步长由服务器 frame_ms 决定，渲染插值 alpha 用墙钟帧内进度近似。
constexpr uint32_t kMaxCatchUpFrames = 4;
constexpr double kRejoinTimeoutSeconds = 15.0;
constexpr double kDuelLeaveTimeoutSeconds = 10.0;
// 一秒窗口内最长渲染帧间隔超过该毫秒数时记录一条卡顿日志。
constexpr double kHitchLogThresholdMs = 60.0;

int64_t monotonicNowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// 高精度毫秒计时，仅用于调试统计。
double preciseNowMs()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}
}  // namespace

class NetBattleMode::WorldPresenterHolder
{
public:
    explicit WorldPresenterHolder(ax::Node& root) : root(&root), presenter(std::in_place, root) {}
    ~WorldPresenterHolder()
    {
        // AvatarPresenter::clear 会访问场景节点，必须在摘掉 root 之前销毁 presenter。
        presenter.reset();
        if (root)
            root->removeFromParent();
    }

    ax::Node* root;
    std::optional<mugen::WorldPresenter> presenter;
};

NetBattleMode::NetBattleMode(NetBattleParams params, net::NetAgent& agent)
    : m_params(std::move(params)), m_agent(agent)
{
}

NetBattleMode::~NetBattleMode() = default;

bool NetBattleMode::init(ax::Node& screenRoot)
{
    m_partyIdentity = AppContext::get().gameSession()->party.identity();
    if (!m_params.battleId || !currentParticipation())
    {
        AXLOGW("NetBattleMode: no current admission (battle={})", m_params.battleId);
        return false;
    }
    m_screenRoot = &screenRoot;
    m_presentation.reset();
    m_textRevealed = false;
    m_hud = {};
    m_inputBoundary = {};
    m_sampler.releaseAll();
    m_sampler.resetBaseline(battle_sim::InputDirection::Neutral, battle_sim::InputKey::None);
    registerPushes();
    sendReady();
    AXLOGI("NetBattleMode: ready sent (battle={})", m_params.battleId);
    return true;
}

void NetBattleMode::registerPushes()
{
    m_pushLifetime = std::make_shared<int>(0);
    const std::weak_ptr<void> lifetime = m_pushLifetime;
    m_agent.listenPush([this, lifetime](const PB::Battle::BattleStartPush& push) {
        if (lifetime.expired())
            return;
        onBattleStart(push);
    });
    m_agent.listenPush([this, lifetime](const PB::Battle::BattleFramesPush& push) {
        if (lifetime.expired())
            return;
        deliverFrames(push);
    });
    m_agent.listenPush([this, lifetime](const PB::Battle::BattleSnapshotPush& push) {
        if (lifetime.expired())
            return;
        deliverSnapshot(push);
    });
    m_agent.listenPush([this, lifetime](const PB::Battle::BattleEndPush& push) {
        if (lifetime.expired())
            return;
        onEnd(push);
    });
}

void NetBattleMode::sendReady()
{
    m_rejoinElapsed = 0;
    PB::Battle::BattleReadyReq req;
    req.set_battle_id(m_params.battleId);
    m_agent.notify(req);
}

bool NetBattleMode::validStart(const PB::Battle::BattleStartPush& push, const battle_sim::WorldSetup& setup) const
{
    const bool duel = kind() == NetBattleKind::Duel;
    const auto count = push.slot_count();
    if (!push.start_server_time_ms() || !push.frame_ms() || !count || push.local_slot() >= count ||
        count != m_params.players.size() || count != setup.players.size() ||
        count != static_cast<uint32_t>(push.players_size()) ||
        (duel && count != 2) || (!duel && push.resume()) || (m_params.rejoinIdentity && !push.resume()) ||
        setup.mode != battle_sim::WorldMode::Battle || setup.pvp != duel || setup.roomId != m_params.roomId ||
        setup.roomId <= 0 || setup.copyId != m_params.copyId)
        return false;

    std::string error;
    if (!battle_sim::validateWorldSetup(setup, error))
        return false;
    std::set<int64_t> ids;
    std::set<uint32_t> slots;
    for (const auto& player : push.players())
    {
        const auto slot = player.slot();
        if (slot >= count || !slots.insert(slot).second || player.player_id() <= 0 || !ids.insert(player.player_id()).second)
            return false;
        const auto cls = mugen::character_class::fromId(player.class_id());
        const auto* spec = battle_sim::findPlayerSetup(setup, slot);
        if (!cls || !spec || mugen::character_class::defaultRoleId(*cls) != spec->roleId ||
            spec->roleId != m_params.players[slot].roleId)
            return false;
        if (slot == push.local_slot())
        {
            if (player.player_id() != m_partyIdentity.playerId.value ||
                player.class_id() != AppContext::get().gameSession()->selectedCharacter.classID)
                return false;
        }
        else if (duel && m_params.opponentPlayerId && player.player_id() != m_params.opponentPlayerId)
            return false;
    }
    return true;
}

void NetBattleMode::onBattleStart(const PB::Battle::BattleStartPush& push)
{
    if (!acceptsPush(push.battle_id()) || m_started || hasEnded())
        return;

    battle_sim::WorldSetup setup;
    if (!battle_sim::net::decodeWorldSetup(push.setup(), setup) || !validStart(push, setup))
    {
        failRecovery("invalid battle start");
        return;
    }
    const auto* room = mugen::conf::Config::instance().find<mugen::conf::RoomConfig>(setup.roomId);
    if (!room || room->mapKey.empty())
    {
        failRecovery("invalid battle room");
        return;
    }

    m_localSlot = push.local_slot();
    m_frameMs   = push.frame_ms();

    battle_sim::World world;
    const auto heroes = battle_sim::bootstrapBattle(world, setup);
    if (heroes.size() != setup.players.size() || !battle_sim::view::playerEntity(world, m_localSlot).value)
    {
        failRecovery("battle bootstrap failed");
        return;
    }

    m_originalActors.resize(push.slot_count());
    for (const auto& player : push.players())
    {
        const auto actor = battle_sim::view::playerEntity(world, player.slot());
        const auto owner = battle_sim::view::readAppearanceOwner(world, actor);
        if (!owner || owner->roleId != m_params.players[player.slot()].roleId)
        {
            failRecovery("invalid initial player binding");
            return;
        }
        m_originalActors[player.slot()] = owner->entity;
    }
    m_localPlayer = mugen::sim::view::playerEntity(world, m_localSlot);

    battle_sim::net::NetBattleSyncConfig config;
    config.inputDelayFrames = push.input_delay_frames();
    config.frameMs          = m_frameMs;
    m_sync = std::make_unique<battle_sim::net::NetBattleSync>(m_localSlot, push.slot_count(), config);
    m_sync->session().setSnapshotProbe(this, &NetBattleMode::snapshotProbe);
    m_sync->start(std::move(world), push.start_server_time_ms(), static_cast<uint64_t>(monotonicNowMs()));

    auto* root = ax::Node::create();
    m_screenRoot->addChild(root, 10);
    m_presenter = std::make_unique<WorldPresenterHolder>(*root);
    // loadMap 仍是预载包装；候选暂存与失败保留已发布房间由 WorldPresenter 拥有。
    m_presenter->presenter->loadMap(room->mapKey);
    m_presenter->presenter->prewarmEffects(setup);
    if (m_localPlayer.value != 0)
        m_presenter->presenter->setFollowEntity(m_localPlayer);
    mugen::sim::view::ViewerContext viewer;
    const auto currentViewer = mugen::sim::view::playerEntity(m_sync->session().world(), m_localSlot);
    if (currentViewer.value != 0)
        viewer = currentViewer;
    m_presenter->presenter->setViewerContext(viewer);
    m_presenter->presenter->setPet(resolveFollowPetId());
    m_presenter->presenter->refreshLocalPlayerAppearance(m_sync->session().world());
    applyRemoteAppearances(push);
    subscribeAppearanceEvents();

    // 战斗已在进行（断线重连 / 迟到入座）：世界此刻只是帧 0 的引导状态，紧随其后的快照才是当前帧。
    // 快照到达前不推进、不对账，避免从帧 0 重新模拟到当前帧。
    m_awaitSnapshot = push.resume();
    m_started       = true;
    // 参战者公开名单：槽位/玩家 id/名字原样保留，供队友 HUD 只读投影。
    m_startRoster.clear();
    for (const auto& player : push.players())
        m_startRoster.push_back(NetBattleRosterPlayer{player.slot(), player.player_id(), player.name()});
    m_roster = m_startRoster;
    AXLOGI("NetBattleMode: battle {} started (slot={}/{}, frame_ms={}, delay={}, resume={})",
           m_params.battleId,
           m_localSlot,
           push.slot_count(),
           m_frameMs,
           push.input_delay_frames(),
           push.resume());
}

void NetBattleMode::applyRemoteAppearances(const PB::Battle::BattleStartPush& push)
{
    const auto& world = m_sync->session().world();
    // 外观只影响表现层：按槽位找到对端实体，用服务端下发的外观覆盖职业默认外观。
    for (const auto& player : push.players())
    {
        if (player.slot() == m_localSlot || !player.has_appearance())
            continue;
        const mugen::Entity entity = mugen::sim::view::playerEntity(world, player.slot());
        if (entity.value == 0)
            continue;
        m_presenter->presenter->setEntityAppearance(entity, fashionAppearanceFromTown(player.appearance()));
        m_presenter->presenter->setEntityPet(entity, player.appearance().pet_id());
    }
}

void NetBattleMode::onFrames(const PB::Battle::BattleFramesPush& push)
{
    if (!acceptsPush(push.battle_id()) || !isStarted())
        return;

    const double netBegin        = preciseNowMs();
    const uint64_t resimBefore   = m_sync->session().stats().resimFrames;
    const uint64_t rollbacksBefore = m_sync->session().stats().rollbacks;
    // 回滚在同一帧号上重推：记下回滚前各角色位置，回滚后的差就是这次纠正量，交给表现层平滑消化而不是硬跳。
    std::vector<std::pair<mugen::Entity, mugen::FixedVec3>> rolesBefore;
    collectRolePositions(rolesBefore);

    // 先应用确认输入，再做哈希对账：确认输入触发的回滚会把预测重推到一致状态。
    for (const auto& frame : push.frames())
    {
        if (hasEnded() && frame.frame() > m_ending.endFrame())
            continue;
        battle_sim::FrameInput input;
        if (!battle_sim::net::decodeFrameInput(frame.input(), input) ||
            !m_sync->confirmAuthoritativeFrame(frame.frame(), input))
            AXLOGW("NetBattleMode: rejected authoritative frame {}", frame.frame());
    }

    const auto localNowMs = static_cast<uint64_t>(monotonicNowMs());
    m_sync->onServerClock(push.server_frame(), push.server_time_ms(), localNowMs);
    battle_sim::net::ServerInputFeedback feedback;
    feedback.echoClientTimeMs = push.echo_client_time_ms();
    feedback.slackMin         = push.input_slack_min();
    feedback.slackFrame       = push.input_slack_frame();
    feedback.slackSamples     = push.input_slack_samples();
    feedback.lateInputs       = push.late_inputs();
    const uint32_t leadBefore   = m_sync->inputLeadFrames();
    const uint32_t delayBefore  = m_sync->localInputDelayFrames();
    m_sync->onServerFeedback(feedback, localNowMs);
    if (m_sync->inputLeadFrames() != leadBefore)
        AXLOGI("NetBattleMode: input lead {} -> {} (slack_min={} rtt={}ms late_inputs={})",
               leadBefore,
               m_sync->inputLeadFrames(),
               push.input_slack_min(),
               m_sync->rttMs(),
               m_sync->lateInputs());
    if (m_sync->localInputDelayFrames() != delayBefore)
        AXLOGI("NetBattleMode: local input delay {} -> {} (rtt={}ms lead={})",
               delayBefore,
               m_sync->localInputDelayFrames(),
               m_sync->rttMs(),
               m_sync->inputLeadFrames());

    // 刷新待回滚后再对账，避免用回滚前的陈旧快照误判失步。
    if (!m_sync->flushRollback())
    {
        AXLOGE("NetBattleMode: rollback failed");
        recordNetCallback(preciseNowMs() - netBegin, m_sync->session().stats().resimFrames - resimBefore);
        return;
    }
    const bool rolledBack = m_sync->session().stats().rollbacks != rollbacksBefore;
    if (rolledBack)
        invalidatePresentation();
    if (!hasEnded())
    {
        freezeChangedOccurrence();
        refreshActiveRoster(m_sync->session().world());
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_sync->session().world()));
        if (rolledBack)
            applyRollbackCorrections(rolesBefore);
    }
    for (const auto& hash : push.hashes())
        if ((!hasEnded() || hash.frame() <= m_ending.endFrame()) && m_sync->checkServerHash(hash.frame(), hash.hash()))
        {
            m_resyncPending = true;
            if (!hasEnded())
                sendResync(hash.frame());
        }

    recordNetCallback(preciseNowMs() - netBegin, m_sync->session().stats().resimFrames - resimBefore);
}

void NetBattleMode::collectRolePositions(std::vector<std::pair<mugen::Entity, mugen::FixedVec3>>& out)
{
    mugen::sim::view::collectRolePositions(m_sync->session().world(), out);
}

void NetBattleMode::applyRollbackCorrections(const std::vector<std::pair<mugen::Entity, mugen::FixedVec3>>& before)
{
    std::vector<std::pair<mugen::Entity, mugen::FixedVec3>> after;
    collectRolePositions(after);
    for (const auto& [entity, oldPos] : before)
    {
        for (const auto& [afterEntity, newPos] : after)
        {
            if (afterEntity != entity)
                continue;
            const mugen::VisualPos shift{(newPos.x - oldPos.x).toFloatForRender(), (newPos.y - oldPos.y).toFloatForRender(),
                                         (newPos.z - oldPos.z).toFloatForRender()};
            if (shift.x == 0.0f && shift.y == 0.0f && shift.z == 0.0f)
                break;
            m_presenter->presenter->applyCorrection(entity, shift);
            const float length = std::sqrt(shift.x * shift.x + shift.y * shift.y + shift.z * shift.z);
            if (entity == m_localPlayer)
            {
                ++m_localCorrections;
                m_lastLocalCorrection  = length;
                m_worstLocalCorrection = std::max(m_worstLocalCorrection, length);
            }
            else
            {
                ++m_remoteCorrections;
                m_lastRemoteCorrection  = length;
                m_worstRemoteCorrection = std::max(m_worstRemoteCorrection, length);
            }
            break;
        }
    }
}

int64_t NetBattleMode::simulatedDelayMs(int32_t baseMs)
{
    m_simRng = m_simRng * 1664525u + 1013904223u;
    const int64_t jitter = m_sim.jitterMs > 0 ? static_cast<int64_t>((m_simRng >> 8) % static_cast<uint32_t>(m_sim.jitterMs + 1)) : 0;
    return static_cast<int64_t>(baseMs) + jitter;
}

void NetBattleMode::deliverFrames(const PB::Battle::BattleFramesPush& push)
{
    if (!acceptsPush(push.battle_id()) || !m_started)
        return;
    if (m_sim.downMs <= 0 && m_sim.jitterMs <= 0 && m_inbound.empty())
    {
        onFrames(push);
        return;
    }
    m_lastInboundDueMs = std::max(m_lastInboundDueMs, monotonicNowMs() + simulatedDelayMs(m_sim.downMs));
    m_inbound.push_back({m_lastInboundDueMs, push});
}

void NetBattleMode::deliverSnapshot(const PB::Battle::BattleSnapshotPush& push)
{
    if (!acceptsPush(push.battle_id()) || !m_started)
        return;
    if (m_sim.downMs <= 0 && m_sim.jitterMs <= 0 && m_inbound.empty())
    {
        onSnapshot(push);
        return;
    }
    m_lastInboundDueMs = std::max(m_lastInboundDueMs, monotonicNowMs() + simulatedDelayMs(m_sim.downMs));
    m_inbound.push_back({m_lastInboundDueMs, push});
}

void NetBattleMode::dispatchInputPush(PB::Battle::BattleInputPush push)
{
    if (!canSendInput())
        return;
    if (m_sim.upMs <= 0 && m_sim.jitterMs <= 0 && m_outbound.empty())
    {
        notifyInput(push);
        return;
    }
    m_lastOutboundDueMs = std::max(m_lastOutboundDueMs, monotonicNowMs() + simulatedDelayMs(m_sim.upMs));
    m_outbound.push_back({m_lastOutboundDueMs, std::move(push)});
}

void NetBattleMode::notifyInput(const PB::Battle::BattleInputPush& push)
{
    if (!canSendInput() || push.battle_id() != m_params.battleId)
        return;
#ifdef _AX_TESTS
    ++m_sentInputPushes;
#endif
    m_agent.notify(push);
}

void NetBattleMode::flushSimulatedMessages(int64_t nowMs)
{
    while (!m_inbound.empty() && m_inbound.front().dueMs <= nowMs)
    {
        auto delayed = std::move(m_inbound.front());
        m_inbound.pop_front();
        if (const auto* frames = std::get_if<PB::Battle::BattleFramesPush>(&delayed.push))
            onFrames(*frames);
        else
            onSnapshot(std::get<PB::Battle::BattleSnapshotPush>(delayed.push));
    }
    while (!m_outbound.empty() && m_outbound.front().dueMs <= nowMs)
    {
        auto delayed = std::move(m_outbound.front());
        m_outbound.pop_front();
        notifyInput(delayed.push);
    }
}

bool NetBattleMode::netInfo(BattleNetInfo& out) const
{
    if (!m_started)
        return false;
    out.m_rttMs      = m_sync->rttMs();
    out.m_jitterMs   = m_sync->rttJitterMs();
    out.m_leadFrames = m_sync->inputLeadFrames();
    out.m_frameMs    = m_frameMs;
    out.m_localDelayFrames = m_sync->localInputDelayFrames();
    switch (m_sync->localDelayMode())
    {
    case battle_sim::net::LocalDelayMode::Auto:
        out.m_localDelayMode = "auto";
        break;
    case battle_sim::net::LocalDelayMode::Forced:
        out.m_localDelayMode = "forced";
        break;
    case battle_sim::net::LocalDelayMode::Off:
        out.m_localDelayMode = "off";
        break;
    }
    return true;
}

void NetBattleMode::recordNetCallback(double ms, uint64_t resimFrames)
{
    m_perfWindow.netMsTotal += ms;
    m_perfWindow.netMsMax = std::max(m_perfWindow.netMsMax, ms);
    m_frameResim += resimFrames;
}

void NetBattleMode::snapshotProbe(void* context, bool begin)
{
    auto& mode = *static_cast<NetBattleMode*>(context);
    if (begin)
        mode.m_snapshotBeginMs = preciseNowMs();
    else
    {
        const double elapsed = preciseNowMs() - mode.m_snapshotBeginMs;
        ++mode.m_perfWindow.snapshotClones;
        mode.m_perfWindow.snapshotMsTotal += elapsed;
        mode.m_perfWindow.snapshotMsMax = std::max(mode.m_perfWindow.snapshotMsMax, elapsed);
    }
}

bool NetBattleMode::restoreSnapshot(const PB::Battle::BattleSnapshotPush& push)
{
    mugen::ByteBuffer buffer;
    for (const char byte : push.world())
        buffer.writeByte(static_cast<uint8_t>(byte));
    buffer.writeFinish();
    // resync 会立即替换世界并按本人槽读取输入状态，先在独立世界核对帧号、装配与在场槽。
    battle_sim::World candidate;
    if (!candidate.deserialize(buffer) || !candidate.initialized() || candidate.frame() != push.frame() ||
        battle_sim::net::encodeWorldSetup(candidate.setup()) != battle_sim::net::encodeWorldSetup(world().setup()))
        return false;
    if (kind() == NetBattleKind::Duel && battle_sim::view::readMapPresentation(candidate).roomId != m_params.roomId)
        return false;
    for (const auto& player : m_startRoster)
    {
        const auto entity = battle_sim::view::playerEntity(candidate, player.slot);
        // 组队副本允许其他成员已经由权威帧移除。
        if (!entity.value && kind() == NetBattleKind::PartyDungeon && player.slot != m_localSlot)
            continue;
        if (!entity.value || !battle_sim::view::readEntityRoleInfo(candidate, entity).valid)
            return false;
        const auto owner = battle_sim::view::readAppearanceOwner(candidate, entity);
        if (!owner || owner->entity != m_originalActors[player.slot] ||
            owner->roleId != m_params.players[player.slot].roleId)
            return false;
    }
    buffer.resetPosition();
    return m_sync->resync(push.frame(), buffer, m_sampler);
}

void NetBattleMode::onSnapshot(const PB::Battle::BattleSnapshotPush& push)
{
    if (!acceptsPush(push.battle_id()) || !m_started || (hasEnded() && push.frame() > m_ending.endFrame()))
        return;
    if (!restoreSnapshot(push))
    {
        AXLOGW("NetBattleMode: resync to frame {} failed", push.frame());
        if (m_awaitSnapshot && !hasEnded())
            failRecovery("invalid resume snapshot");
        return;
    }
    m_outbound.clear();
    m_lastOutboundDueMs = 0;
    // resync 已从快照帧重建排程。回退时，旧揭盖帧会误删新排程里的首次按下。
    m_inputAfterFrame = push.frame();
    m_resyncPending = false;
    invalidatePresentation();
    if (!hasEnded())
    {
        m_inputBoundary.resynced(m_sampler, controlsBlocked());
        freezeChangedOccurrence();
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_sync->session().world()));
        refreshActiveRoster(m_sync->session().world());
    }
    // 快照携带服务器当前时间：直接重置时钟，使目标帧立即对齐到快照帧附近
    // （重连时快照帧远大于 0，不能靠平滑偏移慢慢收敛）。
    m_sync->resetClock(push.server_time_ms(), static_cast<uint64_t>(monotonicNowMs()));
    m_awaitSnapshot = false;
    // 同帧或前进的快照同样开启新入口，必须丢弃旧入口已接受的文本。
    if (m_presenter)
    {
        m_presenter->presenter->resetTextPresentation();
        m_presenter->presenter->resetPortalDeniedPresentation();
    }
    AXLOGI("NetBattleMode: resynced to frame {}", push.frame());
}

bool BattleEndingFlow::accept(const PB::Battle::BattleEndPush& push, NetBattleKind kind,
                              std::optional<uint32_t> localSlot, int64_t localPlayerId)
{
    if (ended())
        return false;
    const auto reason = static_cast<Reason>(push.reason());
    Stage next = Stage::Playing;
    switch (reason)
    {
    case Reason::Ko:
    case Reason::Timeout:
        next = Stage::Draining;
        break;
    case Reason::Surrender:
    case Reason::Disconnect:
        next = Stage::Immediate;
        break;
    case Reason::Abort:
        if (localSlot)
            return false;
        next = Stage::Immediate;
        break;
    }
    if (next == Stage::Playing)
        return false;

    // 开始前还没有 local_slot，不能把缺省的 0 当作本人。组队的他人离场只由权威帧移除。
    std::optional<bool> localWin;
    for (const auto& result : push.players())
    {
        if (result.slot() < 0 || (localSlot && static_cast<uint32_t>(result.slot()) != *localSlot) ||
            result.player_id() != localPlayerId || localPlayerId <= 0)
            continue;
        if (localWin.has_value())
            return false;
        localWin = result.win();
    }
    if (!localWin.has_value() && (reason != Reason::Abort || push.players_size() != 0))
        return false;
    m_stage = next;
    m_kind = kind;
    m_reason = reason;
    m_endFrame = push.end_frame();
    m_win = localWin.value_or(false);
    m_draw = next == Stage::Draining && push.winner_camp() == 0;
    return true;
}

std::string_view BattleEndingFlow::dialog() const
{
    if (m_stage == Stage::Failed)
        return "战斗已结束，无法展示终局画面";
    if (m_stage == Stage::Presented && m_kind == NetBattleKind::Duel)
        return m_draw ? "平局" : (m_win ? "胜利" : "失败");
    if (m_stage != Stage::Immediate)
        return {};
    const bool opponent = m_kind == NetBattleKind::Duel && m_win;
    switch (*m_reason)
    {
    case Reason::Abort:
        return "战斗未能开始。没有人准备就绪。";
    case Reason::Disconnect:
        return opponent ? "对方连接中断，本场已结束。" : "连接中断，本场已结束。";
    case Reason::Surrender:
        return opponent ? "对方已投降，本场已结束。" : "你已投降，本场已结束。";
    case Reason::Ko:
    case Reason::Timeout:
        return {};
    }
}

std::vector<battle_sim::PresentationEvent> BattleEndingFlow::throughFrame(
    const std::vector<battle_sim::PresentationEvent>& events, uint64_t frame)
{
    std::vector<battle_sim::PresentationEvent> batch;
    for (const auto& event : events)
        if (event.frame <= frame)
            batch.push_back(event);
    return batch;
}

void BattleEndingFlow::prepare(battle_sim::net::NetBattleSync* sync, bool inboundPending)
{
    if (m_stage != Stage::Draining || inboundPending)
        return;
    // 先消除旧预测。落后时只推进完整权威前缀，超前时从历史复制，不回写会话。
    battle_sim::World exact;
    if (!sync || sync->authoritativeThrough() < m_endFrame || !sync->flushRollback() ||
        !sync->session().advanceTo(m_endFrame) || !sync->copyAuthoritativeWorldAt(m_endFrame, exact) ||
        exact.frame() != m_endFrame)
    {
        m_stage = Stage::Failed;
        return;
    }
    m_player = battle_sim::view::playerEntity(exact, sync->localSlot());
    m_events = throughFrame(sync->session().eventsToPresent(), m_endFrame);
    m_world.emplace(std::move(exact));
    m_stage = Stage::Presenting;
}

battle_sim::view::ViewerContext BattleEndingFlow::viewer() const
{
    if (m_player.value == 0)
        return {};
    return m_player;
}

void BattleEndingFlow::acknowledge(PresentationAck ack, uint64_t revision, BattleHudPublication& hud,
                                   battle_sim::rollback::RollbackSession& session)
{
    if (m_stage != Stage::Presenting)
        return;
    hud.apply(ack, revision, *m_world, m_player, m_events);
    if (ack == PresentationAck::Failed)
        m_stage = Stage::Failed;
    if (ack != PresentationAck::Presented)
        return;
    // 终局之后的预测事件作废。只有确认后才退役整批，防止重试期间丢失。
    session.clearEventsToPresent();
    m_events.clear();
    m_stage = Stage::Presented;
}

bool NetBattleMode::currentParticipation() const
{
    if (m_invalidated || !m_partyIdentity.playerId.value)
        return false;
    const auto& session = *AppContext::get().gameSession();
    const auto& party = session.party;
    if (!party.matches(m_partyIdentity) || session.account.playerID != m_partyIdentity.playerId.value ||
        session.selectedCharacterID != m_partyIdentity.characterId ||
        session.selectedCharacter.characterID != m_partyIdentity.characterId ||
        (m_params.rejoinIdentity && *m_params.rejoinIdentity != m_partyIdentity))
        return false;
    const auto& active = party.dungeonParticipation();
    if (kind() == NetBattleKind::Duel)
        return !active;
    return !m_params.rejoinIdentity && active && active->battleId == m_params.battleId &&
           active->runId == m_params.partyDungeonId && active->copyId == m_params.copyId;
}

bool NetBattleMode::acceptsPush(uint32_t battleId) const
{
    return battleId == m_params.battleId && !m_recoveryFailed && currentParticipation() &&
           (!hasEnded() || m_ending.stage() == BattleEndingFlow::Stage::Draining);
}

void NetBattleMode::invalidateSession()
{
    if (m_invalidated)
        return;
    m_invalidated = true;
    if (m_presenter)
        m_presentation.invalidate(*m_presenter->presenter);
    m_pushLifetime.reset();
    m_partyLeave.reset();
    m_inbound.clear();
    m_outbound.clear();
    m_textRevealed = false;
    m_inputBoundary.freeze(m_sampler, m_touchInput);
    m_inputBoundary = {};
}

void NetBattleMode::failRecovery(const char* reason)
{
    if (hasEnded() || m_recoveryFailed)
        return;
    AXLOGE("NetBattleMode: recovery failed (battle={}, reason={})", m_params.battleId, reason);
    m_recoveryFailed = true;
    m_inbound.clear();
    m_outbound.clear();
    m_inputBoundary.freeze(m_sampler, m_touchInput);
}

BattleDelivery NetBattleMode::delivery() const
{
    auto result = m_presentation.delivery();
    if (!hasEnded())
        return result;

    // 普通候选的失败记录留给精确终帧核对，不能提前判定终局失败或开放重建。
    result.retryable = false;
    if (m_ending.stage() == BattleEndingFlow::Stage::Draining)
        result.ack = PresentationAck::Preparing;
    else if (m_ending.stage() == BattleEndingFlow::Stage::Failed)
        result.ack = PresentationAck::Failed;
    return result;
}

void NetBattleMode::onLoadingRevealed()
{
    acknowledgeReveal(delivery().batch);
}

void NetBattleMode::acknowledgeReveal(uint64_t batch)
{
    if (!m_hud.published() || !presentationReady() || batch != delivery().batch)
        return;
    m_presentation.reveal(batch);
    if (m_textRevealed || m_presentation.frozen())
        return;
    m_inputAfterFrame = m_sync->session().currentFrame();
    m_inputBoundary.freeze(m_sampler, m_touchInput);
    m_textRevealed = currentParticipation();
}

bool NetBattleMode::retryPresentation(uint64_t candidate)
{
    return isStarted() && !hasEnded() && currentParticipation() && !leavePending() && !leaveUnknown() &&
           m_presentation.retry(*m_presenter->presenter, candidate);
}

bool NetBattleMode::controlsBlocked() const
{
    // 已揭盖的同入口纠正只撤销候选。下一次实际交付前保留物理按住与快照基线。
    const bool waiting = m_presentation.frozen() && (!m_textRevealed || delivery().candidate != 0);
    return m_controlsBlocked || waiting || m_hud.frozen() || m_occurrenceFrozen ||
           m_leaveSent || (m_partyLeave && *m_partyLeave != PartyLeave::Rejected);
}

void NetBattleMode::setControlsBlocked(bool blocked)
{
    const bool wasBlocked = controlsBlocked();
    m_controlsBlocked = blocked;
    if (blocked && !wasBlocked)
        m_inputBoundary.freeze(m_sampler, m_touchInput);
}

void NetBattleMode::invalidatePresentation()
{
    // 同图同帧的纠正也会替换未交付事件，已消费记录仍属于本场。
    if (delivery().awaitingReveal)
        m_occurrenceFrozen = true;
    m_presentation.invalidate(*m_presenter->presenter);
}

bool NetBattleMode::canSendInput() const
{
    // 已揭盖后换房仍需送出一次 Neutral，包括冻结前已提交的按键松开。
    return m_textRevealed && m_hud.published() && isStarted() && !hasEnded() && currentParticipation() &&
           localPlayer().value != 0;
}

bool NetBattleMode::canSubmitInput() const
{
    return canSendInput() && !controlsBlocked() && presentationReady();
}

void NetBattleMode::onEnd(const PB::Battle::BattleEndPush& push)
{
    if (push.battle_id() != m_params.battleId || hasEnded() || !currentParticipation())
        return;
    const auto slot = m_started ? std::optional<uint32_t>{m_localSlot} : std::nullopt;
    if (!m_ending.accept(push, kind(), slot, m_partyIdentity.playerId.value))
        return;
    m_outbound.clear();
    m_inputBoundary.freeze(m_sampler, m_touchInput);
    if (m_ending.stage() != BattleEndingFlow::Stage::Draining)
        m_inbound.clear();
    else if (m_presenter)
        invalidatePresentation();
    AXLOGI("NetBattleMode: battle {} ended winner_camp={} reason={} end_frame={}",
           m_params.battleId,
           push.winner_camp(),
           push.reason(),
           push.end_frame());
}

void NetBattleMode::updateEnding(float delta)
{
    using Stage = BattleEndingFlow::Stage;
    if (m_ending.stage() == Stage::Draining)
    {
        m_ending.prepare(isStarted() && !m_resyncPending ? m_sync.get() : nullptr, !m_inbound.empty());
        if (m_ending.stage() == Stage::Failed)
            AXLOGE("NetBattleMode: authoritative final frame {} unavailable (battle={})", m_ending.endFrame(),
                   m_params.battleId);
        if (m_ending.stage() == Stage::Presenting)
        {
            // 同帧纠正也需重新建立姿态，不能沿用预测的插值、位置平滑和文字。
            auto& presenter = *m_presenter->presenter;
            presenter.resetTextPresentation();
            presenter.resetPortalDeniedPresentation();
            presenter.setFollowEntity(m_ending.player());
            presenter.setViewerContext(m_ending.viewer());
        }
    }
    if (m_ending.stage() != Stage::Presenting)
        return;
    auto& presenter = *m_presenter->presenter;
    const auto ack = m_presentation.present(presenter, m_ending.events(), m_ending.world(), 1.0f, delta);
    m_ending.acknowledge(ack, presenter.publishedRevision(), m_hud, m_sync->session());
    if (m_ending.stage() == Stage::Failed)
        AXLOGE("NetBattleMode: final presentation failed (battle={}, frame={})", m_params.battleId, m_ending.endFrame());
    if (m_ending.stage() == Stage::Presented)
    {
        m_occurrenceFrozen = false;
        refreshActiveRoster(m_ending.world());
    }
}

void NetBattleMode::sendInputPush()
{
    if (!canSendInput())
        return;
    PB::Battle::BattleInputPush push;
    push.set_battle_id(m_params.battleId);
    push.set_ack_frame(static_cast<uint32_t>(m_sync->session().confirmedFrame()));
    push.set_client_time_ms(static_cast<uint64_t>(monotonicNowMs()));

    std::vector<std::pair<uint64_t, battle_sim::PlayerInput>> inputs;
    m_sync->collectPendingInputs(inputs);
    for (auto& [frame, input] : inputs)
    {
        if (frame <= m_inputAfterFrame)
            continue;
        auto* entry = push.add_inputs();
        entry->set_frame(static_cast<uint32_t>(frame));
        entry->set_input(battle_sim::net::encodePlayerInput(input));
    }

    std::vector<std::pair<uint64_t, uint64_t>> hashes;
    m_sync->collectClientHashes(hashes);
    for (const auto& [frame, hash] : hashes)
    {
        auto* entry = push.add_client_hashes();
        entry->set_frame(static_cast<uint32_t>(frame));
        entry->set_hash(hash);
    }

    dispatchInputPush(std::move(push));
}

void NetBattleMode::sendResync(uint32_t frame)
{
    PB::Battle::BattleResyncReq req;
    req.set_battle_id(m_params.battleId);
    req.set_frame(frame);
    m_agent.notify(req);
    ++m_resyncRequests;
    AXLOGW("NetBattleMode: hash mismatch at frame {}, requesting resync", frame);
}

bool NetBattleMode::partyLeaveRejected() const
{
    return !hasEnded() && m_partyLeave && *m_partyLeave == PartyLeave::Rejected && currentParticipation() &&
           !AppContext::get().gameSession()->party.dungeonParticipation()->leavePending;
}

bool NetBattleMode::leaveUnknown() const
{
    if (hasEnded() || !currentParticipation())
        return false;
    if (kind() == NetBattleKind::PartyDungeon)
        return m_partyLeave && *m_partyLeave == PartyLeave::Unknown;
    return m_leaveSent && (m_duelSendFailed || m_duelLeaveElapsed >= kDuelLeaveTimeoutSeconds);
}

bool NetBattleMode::leavePending() const
{
    if (hasEnded() || !currentParticipation())
        return false;
    if (kind() == NetBattleKind::Duel)
        return m_leaveSent && !leaveUnknown();
    return AppContext::get().gameSession()->party.dungeonParticipation()->leavePending ||
           (m_partyLeave && (*m_partyLeave == PartyLeave::Pending || *m_partyLeave == PartyLeave::Accepted));
}

void NetBattleMode::sendPartyLeave(std::function<void(const PartyOpResult&)> callback)
{
    AppContext::get().partyClient()->leaveParty(std::move(callback));
}

void NetBattleMode::sendDuelLeave(const PB::Battle::BattleLeaveReq& request)
{
    // 单向通知没有响应，连接不可用时直接交给恢复流程，其他情况只等权威终局。
    const auto* client = AppContext::get().netClient();
    if (!client || !client->isConnected())
    {
        m_duelSendFailed = true;
        return;
    }
    m_agent.notify(request);
}

void NetBattleMode::requestLeave()
{
    if (hasEnded() || recoveryFailed() || !currentParticipation() || leavePending() || leaveUnknown())
        return;
    if (!controlsBlocked())
        m_inputBoundary.freeze(m_sampler, m_touchInput);
    if (m_params.kind == NetBattleKind::PartyDungeon)
    {
        m_partyLeave = std::make_shared<PartyLeave>(PartyLeave::Pending);
        sendPartyLeave([attempt = std::weak_ptr(m_partyLeave)](const PartyOpResult& result) {
            auto state = attempt.lock();
            if (!state || *state != PartyLeave::Pending)
                return;
            // 本地保留码也用于传输失败，无法证明服务端拒绝。
            if (result.accepted())
                *state = PartyLeave::Accepted;
            else
            {
                *state = result.code == kPartyLocalRejected ? PartyLeave::Unknown : PartyLeave::Rejected;
                AXLOGW("NetBattleMode: party leave not confirmed (code={})", result.code);
            }
        });
        return;
    }
    m_leaveSent = true;
    PB::Battle::BattleLeaveReq req;
    req.set_battle_id(m_params.battleId);
    sendDuelLeave(req);
    if (!m_duelSendFailed)
        AXLOGI("NetBattleMode: leave requested (battle={})", m_params.battleId);
}

void NetBattleMode::requestRevive()
{
    if (m_params.kind != NetBattleKind::PartyDungeon || !canSubmitInput())
        return;
    const auto& party = AppContext::get().gameSession()->party;
    if (party.dungeonParticipation()->leavePending)
        return;
    PB::Battle::BattleReviveReq req;
    req.set_battle_id(m_params.battleId);
    m_agent.notify(req);
    AXLOGI("NetBattleMode: revive requested (battle={})", m_params.battleId);
}

void NetBattleMode::onUpdate(float delta)
{
    if (m_leaveSent && !hasEnded())
        m_duelLeaveElapsed += std::max(0.0f, delta);
    if (!m_screenRoot || recoveryFailed())
        return;
    if (!currentParticipation())
    {
        invalidateSession();
        return;
    }
    flushSimulatedMessages(monotonicNowMs());
    if (hasEnded())
    {
        updateEnding(delta);
        return;
    }
    if (!isStarted())
    {
        if (m_params.rejoinIdentity && !recoveryFailed())
        {
            m_rejoinElapsed += std::max(0.0f, delta);
            if (m_rejoinElapsed >= kRejoinTimeoutSeconds)
                failRecovery("resume timed out");
        }
        return;
    }

    const double simBegin = preciseNowMs();
    const auto nowMs      = static_cast<uint64_t>(monotonicNowMs());
    const uint64_t target = m_sync->targetFrame(nowMs);
    uint32_t catchUp      = 0;
    bool advanced         = false;
    // 每个帧号只生成并提交一次输入：先确认预测窗口还允许推进，再采样按键，
    // 避免被停顿的帧把按下/松开边沿吞掉。输入领先量缩小时 target 低于当前帧，此处自然等待。
    // 采样结果由 NetBattleSync 安排到「本帧 + 本地输入延迟 D」帧生效并提前发出，本帧自身用此前安排的输入。
    while (m_sync->session().currentFrame() < target && catchUp < kMaxCatchUpFrames && m_sync->session().admitAdvance())
    {
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_sync->session().world()));
        const uint64_t frame = m_sync->session().currentFrame() + 1;
        // 开局校准与领先量增大后的追帧期间，这些帧的输入送到服务器时早已过期；此时不采样控制，
        // 按键状态保留，追上之后的第一帧照常发出，避免角色起步即被服务器改写、回滚拉回。
        // D 刚减小时本帧的生效帧已被占用，同样跳过一次采样（按键状态保留到下一帧）。
        if (canSendInput())
        {
            std::optional<battle_sim::PlayerInput> input;
            if (m_sync->inputReady(nowMs, frame))
            {
                input = m_inputBoundary.pendingNeutral(m_localSlot);
                if (!input && canSubmitInput())
                    input = m_sampler.sample(m_localSlot);
                if (input)
                    m_inputBoundary.submitted(*input);
            }
            m_sync->submitLocalInput(frame, std::move(input));
        }
        if (!m_sync->session().tick())
            break;  // 仅在待回滚无法执行时发生，预测窗口耗尽已由 admitAdvance 提前挡住。
        freezeChangedOccurrence();
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_sync->session().world()));
        advanced = true;
        ++catchUp;
    }
    if (advanced)
        sendInputPush();
    refreshActiveRoster(m_sync->session().world());
    {
        const double simMs = preciseNowMs() - simBegin;
        m_perfWindow.simMsTotal += simMs;
        m_perfWindow.simMsMax = std::max(m_perfWindow.simMsMax, simMs);
        m_perfWindow.tickedFrames += catchUp;
        if (catchUp > 1)
            m_perfWindow.catchUpFrames += catchUp - 1;
        m_perfWindow.maxTicksInFrame = std::max(m_perfWindow.maxTicksInFrame, catchUp);
    }

    // 渲染插值进度：从本帧逻辑 tick 起算（与 tick 同相），tick 迟到时停在 1，不回绕。
    const float step = static_cast<float>(m_frameMs) / 1000.0f;
    m_tickAlpha.onRenderFrame(delta, advanced);

    auto& session = m_sync->session();
    const double presentBegin = preciseNowMs();
    mugen::sim::view::ViewerContext viewer;
    const auto currentViewer = mugen::sim::view::playerEntity(session.world(), m_localSlot);
    if (currentViewer.value != 0)
        viewer = currentViewer;
    m_presenter->presenter->setViewerContext(viewer);
    const bool wasBlocked = controlsBlocked();
    const auto ack = m_presentation.present(*m_presenter->presenter, session.eventsToPresent(), session.world(),
                                            m_tickAlpha.alpha(step), delta);
    applyPresentationAck(ack);
    if (!wasBlocked && controlsBlocked())
        m_inputBoundary.freeze(m_sampler, m_touchInput);
    const double presentMs = preciseNowMs() - presentBegin;
    m_perfWindow.presentMsTotal += presentMs;
    m_perfWindow.presentMsMax = std::max(m_perfWindow.presentMsMax, presentMs);
    finishRenderFrame(delta);
}

void NetBattleMode::finishRenderFrame(float delta)
{
    ++m_perfWindow.renderFrames;
    m_perfWindow.deltaMsMax = std::max(m_perfWindow.deltaMsMax, static_cast<double>(delta) * 1000.0);
    m_perfWindow.maxResimInFrame = std::max(m_perfWindow.maxResimInFrame, static_cast<uint32_t>(m_frameResim));
    m_frameResim = 0;

    m_perfWindowElapsed += delta;
    if (m_perfWindowElapsed < 1.0f)
        return;
    // 一秒窗口结束：回滚计数取会话累计统计的差值，其余由逐帧累计。
    const auto& stats = m_sync->session().stats();
    m_perfWindow.rollbacks           = stats.rollbacks - m_perfStatsBase.rollbacks;
    m_perfWindow.resimFrames         = stats.resimFrames - m_perfStatsBase.resimFrames;
    m_perfWindow.mispredictions      = stats.mispredictions - m_perfStatsBase.mispredictions;
    m_perfWindow.localMispredictions = stats.localMispredictions - m_perfStatsBase.localMispredictions;
    m_perfWindow.stalls              = stats.stalls - m_perfStatsBase.stalls;
    m_perfStatsBase                  = stats;
    // 一秒内出现过明显卡顿才记一行日志（最多每秒一条），附各阶段最大耗时便于定位。
    if (m_perfWindow.deltaMsMax > kHitchLogThresholdMs)
        AXLOGW("NetBattleMode: slow frame in last 1s: worst={:.1f}ms sim_max={:.2f}ms net_max={:.2f}ms "
               "present_max={:.2f}ms snapshot_max={:.2f}ms resim_max={} rollbacks={}",
               m_perfWindow.deltaMsMax,
               m_perfWindow.simMsMax,
               m_perfWindow.netMsMax,
               m_perfWindow.presentMsMax,
               m_perfWindow.snapshotMsMax,
               m_perfWindow.maxResimInFrame,
               m_perfWindow.rollbacks);
    m_perfLast                       = m_perfWindow;
    m_perfWorst.deltaMsMax           = std::max(m_perfWorst.deltaMsMax, m_perfWindow.deltaMsMax);
    m_perfWorst.maxResimInFrame      = std::max(m_perfWorst.maxResimInFrame, m_perfWindow.maxResimInFrame);
    m_perfWorst.maxTicksInFrame      = std::max(m_perfWorst.maxTicksInFrame, m_perfWindow.maxTicksInFrame);
    m_perfWorst.simMsMax             = std::max(m_perfWorst.simMsMax, m_perfWindow.simMsMax);
    m_perfWorst.netMsMax             = std::max(m_perfWorst.netMsMax, m_perfWindow.netMsMax);
    m_perfWorst.presentMsMax         = std::max(m_perfWorst.presentMsMax, m_perfWindow.presentMsMax);
    m_perfWorst.snapshotMsMax        = std::max(m_perfWorst.snapshotMsMax, m_perfWindow.snapshotMsMax);
    m_perfWindow                     = {};
    m_perfWindowElapsed              = 0.0f;
}

void NetBattleMode::setKey(mugen::sim::InputKey key, bool down, mugen::sim::InputSource source, uint32_t physicalId)
{
    if (!isStarted() || !currentParticipation() || (down && !canSubmitInput()))
        return;
    if (source == mugen::sim::InputSource::Touch)
    {
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_sync->session().world()));
        m_touchInput.setKey(key, down);
    }
    else
        m_sampler.setKey(key, down, source, physicalId);
}

void NetBattleMode::setDirectionKey(mugen::sim::DirectionKey key, bool down, mugen::sim::InputSource source,
                                    uint32_t physicalId)
{
    if (!isStarted() || !currentParticipation() || (down && !canSubmitInput()))
        return;
    if (source == mugen::sim::InputSource::Touch)
    {
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_sync->session().world()));
        m_touchInput.setDirectionKey(key, down);
    }
    else
        m_sampler.setDirectionKey(key, down, source, physicalId);
}

void NetBattleMode::onExit()
{
    invalidateSession();
    // 离开界面不发投降；副本失联成员由权威帧移除，不在该次运行中重连补位。
    // 只有玩家显式点击投降才发送 BattleLeaveReq（requestLeave）。
    if (auto* ed = AppContext::get().eventDispatcher())
        ed->unsubscribeAll(this);
    // 世界与表现层由析构函数释放（m_presenter 摘除根节点、m_sync 释放世界），
    // 保持 world() 在 HUD 关闭前始终有效。
    if (m_presenter)
        m_presenter->presenter->resetTextPresentation();
    m_textRevealed = false;
    m_hud = {};
    m_inputBoundary = {};
    m_started     = false;
    m_screenRoot  = nullptr;
}

void NetBattleMode::refreshActiveRoster(const battle_sim::World& source)
{
    if (m_params.kind != NetBattleKind::PartyDungeon)
        return;
    std::vector<std::uint32_t> activeSlots;
    for (const auto& player : m_startRoster)
        if (mugen::sim::view::playerEntity(source, player.slot).value != 0)
            activeSlots.push_back(player.slot);
    m_roster = projectPartyBattleRoster(m_startRoster, activeSlots);
    if (!hasEnded() && localPlayer().value == 0)
    {
        m_touchInput.cancel();
        m_outbound.clear();
    }
}

std::int64_t NetBattleMode::captainPlayerId() const noexcept
{
    if (m_params.kind != NetBattleKind::PartyDungeon)
        return m_params.captainPlayerId;
    const auto& party = AppContext::get().gameSession()->party;
    if (!party.matches(m_partyIdentity) || !partyActive(party.state()))
        return 0;
    return party.state().leaderPlayerId.value;
}

std::uint64_t NetBattleMode::textEpoch() const noexcept
{
    return m_presenter ? m_presenter->presenter->textEpoch() : 0;
}

std::vector<mugen::sim::PresentationEvent> NetBattleMode::takeTextBatch()
{
    // 揭盖前的破坏性读取必须保持表现层待交付队列不变。
    if (!textPresentationRevealed() || !m_presenter)
        return {};
    return m_presenter->presenter->takeTextBatch();
}

bool NetBattleMode::presentationReady() const
{
    if (!currentParticipation() || m_hud.frozen() || m_occurrenceFrozen ||
        (hasEnded() && m_ending.stage() != BattleEndingFlow::Stage::Presented))
        return false;
    return isStarted() && m_presenter && m_presenter->presenter->presentationReady();
}

void NetBattleMode::subscribeAppearanceEvents()
{
    auto* ed = AppContext::get().eventDispatcher();
    if (!ed)
        return;
    auto refresh = [this]() { refreshLocalAppearance(); };
    ed->subscribe(game::GameEvent::FashionWornChanged, this, refresh);
    ed->subscribe(game::GameEvent::ProfessionAppearanceChanged, this, refresh);
    ed->subscribe(game::GameEvent::ArmamentAppearanceChanged, this, refresh);
}

void NetBattleMode::refreshLocalAppearance()
{
    if (!m_started || hasEnded() || recoveryFailed() || !currentParticipation())
        return;
    m_presenter->presenter->refreshLocalPlayerAppearance(m_sync->session().world());
}

int32_t NetBattleMode::resolveFollowPetId() const
{
    const int32_t activeId = PetLocalState::instance().activeId();
    return activeId > 0 ? activeId : 17102;
}

const battle_sim::World& NetBattleMode::world() const
{
    if (m_ending.stage() == BattleEndingFlow::Stage::Presented)
        return m_ending.world();
    return m_sync->session().world();
}

void NetBattleMode::freezeChangedOccurrence()
{
    // 快照、回滚和追帧均可能在下一次表现确认前切换入口。冻结只在首次跨越入口时触发。
    if (!m_hud.published() || m_hud.frozen() || m_occurrenceFrozen)
        return;
    const auto live = battle_sim::view::readMapPresentation(m_sync->session().world());
    if (live == battle_sim::view::readMapPresentation(m_hud.world()))
        return;
    if (!controlsBlocked())
        m_inputBoundary.freeze(m_sampler, m_touchInput);
    m_occurrenceFrozen = true;
}

void NetBattleMode::applyPresentationAck(PresentationAck ack)
{
    auto& session = m_sync->session();
    const auto revision = m_presenter->presenter->publishedRevision();
    m_hud.apply(ack, revision, session.world(), localPlayer(), session.eventsToPresent());
    // 已确认发布，或 HUD 自身已进入冻结状态并接管重试。
    m_occurrenceFrozen = false;
    if (ack == PresentationAck::Presented)
        session.clearEventsToPresent();
}

const battle_sim::World& NetBattleMode::hudWorld() const
{
    if (m_hud.published())
        return m_hud.world();
    return world();
}

mugen::Entity NetBattleMode::hudLocalPlayer() const
{
    if (m_hud.published())
        return m_hud.player();
    return localPlayer();
}

mugen::Entity NetBattleMode::localPlayer() const
{
    // 网络 World 尚未建立时没有可用的本地入口身份。
    if (!m_sync)
        return {};
    return battle_sim::view::playerEntity(world(), m_localSlot);
}

void NetBattleMode::renderDebugPanel(const std::function<void()>& onLeave)
{
    if (!m_started || hasEnded())
        return;

    const auto& session = m_sync->session();
    const auto& stats   = session.stats();
    const uint64_t current   = session.currentFrame();
    const uint64_t confirmed = session.confirmedFrame();

    ImGui::SetNextWindowPos(ImVec2(20.0f, 60.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(360.0f, 480.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("联网战斗");
    // 最醒目的一行：到战斗服务器的延迟，再附输入领先量。
    BattleNetInfo net;
    netInfo(net);
    BattleDebugPanel::renderNetLatency(net);
    ImGui::Separator();
    ImGui::Text("battle=%u slot=%u", m_params.battleId, m_localSlot);
    ImGui::Text("frame=%llu confirmed=%llu ahead=%llu",
                static_cast<unsigned long long>(current),
                static_cast<unsigned long long>(confirmed),
                static_cast<unsigned long long>(m_sync->aheadFrames()));
    if (m_sync->lateInputs() > 0)
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f),
                           "late inputs=%u (last slack=%d)",
                           m_sync->lateInputs(),
                           m_sync->lastSlackFrames());
    else
        ImGui::Text("late inputs=0 (last slack=%d)", m_sync->lastSlackFrames());
    ImGui::Text("local hero corrections=%u last=%.1f worst=%.1f",
                m_localCorrections,
                m_lastLocalCorrection,
                m_worstLocalCorrection);
    ImGui::Text("remote hero corrections=%u last=%.1f worst=%.1f (smoothed)",
                m_remoteCorrections,
                m_lastRemoteCorrection,
                m_worstRemoteCorrection);
    ImGui::Text("rollbacks=%llu stalls=%llu mispredict=%llu (local=%llu remote=%llu) resync=%u",
                static_cast<unsigned long long>(stats.rollbacks),
                static_cast<unsigned long long>(stats.stalls),
                static_cast<unsigned long long>(stats.mispredictions),
                static_cast<unsigned long long>(stats.localMispredictions),
                static_cast<unsigned long long>(stats.remoteMispredictions),
                m_resyncRequests);
    ImGui::Text("clock_offset=%lldms", static_cast<long long>(m_sync->clockOffsetMs()));

    // 最近一个完整一秒窗口：用来判断卡顿来自回滚 / 模拟还是表现层。
    const auto& win = m_perfLast;
    const double frames = win.renderFrames > 0 ? static_cast<double>(win.renderFrames) : 1.0;
    ImGui::Separator();
    ImGui::Text("last 1s: render=%u fps, worst frame=%.1fms", win.renderFrames, win.deltaMsMax);
    ImGui::Text("rollbacks=%llu resim=%llu (max %u in one frame) mispredict=%llu",
                static_cast<unsigned long long>(win.rollbacks),
                static_cast<unsigned long long>(win.resimFrames),
                win.maxResimInFrame,
                static_cast<unsigned long long>(win.mispredictions));
    if (win.localMispredictions > 0)
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.3f, 1.0f),
                           "local input rewritten by server x%llu (late input?)",
                           static_cast<unsigned long long>(win.localMispredictions));
    ImGui::Text("ticks=%u catch-up=%u (max %u/frame) stalls=%llu",
                win.tickedFrames,
                win.catchUpFrames,
                win.maxTicksInFrame,
                static_cast<unsigned long long>(win.stalls));
    ImGui::Text("sim    avg=%.3fms max=%.3fms", win.simMsTotal / frames, win.simMsMax);
    ImGui::Text("net    sum=%.3fms max=%.3fms (confirm + rollback)", win.netMsTotal, win.netMsMax);
    ImGui::Text("present avg=%.3fms max=%.3fms", win.presentMsTotal / frames, win.presentMsMax);
    ImGui::Text("snapshot count=%llu avg=%.3fms max=%.3fms (included in sim/net)",
                static_cast<unsigned long long>(win.snapshotClones),
                win.snapshotClones ? win.snapshotMsTotal / static_cast<double>(win.snapshotClones) : 0.0,
                win.snapshotMsMax);
    ImGui::Separator();
    ImGui::Text("worst: frame=%.1fms resim/frame=%u ticks/frame=%u", m_perfWorst.deltaMsMax, m_perfWorst.maxResimInFrame, m_perfWorst.maxTicksInFrame);
    ImGui::Text("worst: sim=%.3fms net=%.3fms present=%.3fms", m_perfWorst.simMsMax, m_perfWorst.netMsMax, m_perfWorst.presentMsMax);
    ImGui::Text("worst: snapshot=%.3fms", m_perfWorst.snapshotMsMax);
    ImGui::Separator();
    // 调试：本地输入延迟 D（输入晚 D 帧在本地生效，换取客户端少领先 D 帧、对端被回滚拉回的距离变小）。
    ImGui::TextUnformatted("本地输入延迟(调试)");
    bool delayChanged = ImGui::RadioButton("自动", &m_delayModeUi, 0);
    ImGui::SameLine();
    delayChanged |= ImGui::RadioButton("固定", &m_delayModeUi, 1);
    ImGui::SameLine();
    delayChanged |= ImGui::RadioButton("关闭", &m_delayModeUi, 2);
    delayChanged |= ImGui::SliderInt("固定帧数", &m_delayForcedUi, 0, 10);
    if (delayChanged)
    {
        constexpr battle_sim::net::LocalDelayMode kModes[] = {battle_sim::net::LocalDelayMode::Auto,
                                                              battle_sim::net::LocalDelayMode::Forced,
                                                              battle_sim::net::LocalDelayMode::Off};
        m_sync->setLocalDelayMode(kModes[m_delayModeUi], static_cast<uint32_t>(m_delayForcedUi));
    }
    ImGui::Separator();
    // 调试：本机复现高延迟。额外延迟只作用于本客户端收发的战斗消息，面板上的 RTT 会包含它。
    ImGui::TextUnformatted("模拟延迟(调试，0=关闭)");
    ImGui::SliderInt("上行额外延迟 ms", &m_sim.upMs, 0, 500);
    ImGui::SliderInt("下行额外延迟 ms", &m_sim.downMs, 0, 500);
    ImGui::SliderInt("抖动 ms", &m_sim.jitterMs, 0, 200);
    ImGui::Separator();
    if (ImGui::Button("投降", ImVec2(-1, 0)))
        onLeave();
    ImGui::End();
    m_debugPanel.renderNet(m_sync->session().world(), net);
}

}  // namespace gameui
