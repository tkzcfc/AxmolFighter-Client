#include "PartySession.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace gameui
{
namespace
{
// 与 NetAgent::call 默认超时一致；这是未获服务端回执时的本地发送期限，不代替服务端 TTL。
constexpr std::uint32_t kActionResponseTimeoutMs = 10000;
}

PartySessionIdentity PartySession::begin(PartyPlayerId playerId, std::int64_t characterId)
{
    clear();
    m_identity.playerId = playerId;
    m_identity.characterId = characterId;
    return m_identity;
}

void PartySession::clear() noexcept
{
    ++m_identity.generation;
    m_identity.playerId = {};
    m_identity.characterId = 0;
    m_store.clear();
    m_invitation.reset();
    m_joinRequests.clear();
    m_queueLeader = {};
    m_queueParty = {};
    m_seenInvitations.clear();
    m_seenJoinRequests.clear();
    m_pendingJoin.reset();
    m_outgoingActions.clear();
    m_knownLeaders.clear();
    m_requestOwners.clear();
    m_requestDeadlines.clear();
    m_elapsedMs = 0;
    m_consumedActions.clear();
    clearDungeon();
    ++m_changeSequence;
}

void PartySession::clearDungeon() noexcept
{
    m_dungeonLedger = PartyDungeonLedger{};
    m_acknowledgedDungeon.reset();
    m_dungeonParticipation.reset();
    m_launch.reset();
    m_returns.clear();
}

bool PartySession::matches(PartySessionIdentity identity) const noexcept
{
    return identity.playerId.value > 0 && identity.characterId > 0 && m_identity == identity;
}

void PartySession::reconcileJoinQueue()
{
    const PartyState& state = m_store.state();
    // 审批队列只属于当前队伍的空闲队长：墓碑、换队、换队长或进副本都立即作废。
    const bool mine = partyCanRecruit(state, m_identity.playerId);
    const bool sameParty = !m_joinRequests.empty() && m_joinRequests.front().partyId == state.partyId;
    if (mine && sameParty && m_queueLeader == m_identity.playerId && m_queueParty == state.partyId)
        return;
    if (!m_joinRequests.empty())
    {
        for (const auto& request : m_joinRequests)
            if (request.partyId == state.partyId && partyActive(state) && !state.inDungeon &&
                state.leaderPlayerId != m_identity.playerId)
                m_requestOwners[request.requestId] = {};
        m_joinRequests.clear();
        ++m_changeSequence;
    }
    m_queueLeader = mine ? m_identity.playerId : PartyPlayerId{};
    m_queueParty = mine ? state.partyId : PartyId{};
}

bool PartySession::receiveState(PartySessionIdentity identity, PartyState state, PartyStateError& error)
{
    error = PartyStateError::None;
    if (!matches(identity))
        return false;
    const bool changed = state != m_store.state();
    if (!m_store.replace(std::move(state), error))
        return false;
    if (partyActive(m_store.state()))
    {
        // 已在队中：旧邀请一律作废。
        m_invitation.reset();
        reconcileJoinQueue();
    }
    else if (!m_joinRequests.empty())
    {
        // 墓碑/空态：审批队列随队伍一并作废。
        for (const auto& request : m_joinRequests)
            m_requestOwners[request.requestId] = m_identity.playerId;
        m_joinRequests.clear();
        m_queueLeader = {};
        m_queueParty = {};
        ++m_changeSequence;
    }
    if (changed)
        ++m_changeSequence;
    if (partyActive(m_store.state()))
    {
        m_pendingJoin.reset();
        rememberLeader(identity, m_store.state().partyId, m_store.state().leaderPlayerId);
    }
    // 同队入队快照可先于申请 RPC 回执；保留关联但绝不恢复 pending UI。
    std::erase_if(m_outgoingActions, [&](const auto& action) {
        return m_store.state().partyId.value != 0 && action.partyId != m_store.state().partyId;
    });
    if (!partyActive(m_store.state()) && m_store.state().partyId.value != 0)
    {
        std::erase_if(m_outgoingActions, [&](const auto& action) { return action.partyId == m_store.state().partyId; });
        m_pendingJoin.reset();
    }
    return true;
}

bool PartySession::receiveInvitation(PartySessionIdentity identity, PartyInvitation invitation)
{
    if (!matches(identity) || m_dungeonParticipation || state().inDungeon || partyActive(m_store.state()) || invitation.invitationId == 0 ||
        invitation.remainingMs == 0 ||
        m_seenInvitations.contains(invitation.invitationId) || invitation.partyId.value == 0 ||
        invitation.inviterPlayerId.value <= 0 || invitation.inviterPlayerId == m_identity.playerId ||
        invitation.inviterName.empty())
        return false;
    m_seenInvitations.insert(invitation.invitationId);
    m_invitation = std::move(invitation);
    ++m_changeSequence;
    return true;
}

bool PartySession::dismissInvitation(PartySessionIdentity identity, std::uint64_t invitationId)
{
    if (!matches(identity) || !m_invitation || m_invitation->invitationId != invitationId)
        return false;
    m_invitation.reset();
    ++m_changeSequence;
    return true;
}

bool PartySession::receiveJoinRequest(PartySessionIdentity identity, PartyJoinRequest request)
{
    const PartyState& state = m_store.state();
    if (!matches(identity) || !partyCanRecruit(state, m_identity.playerId) ||
        request.partyId != state.partyId || request.requestId == 0 ||
        request.applicant.playerId.value <= 0 || request.applicant.playerId == m_identity.playerId ||
        request.applicant.displayName.empty() || request.remainingMs == 0 || m_queueLeader != identity.playerId ||
        m_queueParty != request.partyId)
        return false;
    if (m_seenJoinRequests.contains(request.requestId))
    {
        // 再次成为队长时可重放仍有效的同编号申请；已结束或过期的编号不能复活。
        const auto previous = m_requestOwners.find(request.requestId);
        const auto deadline = m_requestDeadlines.find(request.requestId);
        if (previous == m_requestOwners.end() || previous->second == identity.playerId ||
            deadline == m_requestDeadlines.end() || deadline->second <= m_elapsedMs ||
            std::any_of(m_joinRequests.begin(), m_joinRequests.end(), [&](const auto& item) {
                return item.requestId == request.requestId;
            }))
            return false;
        request.remainingMs = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(request.remainingMs, deadline->second - m_elapsedMs));
    }
    m_seenJoinRequests.insert(request.requestId);
    m_requestOwners[request.requestId] = identity.playerId;
    m_requestDeadlines[request.requestId] = request.remainingMs > std::numeric_limits<std::uint64_t>::max() - m_elapsedMs
                                              ? std::numeric_limits<std::uint64_t>::max()
                                              : m_elapsedMs + request.remainingMs;
    m_joinRequests.push_back(std::move(request));
    ++m_changeSequence;
    return true;
}

