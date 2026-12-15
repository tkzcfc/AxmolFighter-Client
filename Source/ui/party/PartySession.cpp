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
    if (m_recoveryReturnPermit)
    {
        if (!m_recoveryReturnPermit->rebound && m_recoveryReturnPermit->playerId == playerId &&
            m_recoveryReturnPermit->characterId == characterId)
        {
            m_recoveryReturnPermit->identity = m_identity;
            m_recoveryReturnPermit->rebound = true;
        }
        else
            m_recoveryReturnPermit.reset();
    }
    return m_identity;
}

void PartySession::clear() noexcept
{
    clearDungeon();
    if (m_recoveryReturnPermit && m_recoveryReturnPermit->rebound)
        m_recoveryReturnPermit.reset();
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
    ++m_changeSequence;
}

void PartySession::clearDungeon() noexcept
{
    retireDungeonRequest();
    retireReturnCandidates();
    if (m_dungeonRequest.state != PartyDungeonStartState::Idle)
        ++m_changeSequence;
    m_dungeonRequest = {};
    m_dungeonLedger = PartyDungeonLedger{};
    m_acknowledgedDungeon.reset();
    m_acknowledgedStartAllowed = false;
    revokeReturnOnlyDungeon();
    m_dungeonParticipation.reset();
    m_launch.reset();
    m_returns.clear();
    m_deferredDungeonStart.reset();
}

void PartySession::retireDungeonRequest(bool returnOnlyOnSuccess) noexcept
{
    if (m_dungeonRequest.state == PartyDungeonStartState::Idle || !m_dungeonRequest.token.value)
        return;
    if (!returnOnlyOnSuccess)
        retireReturnCandidates();
    else
        for (auto candidate = m_returnCandidates.begin(); candidate != m_returnCandidates.end();)
        {
            if (candidate->identity != m_identity || candidate->token != m_dungeonRequest.token ||
                candidate->partyId != m_dungeonRequest.partyId ||
                candidate->leaderPlayerId != m_dungeonRequest.captainPlayerId ||
                candidate->pending.run.copyId != m_dungeonRequest.copyId)
            {
                tombstoneReturnCandidate(*candidate);
                candidate = m_returnCandidates.erase(candidate);
                continue;
            }
            candidate->returnOnlyRequest = true;
            ++candidate;
        }
    if (m_acknowledgedDungeon)
    {
        quarantineRun(m_identity, m_acknowledgedDungeon->battleId, m_acknowledgedDungeon->runId);
        return;
    }
    constexpr std::size_t kMaxRetiredDungeonRequests = 64;
    if (m_retiredDungeonRequests.size() == kMaxRetiredDungeonRequests)
        m_retiredDungeonRequests.pop_front();
    m_retiredDungeonRequests.push_back({m_identity, m_dungeonRequest.token, m_dungeonRequest.partyId,
                                        m_dungeonRequest.captainPlayerId, m_dungeonRequest.copyId,
                                        m_dungeonRequest.roomId, returnOnlyOnSuccess});
}

void PartySession::revokeReturnOnlyDungeon() noexcept
{
    // 未回执的请求仍需接收场次编号以便隔离，但归属恢复也不能重新授予返城资格。
    for (auto& request : m_retiredDungeonRequests)
        if (request.identity == m_identity)
            request.returnOnlyOnSuccess = false;
    if (m_returnOnlyDungeon)
    {
        quarantineRun(m_identity, m_returnOnlyDungeon->battleId, m_returnOnlyDungeon->runId);
        m_returnOnlyDungeon.reset();
    }
}

bool PartySession::matchesReturnOnlyRequest(const ReturnCandidate& candidate) const noexcept
{
    if (!candidate.returnOnlyRequest || !candidate.token.value || candidate.token.value != m_nextDungeonRequest ||
        candidate.identity != m_identity || candidate.partyId != state().partyId ||
        candidate.leaderPlayerId != state().leaderPlayerId)
        return false;
    if (m_returnOnlyDungeon)
        return *m_returnOnlyDungeon == candidate.pending.run;
    return std::any_of(m_retiredDungeonRequests.begin(), m_retiredDungeonRequests.end(), [&](const auto& request) {
        return request.returnOnlyOnSuccess && request.identity == candidate.identity && request.token == candidate.token &&
               request.partyId == candidate.partyId && request.captainPlayerId == candidate.leaderPlayerId &&
               request.copyId == candidate.pending.run.copyId;
    });
}

