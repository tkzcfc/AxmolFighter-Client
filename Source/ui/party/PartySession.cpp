#include "PartySession.h"

#include <algorithm>
#include <utility>

namespace gameui
{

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
    m_seenInvitations.clear();
    m_seenJoinRequests.clear();
    m_pendingJoin.reset();
    m_outgoingActions.clear();
    m_knownLeaders.clear();
    m_consumedActions.clear();
    m_dungeonLedger = PartyDungeonLedger{};
    ++m_changeSequence;
}

bool PartySession::matches(PartySessionIdentity identity) const noexcept
{
    return identity.playerId.value > 0 && identity.characterId > 0 && m_identity == identity;
}

void PartySession::reconcileJoinQueue()
{
    const PartyState& state = m_store.state();
    // 审批队列只属于当前队伍的空闲队长：墓碑、换队、换队长或进副本都立即作废。
    const bool mine = partyActive(state) && state.leaderPlayerId == m_identity.playerId && !state.inDungeon;
    const bool sameParty = !m_joinRequests.empty() && m_joinRequests.front().partyId == state.partyId;
    if (mine && sameParty)
        return;
    if (m_joinRequests.empty())
        return;
    m_joinRequests.clear();
    ++m_changeSequence;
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
        m_joinRequests.clear();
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
    if (!matches(identity) || partyActive(m_store.state()) || invitation.invitationId == 0 ||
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
    if (!matches(identity) || !partyActive(state) || state.inDungeon || state.leaderPlayerId != m_identity.playerId ||
        request.partyId != state.partyId || request.requestId == 0 || m_seenJoinRequests.contains(request.requestId) ||
        request.applicant.playerId.value <= 0 || request.applicant.playerId == m_identity.playerId ||
        request.applicant.displayName.empty())
        return false;
    m_seenJoinRequests.insert(request.requestId);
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
    if (!matches(identity) || !partyActive(current) || current.inDungeon ||
        current.leaderPlayerId != identity.playerId || target.value <= 0 || target == identity.playerId)
        return 0;
    if (std::any_of(m_outgoingActions.begin(), m_outgoingActions.end(), [&](const auto& action) {
            return action.kind == PartyActionKind::Invitation && action.actor == target;
        }))
        return 0;
    const auto token = ++m_nextAction;
    m_outgoingActions.push_back({token, PartyActionKind::Invitation, current.partyId, target, 0, {}});
    return token;
}

std::uint64_t PartySession::beginJoin(PartySessionIdentity identity, PartyId partyId)
{
    const auto leader = m_knownLeaders.find(partyId);
    if (!matches(identity) || partyActive(state()) || leader == m_knownLeaders.end() || leader->second == identity.playerId)
        return 0;
    // 申请 UI 同一时刻只显示一个原始动作。
    std::erase_if(m_outgoingActions, [](const auto& action) { return action.kind == PartyActionKind::JoinRequest; });
    m_pendingJoin.reset();
    const auto token = ++m_nextAction;
    m_outgoingActions.push_back({token, PartyActionKind::JoinRequest, partyId, leader->second, 0, {}});
    return token;
}

std::optional<PartyActionResult> PartySession::acknowledgeAction(PartySessionIdentity identity,
                                                               std::uint64_t localAction, std::uint64_t actionId)
{
    if (!matches(identity))
        return std::nullopt;
    auto action = std::find_if(m_outgoingActions.begin(), m_outgoingActions.end(), [&](const auto& item) {
        return item.localId == localAction;
    });
    // 即使快照已作废此动作，也推进序号，令 RPC 回调的 submitting/pending UI 收敛。
    ++m_changeSequence;
    if (action == m_outgoingActions.end())
        return std::nullopt;
    if (actionId == 0 || m_consumedActions.contains({action->kind, actionId}))
    {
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
    if (action->kind == PartyActionKind::JoinRequest && !partyActive(state()) && !result)
        m_pendingJoin = PartyJoinRequest{actionId, action->partyId, {}};
    return result;
}

PartyActionDisposition PartySession::receiveActionResult(PartySessionIdentity identity, const PartyActionResult& result)
{
    if (!matches(identity) || result.actionId == 0 || result.partyId.value == 0 || result.actorPlayerId.value <= 0 ||
        result.actorPlayerId == identity.playerId || result.actorName.empty() ||
        m_consumedActions.contains({result.kind, result.actionId}))
        return PartyActionDisposition::Ignored;
    const auto action = std::find_if(m_outgoingActions.begin(), m_outgoingActions.end(), [&](const auto& item) {
        return item.kind == result.kind && item.partyId == result.partyId && item.actor == result.actorPlayerId &&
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

}  // namespace gameui