bool PartySession::resolveJoinRequest(PartySessionIdentity identity, std::uint64_t requestId)
{
    if (!matches(identity))
        return false;
    const auto found = std::find_if(m_joinRequests.begin(), m_joinRequests.end(),
                                    [requestId](const PartyJoinRequest& request) { return request.requestId == requestId; });
    if (found == m_joinRequests.end())
        return false;
    m_joinRequests.erase(found);
    m_requestOwners[requestId] = identity.playerId;
    ++m_changeSequence;
    return true;
}

void PartySession::rememberLeader(PartySessionIdentity identity, PartyId partyId, PartyPlayerId leader)
{
    if (matches(identity) && partyId.value != 0 && leader.value > 0)
        m_knownLeaders[partyId] = leader;
}

std::uint64_t PartySession::beginInvitation(PartySessionIdentity identity, PartyPlayerId target)
{
    const auto& current = state();
    if (!matches(identity) || m_dungeonParticipation || !partyCanRecruit(current, identity.playerId) ||
        target.value <= 0 || target == identity.playerId)
        return 0;
    if (std::any_of(m_outgoingActions.begin(), m_outgoingActions.end(), [&](const auto& action) {
            return action.kind == PartyActionKind::Invitation && action.actor == target;
        }))
        return 0;
    const auto token = ++m_nextAction;
    m_outgoingActions.push_back({token, PartyActionKind::Invitation, current.partyId, target, 0,
                                 kActionResponseTimeoutMs, {}});
    ++m_changeSequence;
    return token;
}

std::uint64_t PartySession::beginJoin(PartySessionIdentity identity, PartyId partyId)
{
    const auto leader = m_knownLeaders.find(partyId);
    if (!matches(identity) || m_dungeonParticipation || state().inDungeon || partyActive(state()) ||
        leader == m_knownLeaders.end() || leader->second == identity.playerId)
        return 0;
    if (std::any_of(m_outgoingActions.begin(), m_outgoingActions.end(), [&](const auto& action) {
            return action.kind == PartyActionKind::JoinRequest && action.partyId == partyId;
        }))
        return 0;
    // 换队申请使上一份本地请求失效。
    std::erase_if(m_outgoingActions, [](const auto& action) { return action.kind == PartyActionKind::JoinRequest; });
    m_pendingJoin.reset();
    const auto token = ++m_nextAction;
    m_outgoingActions.push_back({token, PartyActionKind::JoinRequest, partyId, leader->second, 0,
                                 kActionResponseTimeoutMs, {}});
    ++m_changeSequence;
    return token;
}