void PartySession::retireReturnCandidates() noexcept
{
    for (const auto& candidate : m_returnCandidates)
        tombstoneReturnCandidate(candidate);
    m_returnCandidates.clear();
    m_deferredDungeonStart.reset();
}

void PartySession::tombstoneReturnCandidate(const ReturnCandidate& candidate)
{
    constexpr std::size_t kMaxReturnCandidateTombstones = 64;
    const auto& run = candidate.pending.run;
    const ReturnCandidateTombstone tombstone{candidate.identity.playerId, candidate.identity.characterId,
                                              run.battleId, run.runId, run.copyId, candidate.pending.enterId};
    std::erase(m_returnCandidateTombstones, tombstone);
    if (m_returnCandidateTombstones.size() == kMaxReturnCandidateTombstones)
        m_returnCandidateTombstones.pop_front();
    m_returnCandidateTombstones.push_back(tombstone);
    quarantineRun(candidate.identity, run.battleId, run.runId);
    if (m_deferredDungeonStart && m_deferredDungeonStart->launch.battleId == run.battleId &&
        m_deferredDungeonStart->launch.partyDungeonId == run.runId &&
        m_deferredDungeonStart->launch.copyId == run.copyId)
        m_deferredDungeonStart.reset();
}

void PartySession::quarantineRun(PartySessionIdentity identity, std::uint32_t battleId, std::uint64_t runId)
{
    constexpr std::size_t kMaxDisconnectedRuns = 64;
    const DisconnectedRun run{identity.playerId, identity.characterId, battleId, runId};
    std::erase(m_disconnectedRuns, run);
    if (m_disconnectedRuns.size() == kMaxDisconnectedRuns)
        m_disconnectedRuns.pop_front();
    m_disconnectedRuns.push_back(run);
}

void PartySession::invalidateBattleSession()
{
    const PartyDungeonParticipation* interrupted = m_dungeonParticipation ? &*m_dungeonParticipation :
                                                   (m_acknowledgedDungeon ? &*m_acknowledgedDungeon :
                                                    (!m_returns.empty() ? &m_returns.back().run : nullptr));
    if (interrupted && m_identity.playerId.value > 0 && m_identity.characterId > 0)
        m_recoveryReturnPermit = RecoveryReturnPermit{m_identity.playerId, m_identity.characterId,
                                                       interrupted->copyId, m_identity};
    else
        m_recoveryReturnPermit.reset();
    for (const auto& pending : m_returns)
        quarantineRun(m_identity, pending.run.battleId, pending.run.runId);
    if (m_dungeonParticipation)
        quarantineRun(m_identity, m_dungeonParticipation->battleId, m_dungeonParticipation->runId);
    if (m_acknowledgedDungeon)
        quarantineRun(m_identity, m_acknowledgedDungeon->battleId, m_acknowledgedDungeon->runId);
    clearDungeon();
}

bool PartySession::disconnectedRun(std::uint32_t battleId, std::uint64_t runId) const noexcept
{
    const DisconnectedRun run{m_identity.playerId, m_identity.characterId, battleId, runId};
    return std::find(m_disconnectedRuns.begin(), m_disconnectedRuns.end(), run) != m_disconnectedRuns.end();
}

std::shared_ptr<PartyTownDelivery> PartySession::frontDungeonReturn() const noexcept
{
    return m_returns.empty() ? nullptr : m_returns.front().delivery;
}

std::shared_ptr<PartyTownDelivery> PartySession::findDungeonReturn(std::uint64_t enterId) const noexcept
{
    const auto found = std::find_if(m_returns.begin(), m_returns.end(), [enterId](const auto& pending) {
        return pending.enterId == enterId;
    });
    return found == m_returns.end() ? nullptr : found->delivery;
}

