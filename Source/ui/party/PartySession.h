#pragma once

#include "PartyDungeonLedger.h"
#include "PartyStore.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace gameui
{

// 1425 结果推送的处置：只有本会话发出的未决动作才产生提示，且只提示一次。
enum class PartyActionDisposition : std::uint8_t
{
    Ignored,
    Rejected,
    Accepted,
};

// 客户端侧的会话内队伍状态：只持有服务端权威快照的本地投影，不持有任何入队规则。
// 关闭界面不清空成员；重新登录/换角色/断线时由 clear/begin 整体作废。
class PartySession
{
public:
    // 新会话身份生效；旧快照、队列与簿记全部丢弃。
    PartySessionIdentity begin(PartyPlayerId playerId, std::int64_t characterId);
    void clear() noexcept;
    PartySessionIdentity identity() const noexcept { return m_identity; }
    bool matches(PartySessionIdentity identity) const noexcept;

    // 校验通过且身份相符才落库；非法或过期快照一律原样丢弃。
    bool receiveState(PartySessionIdentity identity, PartyState state, PartyStateError& error);
    // 新邀请入会话；已入队或重复编号拒绝。
    bool receiveInvitation(PartySessionIdentity identity, PartyInvitation invitation);
    // 本地关闭邀请弹窗：会话忘掉该编号，避免重复弹窗。
    bool dismissInvitation(PartySessionIdentity identity, std::uint64_t invitationId);
    // 队长侧：入队申请推送入审批队列；重复编号拒收。
    bool receiveJoinRequest(PartySessionIdentity identity, PartyJoinRequest request);
    // 审批回执：按编号移除队列项。
    bool resolveJoinRequest(PartySessionIdentity identity, std::uint64_t requestId);
    // 浏览/详情的权威队长用于将申请结果关联到实际审批者。
    void rememberLeader(PartySessionIdentity identity, PartyId partyId, PartyPlayerId leader);
    // 原始动作在 RPC 发出前登记；返回本地编号，0 表示不能发起。
    std::uint64_t beginInvitation(PartySessionIdentity identity, PartyPlayerId target);
    std::uint64_t beginJoin(PartySessionIdentity identity, PartyId partyId);
    // RPC 确认服务端编号后才可投递提前到达的结果；0 编号代表失败并清理动作。
    std::optional<PartyActionResult> acknowledgeAction(PartySessionIdentity identity, std::uint64_t localAction,
                                                       std::uint64_t actionId);
    // 1425：匹配本会话未决动作才受理；受理即消耗该未决项，重复推送不再提示。
    PartyActionDisposition receiveActionResult(PartySessionIdentity identity, const PartyActionResult& result);

    const PartyState& state() const noexcept { return m_store.state(); }
    const std::optional<PartyInvitation>& invitation() const noexcept { return m_invitation; }
    const std::vector<PartyJoinRequest>& joinRequests() const noexcept { return m_joinRequests; }
    // 本会话发出且仍在等待结果的入队申请。
    const std::optional<PartyJoinRequest>& pendingJoin() const noexcept { return m_pendingJoin; }
    // 组队副本运行簿记；随会话整体作废。
    PartyDungeonLedger& dungeonLedger() noexcept { return m_dungeonLedger; }
    const PartyDungeonLedger& dungeonLedger() const noexcept { return m_dungeonLedger; }
    // 快照/邀请/队列的变更序号；界面轮询它决定是否重绘。
    std::uint64_t changeSequence() const noexcept { return m_changeSequence; }

private:
    // 快照落地后按权威状态收敛审批队列：换队长、进副本或换队立即作废。
    void reconcileJoinQueue();

    PartySessionIdentity m_identity;
    PartyStore m_store;
    std::optional<PartyInvitation> m_invitation;
    // 队长侧待审批队列。
    std::vector<PartyJoinRequest> m_joinRequests;
    // 已见过的邀请/申请编号；编号是不透明值，只作去重键不比较大小。
    std::set<std::uint64_t> m_seenInvitations;
    std::set<std::uint64_t> m_seenJoinRequests;
    // 申请方的未决入队申请。
    std::optional<PartyJoinRequest> m_pendingJoin;
    // 只记录本机实际发起的两类动作；提前结果需等回执的精确编号确认。
    struct OutgoingAction
    {
        std::uint64_t localId;
        PartyActionKind kind;
        PartyId partyId;
        PartyPlayerId actor;
        std::uint64_t actionId = 0;
        std::vector<PartyActionResult> earlyResults;
    };
    std::vector<OutgoingAction> m_outgoingActions;
    std::uint64_t m_nextAction = 0;
    std::map<PartyId, PartyPlayerId> m_knownLeaders;
    std::set<std::pair<PartyActionKind, std::uint64_t>> m_consumedActions;
    PartyDungeonLedger m_dungeonLedger;
    std::uint64_t m_changeSequence = 0;
};

}  // namespace gameui