std::optional<PartyActionResult> PartySession::acknowledgeAction(PartySessionIdentity identity,
                                                               std::uint64_t localAction, std::uint64_t actionId,
                                                               std::uint32_t remainingMs)
{
    if (!matches(identity))
        return std::nullopt;
    auto action = std::find_if(m_outgoingActions.begin(), m_outgoingActions.end(), [&](const auto& item) {
        return item.localId == localAction;
    });
    if (action != m_outgoingActions.end() && action->actionId != 0)
        return std::nullopt;
    // 即使快照已作废此动作，也推进序号，令 RPC 回调的 submitting/pending UI 收敛。
    ++m_changeSequence;
    if (action == m_outgoingActions.end())
        return std::nullopt;
    if (actionId == 0 || m_consumedActions.contains({action->kind, actionId}))
    {
        for (const auto& early : action->earlyResults)
            m_consumedActions.insert({action->kind, early.actionId});
        m_outgoingActions.erase(action);
        return std::nullopt;
    }
    action->actionId = actionId;
    const auto early = std::find_if(action->earlyResults.begin(), action->earlyResults.end(), [&](const auto& result) {
        return result.actionId == actionId;
    });
    std::optional<PartyActionResult> result;
    if (early != action->earlyResults.end())
        result = *early;
    action->earlyResults.clear();
    if (remainingMs == 0)
    {
        if (result)
            return result;
        m_consumedActions.insert({action->kind, actionId});
        m_outgoingActions.erase(action);
        return std::nullopt;
    }
    if (action->kind == PartyActionKind::JoinRequest && !partyActive(state()) && !result)
    {
        m_pendingJoin = PartyJoinRequest{actionId, action->partyId, {}, remainingMs};
    }
    action->remainingMs = remainingMs;
    return result;
}

PartyActionDisposition PartySession::receiveActionResult(PartySessionIdentity identity, const PartyActionResult& result)
{
    if (!matches(identity) || result.actionId == 0 || result.partyId.value == 0 || result.actorPlayerId.value <= 0 ||
        result.actorPlayerId == identity.playerId || result.actorName.empty() ||
        m_consumedActions.contains({result.kind, result.actionId}))
        return PartyActionDisposition::Ignored;
    const auto action = std::find_if(m_outgoingActions.begin(), m_outgoingActions.end(), [&](const auto& item) {
        return item.kind == result.kind && item.partyId == result.partyId &&
               (item.kind == PartyActionKind::JoinRequest || item.actor == result.actorPlayerId) &&
               (item.actionId == 0 || item.actionId == result.actionId);
    });
    if (action == m_outgoingActions.end())
        return PartyActionDisposition::Ignored;
    if (action->actionId == 0)
    {
        if (action->earlyResults.size() < kPartyCapacity &&
            std::none_of(action->earlyResults.begin(), action->earlyResults.end(), [&](const auto& early) {
                return early.actionId == result.actionId;
            }))
            action->earlyResults.push_back(result);
        return PartyActionDisposition::Ignored;
    }
    if (result.kind == PartyActionKind::JoinRequest)
        m_pendingJoin.reset();
    m_consumedActions.insert({result.kind, result.actionId});
    m_outgoingActions.erase(action);
    ++m_changeSequence;
    return result.accepted ? PartyActionDisposition::Accepted : PartyActionDisposition::Rejected;
}