bool PartySession::discardDungeonReturn(const std::shared_ptr<PartyTownDelivery>& delivery)
{
    if (m_returns.empty() || m_returns.front().delivery != delivery)
        return false;
    m_returns.pop_front();
    ++m_changeSequence;
    return true;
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
    const auto& current = m_store.state();
    const bool wasInDungeon = current.inDungeon;
    const PartyId previousParty = current.partyId;
    const PartyPlayerId previousLeader = current.leaderPlayerId;
    const bool changed = state != current;
    if (!m_store.replace(std::move(state), error))
        return false;
    if (changed)
        m_recoveryReturnPermit.reset();
    // 旧队墓碑可能只推进水位。队长变更结束旧请求的归属，后续推送按新队长的权威场次处理。
    const bool acknowledgedRun = m_acknowledgedDungeon && m_dungeonRequest.state == PartyDungeonStartState::AwaitingEntry &&
                                 m_acknowledgedDungeon->copyId == m_dungeonRequest.copyId;
    if (acknowledgedRun && wasInDungeon && !current.inDungeon)
        m_acknowledgedStartAllowed = false;
    // 超时没有解除请求归属。同队退出后，退出前后的返城推送都沿用原 token，不能再入场。
    const bool unresolvedRequest = m_dungeonRequest.state == PartyDungeonStartState::Requesting ||
                                   m_dungeonRequest.state == PartyDungeonStartState::Unknown;
    const bool preservePendingReturn = wasInDungeon && !current.inDungeon && unresolvedRequest &&
                                      current.partyId == m_dungeonRequest.partyId && partyActive(current) &&
                                      current.leaderPlayerId == m_dungeonRequest.captainPlayerId;
    if (m_dungeonRequest.state != PartyDungeonStartState::Idle &&
        (current.partyId != m_dungeonRequest.partyId ||
         ((wasInDungeon && !current.inDungeon) && !acknowledgedRun) ||
         !partyActive(current) || current.leaderPlayerId != m_dungeonRequest.captainPlayerId ||
         (m_dungeonRequest.partyId.value != 0 && std::none_of(current.members.begin(), current.members.end(),
             [identity](const auto& member) { return member.playerId == identity.playerId; }))))
    {
        retireDungeonRequest(preservePendingReturn);
        m_dungeonRequest = {};
        m_acknowledgedDungeon.reset();
        m_acknowledgedStartAllowed = false;
        if (!preservePendingReturn)
            retireReturnCandidates();
    }
    else if (previousParty != m_store.state().partyId || previousLeader != m_store.state().leaderPlayerId)
        retireReturnCandidates();
    else if (changed)
    {
        for (auto candidate = m_returnCandidates.begin(); candidate != m_returnCandidates.end();)
        {
            const auto& run = candidate->pending.run;
            const bool acknowledged = m_acknowledgedDungeon && m_acknowledgedDungeon->battleId == run.battleId &&
                                      m_acknowledgedDungeon->runId == run.runId && m_acknowledgedDungeon->copyId == run.copyId;
            const bool participating = m_dungeonParticipation && m_dungeonParticipation->battleId == run.battleId &&
                                       m_dungeonParticipation->runId == run.runId && m_dungeonParticipation->copyId == run.copyId;
            const bool unresolved = unresolvedRequest &&
                                    candidate->token.value && candidate->token == m_dungeonRequest.token &&
                                    candidate->partyId == m_dungeonRequest.partyId &&
                                    candidate->leaderPlayerId == m_dungeonRequest.captainPlayerId &&
                                    run.copyId == m_dungeonRequest.copyId;
            const bool returnOnly = candidate->token.value ? matchesReturnOnlyRequest(*candidate) :
                                                            m_returnOnlyDungeon && *m_returnOnlyDungeon == run;
            if (candidate->identity == identity && candidate->partyId == current.partyId &&
                candidate->leaderPlayerId == current.leaderPlayerId &&
                (acknowledged || participating || unresolved || returnOnly))
            {
                // 回执后到达的精确返城候选没有请求 token，后续水位校验仍需匹配当前修订。
                candidate->partyRevision = current.revision;
                ++candidate;
            }
            else
            {
                tombstoneReturnCandidate(*candidate);
                candidate = m_returnCandidates.erase(candidate);
            }
        }
    }
    if (previousParty != current.partyId || previousLeader != current.leaderPlayerId ||
        !partyActive(current) || std::none_of(current.members.begin(), current.members.end(),
            [identity](const auto& member) { return member.playerId == identity.playerId; }))
    {
        retireReturnCandidates();
        revokeReturnOnlyDungeon();
    }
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

bool PartySession::canStartDungeon() const noexcept
{
    return matches(m_identity) && m_dungeonRequest.state == PartyDungeonStartState::Idle &&
           !m_dungeonParticipation && m_returns.empty() && partyActive(state()) &&
           partyCanStartDungeon(state(), m_identity.playerId);
}

PartyDungeonRequestToken PartySession::beginDungeonStart(PartySessionIdentity identity, std::int32_t copyId,
                                                        std::int32_t roomId)
{
    if (!matches(identity) || copyId <= 0 || roomId <= 0 || !canStartDungeon())
        return {};
    if (m_nextDungeonRequest == std::numeric_limits<std::uint64_t>::max())
        return {};
    m_recoveryReturnPermit.reset();
    retireReturnCandidates();
    revokeReturnOnlyDungeon();
    const PartyDungeonRequestToken token{++m_nextDungeonRequest};
    m_dungeonRequest = {PartyDungeonStartState::Requesting, token, state().partyId, identity.playerId, copyId, roomId};
    ++m_changeSequence;
    return token;
}

PartyDungeonReplyDisposition PartySession::receiveDungeonStartReply(PartySessionIdentity identity,
                                                                   PartyDungeonRequestToken token,
                                                                   const PartyDungeonStartReply& reply)
{
    auto& request = m_dungeonRequest;
    if (!token.value)
        return PartyDungeonReplyDisposition::Ignored;
    const auto rejected = [&](const auto& owner) {
        return reply.kind == PartyDungeonReplyKind::NotSent ||
               (reply.kind == PartyDungeonReplyKind::Response && reply.code != 0 &&
                (!reply.copyId || reply.copyId == owner.copyId) && (!reply.roomId || reply.roomId == owner.roomId));
    };
    const auto matchingSuccess = [&](const auto& owner) {
        return reply.kind == PartyDungeonReplyKind::Response && reply.code == 0 &&
               reply.copyId == owner.copyId && reply.roomId == owner.roomId && reply.battleId && reply.runId;
    };
    const auto availableRun = [&] {
        return !m_dungeonLedger.started(reply.battleId) && !disconnectedRun(reply.battleId, reply.runId);
    };
    const auto retired = std::find_if(m_retiredDungeonRequests.begin(), m_retiredDungeonRequests.end(),
                                      [&](const auto& item) { return item.identity == identity && item.token == token; });
    if (retired != m_retiredDungeonRequests.end())
    {
        const bool canReturn = retired->returnOnlyOnSuccess && matches(identity) && token.value == m_nextDungeonRequest &&
                               partyActive(state()) && state().partyId == retired->partyId &&
                               state().leaderPlayerId == retired->captainPlayerId && !m_dungeonParticipation &&
                               !m_acknowledgedDungeon && m_returns.empty() && !m_returnOnlyDungeon &&
                               std::any_of(state().members.begin(), state().members.end(), [identity](const auto& member) {
                                   return member.playerId == identity.playerId;
                               });
        // 退场后的超时或不匹配回执不能解除原 token 对返城和迟到启动的约束。
        if (canReturn && !rejected(*retired) && !(matchingSuccess(*retired) && availableRun()))
            return PartyDungeonReplyDisposition::Ignored;
        if (matchingSuccess(*retired))
        {
            // 新请求一旦发出，旧回执只用于隔离旧场，不能重新授予返城资格。
            if (canReturn)
                m_returnOnlyDungeon = PartyDungeonParticipation{reply.battleId, reply.runId, reply.copyId};
            else if (!matches(identity) || !m_dungeonLedger.started(reply.battleId))
                quarantineRun(identity, reply.battleId, reply.runId);
        }
        m_retiredDungeonRequests.erase(retired);
        return PartyDungeonReplyDisposition::Ignored;
    }
    if (!matches(identity))
        return PartyDungeonReplyDisposition::Ignored;
    if (request.token != token ||
        request.state != PartyDungeonStartState::Requesting || request.partyId != state().partyId ||
        request.captainPlayerId != state().leaderPlayerId)
        return PartyDungeonReplyDisposition::Ignored;

    ++m_changeSequence;
    if (rejected(request))
    {
        request = {};
        return PartyDungeonReplyDisposition::Rejected;
    }
    if (!matchingSuccess(request) || !availableRun())
    {
        request.state = PartyDungeonStartState::Unknown;
        return PartyDungeonReplyDisposition::Unknown;
    }
    m_acknowledgedDungeon = PartyDungeonParticipation{reply.battleId, reply.runId, reply.copyId};
    m_acknowledgedStartAllowed = true;
    request.state = PartyDungeonStartState::AwaitingEntry;
    return PartyDungeonReplyDisposition::Accepted;
}

bool PartySession::matchesDungeonStart(std::uint32_t battleId, std::uint64_t runId, std::int32_t copyId) const noexcept
{
    if (disconnectedRun(battleId, runId))
        return false;
    if (m_dungeonRequest.state == PartyDungeonStartState::Idle)
        return true;
    return m_dungeonRequest.partyId == state().partyId && m_dungeonRequest.copyId == copyId &&
           (m_dungeonRequest.state != PartyDungeonStartState::AwaitingEntry ||
            (m_acknowledgedDungeon && m_acknowledgedDungeon->battleId == battleId && m_acknowledgedDungeon->runId == runId));
}

bool PartySession::startDungeon(PartySessionIdentity identity, std::uint32_t battleId,
                                std::uint64_t runId, std::int32_t copyId, std::shared_ptr<const NetBattleParams> launch,
                                std::int32_t roomId)
{
    const bool retiredStart = m_dungeonRequest.state == PartyDungeonStartState::Idle && partyActive(state()) &&
                              std::any_of(m_retiredDungeonRequests.begin(), m_retiredDungeonRequests.end(),
                                  [&](const auto& request) {
                                      return request.identity == identity && request.returnOnlyOnSuccess &&
                                             request.token.value == m_nextDungeonRequest &&
                                             request.partyId == state().partyId &&
                                             request.captainPlayerId == identity.playerId &&
                                             request.captainPlayerId == state().leaderPlayerId &&
                                             request.copyId == copyId && request.roomId == roomId;
                                  });
    if (!matches(identity) || m_dungeonParticipation || !matchesDungeonStart(battleId, runId, copyId) ||
        retiredStart ||
        (m_acknowledgedDungeon && m_acknowledgedDungeon->battleId == battleId &&
         m_acknowledgedDungeon->runId == runId && !m_acknowledgedStartAllowed) ||
        (m_returnOnlyDungeon && m_returnOnlyDungeon->battleId == battleId && m_returnOnlyDungeon->runId == runId) ||
        (m_dungeonRequest.state != PartyDungeonStartState::Idle && m_dungeonRequest.roomId != roomId) ||
        (partyActive(state()) && partyOnlineCount(state()) != state().members.size()) ||
        !m_dungeonLedger.tryStart(battleId, runId, copyId))
        return false;
    revokeReturnOnlyDungeon();
    m_dungeonParticipation = PartyDungeonParticipation{battleId, runId, copyId};
    m_dungeonRequest = {};
    m_acknowledgedDungeon.reset();
    m_acknowledgedStartAllowed = false;
    m_launch = std::move(launch);
    m_deferredDungeonStart.reset();
    ++m_changeSequence;
    return true;
}

bool PartySession::acceptDungeonReturn(PartySessionIdentity identity, std::uint32_t battleId,
                                      std::uint64_t runId, std::int32_t copyId, std::shared_ptr<PartyTownDelivery> delivery,
                                      std::uint64_t enterId)
{
    if (!matches(identity) || (delivery && (!enterId || (!m_returns.empty() && enterId <= m_returns.back().enterId))) ||
        (m_returnOnlyDungeon && (m_returnOnlyDungeon->battleId != battleId || m_returnOnlyDungeon->runId != runId ||
                                 m_returnOnlyDungeon->copyId != copyId)) ||
        !matchesDungeonStart(battleId, runId, copyId) || (m_dungeonParticipation &&
        (m_dungeonParticipation->battleId != battleId || m_dungeonParticipation->runId != runId ||
         m_dungeonParticipation->copyId != copyId)) || !m_dungeonLedger.acceptReturn(battleId, runId, copyId))
        return false;
    m_dungeonRequest = {};
    m_acknowledgedDungeon.reset();
    m_acknowledgedStartAllowed = false;
    m_returnOnlyDungeon.reset();
    m_dungeonParticipation.reset();
    m_launch.reset();
    if (delivery)
        m_returns.push_back(DungeonReturn{PartyDungeonParticipation{battleId, runId, copyId}, enterId, std::move(delivery)});
    ++m_changeSequence;
    return true;
}

bool PartySession::restoreBeforeStart(PartySessionIdentity identity, std::uint32_t battleId, std::uint64_t runId,
                                      std::int32_t copyId, std::shared_ptr<PartyTownDelivery> delivery, std::uint64_t enterId)
{
    if (!matches(identity) || m_dungeonParticipation || !delivery || !enterId ||
        (!m_returns.empty() && enterId <= m_returns.back().enterId) || !matchesDungeonStart(battleId, runId, copyId) ||
        !m_dungeonLedger.tryStart(battleId, runId, copyId))
        return false;
    return acceptDungeonReturn(identity, battleId, runId, copyId, std::move(delivery), enterId);
}

bool PartySession::deferBeforeStartReturn(PartySessionIdentity identity, std::uint32_t battleId, std::uint64_t runId,
                                          std::int32_t copyId, std::uint64_t enterId,
                                          std::shared_ptr<PartyTownDelivery> delivery)
{
    if (!matches(identity) || !delivery || !battleId || !runId || copyId <= 0 || !enterId ||
        m_dungeonParticipation || disconnectedRun(battleId, runId))
        return false;
    const ReturnCandidateTombstone replay{identity.playerId, identity.characterId, battleId, runId, copyId, enterId};
    if (std::find(m_returnCandidateTombstones.begin(), m_returnCandidateTombstones.end(), replay) !=
        m_returnCandidateTombstones.end())
        return false;
    const bool activePartyMember = partyActive(state()) &&
                                   std::any_of(state().members.begin(), state().members.end(), [&](const auto& member) {
                                       return member.playerId == identity.playerId;
                                   });
    const bool recoveredRun = m_recoveryReturnPermit && m_recoveryReturnPermit->identity == identity &&
                              m_recoveryReturnPermit->copyId == copyId;
    const auto retiredReturnRequest = std::find_if(m_retiredDungeonRequests.begin(), m_retiredDungeonRequests.end(),
        [&](const auto& request) {
            return request.identity == identity && request.returnOnlyOnSuccess && request.copyId == copyId &&
                   request.token.value == m_nextDungeonRequest &&
                   request.partyId == state().partyId && request.captainPlayerId == state().leaderPlayerId;
        });
    const bool returnOnlyRequest = retiredReturnRequest != m_retiredDungeonRequests.end();
    const bool returnOnlyRun = m_returnOnlyDungeon && m_returnOnlyDungeon->battleId == battleId &&
                               m_returnOnlyDungeon->runId == runId && m_returnOnlyDungeon->copyId == copyId;
    if ((!activePartyMember && !recoveredRun) ||
        (m_returnOnlyDungeon && !returnOnlyRun) || !matchesDungeonStart(battleId, runId, copyId))
        return false;
    const auto duplicate = std::find_if(m_returnCandidates.begin(), m_returnCandidates.end(), [&](const auto& item) {
        return item.identity == identity && item.partyId == state().partyId &&
               item.leaderPlayerId == state().leaderPlayerId && item.pending.run == PartyDungeonParticipation{battleId, runId, copyId} &&
               item.pending.enterId == enterId;
    });
    if (duplicate != m_returnCandidates.end())
        return true;
    if (m_nextReturnCandidate == std::numeric_limits<std::uint64_t>::max())
        return false;
    constexpr std::size_t kMaxReturnCandidates = 64;
    if (m_returnCandidates.size() == kMaxReturnCandidates)
    {
        tombstoneReturnCandidate(m_returnCandidates.front());
        m_returnCandidates.pop_front();
    }
    const auto candidateId = ++m_nextReturnCandidate;
    const PartyDungeonRequestToken correlationToken = returnOnlyRequest ? retiredReturnRequest->token : m_dungeonRequest.token;
    m_returnCandidates.push_back({candidateId, identity, correlationToken, state().partyId,
                                  state().leaderPlayerId, state().revision, recoveredRun, returnOnlyRequest,
                                  {PartyDungeonParticipation{battleId, runId, copyId}, enterId, std::move(delivery)}});
    return true;
}

std::vector<PartyDungeonReturnCandidate> PartySession::pendingBeforeStartReturns() const
{
    std::vector<PartyDungeonReturnCandidate> result;
    result.reserve(m_returnCandidates.size());
    for (const auto& candidate : m_returnCandidates)
        result.push_back({candidate.id, candidate.pending.enterId, candidate.pending.delivery});
    return result;
}

bool PartySession::acceptBeforeStartReturn(PartySessionIdentity identity, std::uint64_t candidateId)
{
    if (!matches(identity))
        return false;
    const auto candidate = std::find_if(m_returnCandidates.begin(), m_returnCandidates.end(),
                                        [candidateId](const auto& item) { return item.id == candidateId; });
    if (candidate == m_returnCandidates.end())
        return false;
    const auto pending = candidate->pending;
    const bool retiredReturnCorrelation = matchesReturnOnlyRequest(*candidate);
    if (candidate->identity != identity || candidate->partyId != state().partyId ||
        candidate->leaderPlayerId != state().leaderPlayerId ||
        (!candidate->token.value && candidate->partyRevision != state().revision) ||
        (m_returnOnlyDungeon && (m_returnOnlyDungeon->battleId != pending.run.battleId ||
                                 m_returnOnlyDungeon->runId != pending.run.runId ||
                                 m_returnOnlyDungeon->copyId != pending.run.copyId)) ||
        (candidate->token.value && candidate->token != m_dungeonRequest.token && !retiredReturnCorrelation &&
         (!m_dungeonParticipation || m_dungeonParticipation->battleId != pending.run.battleId ||
          m_dungeonParticipation->runId != pending.run.runId)) ||
        disconnectedRun(pending.run.battleId, pending.run.runId) ||
        (!m_returns.empty() && pending.enterId <= m_returns.back().enterId))
    {
        tombstoneReturnCandidate(*candidate);
        m_returnCandidates.erase(candidate);
        return false;
    }
    if (candidate->recoveryPermit &&
        (!m_recoveryReturnPermit || m_recoveryReturnPermit->identity != identity ||
         m_recoveryReturnPermit->copyId != pending.run.copyId))
        return false;
    bool accepted = false;
    if (m_dungeonParticipation && m_dungeonParticipation->battleId == pending.run.battleId &&
        m_dungeonParticipation->runId == pending.run.runId && m_dungeonParticipation->copyId == pending.run.copyId)
        accepted = acceptDungeonReturn(identity, pending.run.battleId, pending.run.runId, pending.run.copyId,
                                       pending.delivery, pending.enterId);
    else if (!m_dungeonParticipation)
        accepted = restoreBeforeStart(identity, pending.run.battleId, pending.run.runId, pending.run.copyId,
                                      pending.delivery, pending.enterId);
    if (accepted)
    {
        // 返城已由场次账本去重，超时请求无需再占用同副本同房间的启动资格。
        if (retiredReturnCorrelation)
            for (auto& request : m_retiredDungeonRequests)
                if (request.identity == identity && request.token == candidate->token)
                    request.returnOnlyOnSuccess = false;
        if (candidate->recoveryPermit)
        {
            m_recoveryReturnPermit.reset();
            std::vector<std::uint64_t> superseded;
            for (const auto& other : m_returnCandidates)
                if (other.id != candidateId && other.recoveryPermit)
                    superseded.push_back(other.id);
            for (const auto otherId : superseded)
                discardBeforeStartReturn(identity, otherId, false);
        }
        if (m_deferredDungeonStart && m_deferredDungeonStart->launch.battleId == pending.run.battleId &&
            m_deferredDungeonStart->launch.partyDungeonId == pending.run.runId &&
            m_deferredDungeonStart->launch.copyId == pending.run.copyId)
            m_deferredDungeonStart.reset();
        m_returnCandidates.erase(std::remove_if(m_returnCandidates.begin(), m_returnCandidates.end(),
                                                [candidateId](const auto& item) { return item.id == candidateId; }),
                                 m_returnCandidates.end());
    }
    return accepted;
}

bool PartySession::discardBeforeStartReturn(PartySessionIdentity identity, std::uint64_t candidateId,
                                            bool quarantineRun)
{
    if (!matches(identity))
        return false;
    const auto candidate = std::find_if(m_returnCandidates.begin(), m_returnCandidates.end(),
                                        [candidateId](const auto& item) { return item.id == candidateId; });
    if (candidate == m_returnCandidates.end())
        return false;
    if (quarantineRun)
        tombstoneReturnCandidate(*candidate);
    else
    {
        const auto& run = candidate->pending.run;
        constexpr std::size_t kMaxReturnCandidateTombstones = 64;
        const ReturnCandidateTombstone tombstone{candidate->identity.playerId, candidate->identity.characterId,
                                                  run.battleId, run.runId, run.copyId, candidate->pending.enterId};
        std::erase(m_returnCandidateTombstones, tombstone);
        if (m_returnCandidateTombstones.size() == kMaxReturnCandidateTombstones)
            m_returnCandidateTombstones.pop_front();
        m_returnCandidateTombstones.push_back(tombstone);
    }
    m_returnCandidates.erase(candidate);
    return true;
}

bool PartySession::hasBeforeStartReturn(std::uint32_t battleId, std::uint64_t runId, std::int32_t copyId) const noexcept
{
    return std::any_of(m_returnCandidates.begin(), m_returnCandidates.end(), [&](const auto& candidate) {
        const auto& run = candidate.pending.run;
        if (run.battleId != battleId || run.runId != runId || run.copyId != copyId ||
            candidate.identity != m_identity || candidate.partyId != state().partyId ||
            candidate.leaderPlayerId != state().leaderPlayerId || disconnectedRun(run.battleId, run.runId))
            return false;
        if (!candidate.token.value)
        {
            if (candidate.recoveryPermit)
                return m_recoveryReturnPermit && m_recoveryReturnPermit->identity == m_identity &&
                       m_recoveryReturnPermit->copyId == copyId;
            return candidate.partyRevision == state().revision;
        }
        if (candidate.returnOnlyRequest)
            return matchesReturnOnlyRequest(candidate);
        if (candidate.token == m_dungeonRequest.token)
            return m_dungeonRequest.state != PartyDungeonStartState::Idle &&
                   m_dungeonRequest.partyId == candidate.partyId && m_dungeonRequest.copyId == copyId;
        return m_dungeonParticipation && m_dungeonParticipation->battleId == battleId &&
               m_dungeonParticipation->runId == runId && m_dungeonParticipation->copyId == copyId;
    });
}

bool PartySession::hasPendingDungeonReturn(std::uint32_t battleId, std::uint64_t runId,
                                           std::int32_t copyId) const noexcept
{
    return std::any_of(m_returns.begin(), m_returns.end(), [&](const auto& pending) {
        return pending.run.battleId == battleId && pending.run.runId == runId && pending.run.copyId == copyId;
    });
}

bool PartySession::deferDungeonStart(PartySessionIdentity identity, PartyDungeonLaunch launch)
{
    if (!matches(identity) || !partyActive(state()) || launch.battleId == 0 || launch.partyDungeonId == 0 ||
        launch.copyId <= 0 || launch.roomId <= 0 ||
        std::none_of(state().members.begin(), state().members.end(), [&](const auto& member) {
            return member.playerId == identity.playerId;
        }) || !hasBeforeStartReturn(launch.battleId, launch.partyDungeonId, launch.copyId))
        return false;
    m_deferredDungeonStart = DeferredDungeonStart{identity, state().partyId, state().leaderPlayerId, std::move(launch)};
    return true;
}

std::optional<PartyDungeonLaunch> PartySession::takeUnblockedDungeonStart()
{
    if (!m_deferredDungeonStart)
        return std::nullopt;
    const auto& pending = *m_deferredDungeonStart;
    const auto& launch = pending.launch;
    if (!matches(pending.identity) || !partyActive(state()) || state().partyId != pending.partyId ||
        state().leaderPlayerId != pending.leaderPlayerId ||
        std::none_of(state().members.begin(), state().members.end(), [&](const auto& member) {
            return member.playerId == m_identity.playerId;
        }))
    {
        m_deferredDungeonStart.reset();
        return std::nullopt;
    }
    if (hasBeforeStartReturn(launch.battleId, launch.partyDungeonId, launch.copyId) ||
        hasPendingDungeonReturn(launch.battleId, launch.partyDungeonId, launch.copyId))
        return std::nullopt;
    auto result = std::move(m_deferredDungeonStart->launch);
    m_deferredDungeonStart.reset();
    return result;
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