void PartySession::advanceTime(std::uint32_t elapsedMs)
{
    if (elapsedMs == 0)
        return;
    m_elapsedMs = elapsedMs > std::numeric_limits<std::uint64_t>::max() - m_elapsedMs
                      ? std::numeric_limits<std::uint64_t>::max() : m_elapsedMs + elapsedMs;
    bool changed = false;
    auto expire = [&](std::uint32_t& remaining) {
        if (remaining == 0)
            return true;
        if (elapsedMs >= remaining)
        {
            remaining = 0;
            changed = true;
            return true;
        }
        remaining -= elapsedMs;
        return false;
    };

    for (auto action = m_outgoingActions.begin(); action != m_outgoingActions.end();)
    {
        if (action->remainingMs != 0 && expire(action->remainingMs))
        {
            if (action->actionId != 0)
                m_consumedActions.insert({action->kind, action->actionId});
            for (const auto& early : action->earlyResults)
                m_consumedActions.insert({action->kind, early.actionId});
            if (action->kind == PartyActionKind::JoinRequest && m_pendingJoin &&
                m_pendingJoin->requestId == action->actionId)
                m_pendingJoin.reset();
            action = m_outgoingActions.erase(action);
        }
        else
            ++action;
    }
    if (m_invitation && expire(m_invitation->remainingMs))
        m_invitation.reset();
    for (auto request = m_joinRequests.begin(); request != m_joinRequests.end();)
    {
        if (expire(request->remainingMs))
        {
            m_requestOwners[request->requestId] = m_identity.playerId;
            request = m_joinRequests.erase(request);
        }
        else
            ++request;
    }
    if (m_pendingJoin && expire(m_pendingJoin->remainingMs))
        m_pendingJoin.reset();
    if (changed)
        ++m_changeSequence;
}

PartyInvitationStatus PartySession::invitationStatus(PartyPlayerId target) const noexcept
{
    if (std::any_of(m_outgoingActions.begin(), m_outgoingActions.end(), [&](const auto& action) {
            return action.kind == PartyActionKind::Invitation && action.actor == target && action.actionId == 0;
        }))
        return PartyInvitationStatus::Sending;
    if (std::any_of(m_outgoingActions.begin(), m_outgoingActions.end(), [&](const auto& action) {
            return action.kind == PartyActionKind::Invitation && action.actor == target && action.actionId != 0 &&
                   action.remainingMs > 0;
        }))
        return PartyInvitationStatus::Pending;
    return PartyInvitationStatus::Available;
}

bool PartySession::startDungeon(PartySessionIdentity identity, std::uint32_t battleId,
                                std::uint64_t runId, std::int32_t copyId, std::shared_ptr<const NetBattleParams> launch)
{
    if (!matches(identity) || m_dungeonParticipation ||
        (partyActive(state()) && partyOnlineCount(state()) != state().members.size()) ||
        !m_dungeonLedger.tryStart(battleId, runId, copyId))
        return false;
    m_dungeonParticipation = PartyDungeonParticipation{battleId, runId, copyId};
    if (m_acknowledgedDungeon && m_acknowledgedDungeon->battleId == battleId)
        m_acknowledgedDungeon.reset();
    m_launch = std::move(launch);
    ++m_changeSequence;
    return true;
}

bool PartySession::acceptDungeonReturn(PartySessionIdentity identity, std::uint32_t battleId,
                                      std::uint64_t runId, std::int32_t copyId, std::shared_ptr<PartyTownDelivery> delivery)
{
    if (!matches(identity) || (m_dungeonParticipation &&
        (m_dungeonParticipation->battleId != battleId || m_dungeonParticipation->runId != runId ||
         m_dungeonParticipation->copyId != copyId)) || !m_dungeonLedger.acceptReturn(battleId, runId, copyId))
        return false;
    if (m_acknowledgedDungeon && m_acknowledgedDungeon->battleId == battleId)
        m_acknowledgedDungeon.reset();
    m_dungeonParticipation.reset();
    m_launch.reset();
    if (delivery)
        m_returns.push_back(std::move(delivery));
    ++m_changeSequence;
    return true;
}

bool PartySession::restoreBeforeStart(PartySessionIdentity identity, std::uint32_t battleId, std::uint64_t runId,
                                      std::int32_t copyId, std::shared_ptr<PartyTownDelivery> delivery)
{
    if (!matches(identity) || m_dungeonParticipation || !delivery || !m_dungeonLedger.tryStart(battleId, runId, copyId))
        return false;
    return acceptDungeonReturn(identity, battleId, runId, copyId, std::move(delivery));
}

bool PartySession::requestDungeonLeave(PartySessionIdentity identity, std::uint32_t battleId)
{
    if (!matches(identity) || !m_dungeonParticipation || m_dungeonParticipation->battleId != battleId ||
        m_dungeonParticipation->leavePending)
        return false;
    m_dungeonParticipation->leavePending = true;
    ++m_changeSequence;
    return true;
}

void PartySession::cancelDungeonLeave(PartySessionIdentity identity, std::uint32_t battleId)
{
    if (matches(identity) && m_dungeonParticipation && m_dungeonParticipation->battleId == battleId &&
        m_dungeonParticipation->leavePending)
    {
        m_dungeonParticipation->leavePending = false;
        ++m_changeSequence;
    }
}

}  // namespace gameui
