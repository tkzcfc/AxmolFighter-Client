#pragma once

#include "PartyDungeonLedger.h"
#include "PartyStore.h"
#include "PartyWire.h"

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace gameui
{

struct NetBattleParams;
struct PartyTownDelivery;

enum class PartyDungeonStartState
{
    Idle,
    Requesting,
    AwaitingEntry,
    Unknown,
};

struct PartyDungeonRequestToken
{
    std::uint64_t value = 0;
    bool operator==(const PartyDungeonRequestToken&) const = default;
};

struct PartyDungeonReturnCandidate
{
    std::uint64_t id = 0;
    std::uint64_t enterId = 0;
    std::shared_ptr<PartyTownDelivery> delivery;
};

enum class PartyDungeonReplyKind
{
    Response,
    NotSent,
    Unknown,
};

// 传输层只解码回执；归属、字段匹配和等待状态由会话裁定。
struct PartyDungeonStartReply
{
    PartyDungeonReplyKind kind = PartyDungeonReplyKind::Unknown;
    std::int32_t code = 0;
    std::int32_t copyId = 0;
    std::int32_t roomId = 0;
    std::uint32_t battleId = 0;
    std::uint64_t runId = 0;
};

enum class PartyDungeonReplyDisposition
{
    Ignored,
    Rejected,
    Accepted,
    Unknown,
};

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
    // 队长侧：使用服务端剩余寿命入队；移交重放不延长已知编号的原到期时间。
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
                                                       std::uint64_t actionId, std::uint32_t remainingMs);
    // 1425：匹配本会话未决动作才受理；受理即消耗该未决项，重复推送不再提示。
    PartyActionDisposition receiveActionResult(PartySessionIdentity identity, const PartyActionResult& result);
    // 按应用帧推进有限期邀请、申请与结果关联；过期会递增 changeSequence。
    void advanceTime(std::uint32_t elapsedMs);
    // UI 纯查询本机发给该目标的邀请；收到邀请不代表已向邀请人发送请求。
    PartyInvitationStatus invitationStatus(PartyPlayerId target) const noexcept;
    bool canStartDungeon() const noexcept;
    PartyDungeonStartState dungeonStartState() const noexcept { return m_dungeonRequest.state; }
    PartyDungeonRequestToken beginDungeonStart(PartySessionIdentity identity, std::int32_t copyId, std::int32_t roomId);
    PartyDungeonReplyDisposition receiveDungeonStartReply(PartySessionIdentity identity, PartyDungeonRequestToken token,
                                                         const PartyDungeonStartReply& reply);
    void invalidateBattleSession();
    // 副本入场与个人返城只接受当前身份的精确 battle/run/copy，不以队伍墓碑代替结果。
    bool startDungeon(PartySessionIdentity identity, std::uint32_t battleId, std::uint64_t runId, std::int32_t copyId,
                       std::shared_ptr<const NetBattleParams> launch = {}, std::int32_t roomId = 0);
    bool acceptDungeonReturn(PartySessionIdentity identity, std::uint32_t battleId,
                              std::uint64_t runId, std::int32_t copyId, std::shared_ptr<PartyTownDelivery> delivery = {},
                              std::uint64_t enterId = 0);
    // 建房失败没有参战记录，只有当前城镇已证明入场编号更新才允许关闭该场次。
    bool restoreBeforeStart(PartySessionIdentity identity, std::uint32_t battleId, std::uint64_t runId,
                             std::int32_t copyId, std::shared_ptr<PartyTownDelivery> delivery, std::uint64_t enterId = 0);
    bool deferBeforeStartReturn(PartySessionIdentity identity, std::uint32_t battleId, std::uint64_t runId,
                                std::int32_t copyId, std::uint64_t enterId,
                                std::shared_ptr<PartyTownDelivery> delivery);
    std::vector<PartyDungeonReturnCandidate> pendingBeforeStartReturns() const;
    bool acceptBeforeStartReturn(PartySessionIdentity identity, std::uint64_t candidateId);
    bool discardBeforeStartReturn(PartySessionIdentity identity, std::uint64_t candidateId,
                                  bool quarantineRun = true);
    bool hasBeforeStartReturn(std::uint32_t battleId, std::uint64_t runId, std::int32_t copyId) const noexcept;
    bool hasPendingDungeonReturn(std::uint32_t battleId, std::uint64_t runId, std::int32_t copyId) const noexcept;
    bool deferDungeonStart(PartySessionIdentity identity, PartyDungeonLaunch launch);
    std::optional<PartyDungeonLaunch> takeUnblockedDungeonStart();
    bool launchPending() const noexcept { return !!m_launch; }
    std::size_t pendingReturnCount() const noexcept { return m_returns.size(); }
    std::shared_ptr<PartyTownDelivery> frontDungeonReturn() const noexcept;
    std::shared_ptr<PartyTownDelivery> findDungeonReturn(std::uint64_t enterId) const noexcept;
    bool discardDungeonReturn(const std::shared_ptr<PartyTownDelivery>& delivery);
    bool requestDungeonLeave(PartySessionIdentity identity, std::uint32_t battleId);
    void cancelDungeonLeave(PartySessionIdentity identity, std::uint32_t battleId);
    const std::optional<PartyDungeonParticipation>& dungeonParticipation() const noexcept { return m_dungeonParticipation; }

    const PartyState& state() const noexcept { return m_store.state(); }
    const std::optional<PartyInvitation>& invitation() const noexcept { return m_invitation; }
    const std::vector<PartyJoinRequest>& joinRequests() const noexcept { return m_joinRequests; }
    // 本会话发出且仍在等待结果的入队申请。
    const std::optional<PartyJoinRequest>& pendingJoin() const noexcept { return m_pendingJoin; }
    // 组队副本运行簿记；随会话整体作废。
    const PartyDungeonLedger& dungeonLedger() const noexcept { return m_dungeonLedger; }
    // 快照/邀请/队列的变更序号；界面轮询它决定是否重绘。
    std::uint64_t changeSequence() const noexcept { return m_changeSequence; }

private:
    friend class PartyClient;
    struct ReturnCandidate;
    void clearDungeon() noexcept;
    void retireDungeonRequest(bool returnOnlyOnSuccess = false) noexcept;
    void revokeReturnOnlyDungeon() noexcept;
    bool matchesReturnOnlyRequest(const ReturnCandidate& candidate) const noexcept;
    void retireReturnCandidates() noexcept;
    void tombstoneReturnCandidate(const ReturnCandidate& candidate);
    void quarantineRun(PartySessionIdentity identity, std::uint32_t battleId, std::uint64_t runId);
    bool matchesDungeonStart(std::uint32_t battleId, std::uint64_t runId, std::int32_t copyId) const noexcept;
    bool disconnectedRun(std::uint32_t battleId, std::uint64_t runId) const noexcept;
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
    PartyPlayerId m_queueLeader;
    PartyId m_queueParty;
    // 只记录本机实际发起的两类动作；提前结果需等回执的精确编号确认。
    struct OutgoingAction
    {
        std::uint64_t localId;
        PartyActionKind kind;
        PartyId partyId;
        PartyPlayerId actor;
        std::uint64_t actionId = 0;
        std::uint32_t remainingMs = 0;
        std::vector<PartyActionResult> earlyResults;
    };
    std::vector<OutgoingAction> m_outgoingActions;
    std::uint64_t m_nextAction = 0;
    std::map<PartyId, PartyPlayerId> m_knownLeaders;
    std::map<std::uint64_t, PartyPlayerId> m_requestOwners;
    // 队长移交期间保留最初到期时刻，重放不能延长申请寿命。
    std::map<std::uint64_t, std::uint64_t> m_requestDeadlines;
    std::uint64_t m_elapsedMs = 0;
    std::set<std::pair<PartyActionKind, std::uint64_t>> m_consumedActions;
    PartyDungeonLedger m_dungeonLedger;
    struct DungeonRequest
    {
        PartyDungeonStartState state = PartyDungeonStartState::Idle;
        PartyDungeonRequestToken token;
        PartyId partyId;
        PartyPlayerId captainPlayerId;
        std::int32_t copyId = 0;
        std::int32_t roomId = 0;
    };
    DungeonRequest m_dungeonRequest;
    struct RetiredDungeonRequest
    {
        PartySessionIdentity identity;
        PartyDungeonRequestToken token;
        PartyId partyId;
        PartyPlayerId captainPlayerId;
        std::int32_t copyId;
        std::int32_t roomId;
        bool returnOnlyOnSuccess = false;
    };
    std::deque<RetiredDungeonRequest> m_retiredDungeonRequests;
    std::uint64_t m_nextDungeonRequest = 0;
    // 队长可能只收到受理回执就断线。该回执不授予参战资格。
    std::optional<PartyDungeonParticipation> m_acknowledgedDungeon;
    // 同队离开副本后，精确回执仍可关联个人返城，但不再授权迟到的入战推送。
    bool m_acknowledgedStartAllowed = false;
    std::optional<PartyDungeonParticipation> m_returnOnlyDungeon;
    std::optional<PartyDungeonParticipation> m_dungeonParticipation;
    // 界面参数只由投递方解读。旧场返城尚未挂接时，下一场可能也已结束。
    std::shared_ptr<const NetBattleParams> m_launch;
    struct DungeonReturn
    {
        PartyDungeonParticipation run;
        std::uint64_t enterId;
        std::shared_ptr<PartyTownDelivery> delivery;
    };
    std::deque<DungeonReturn> m_returns;
    // 未通过城镇水位校验的候选不占用返城队列，也不能结束后续请求。
    struct ReturnCandidate
    {
        std::uint64_t id;
        PartySessionIdentity identity;
        PartyDungeonRequestToken token;
        PartyId partyId;
        PartyPlayerId leaderPlayerId;
        std::uint64_t partyRevision;
        bool recoveryPermit = false;
        bool returnOnlyRequest = false;
        DungeonReturn pending;
    };
    std::deque<ReturnCandidate> m_returnCandidates;
    std::uint64_t m_nextReturnCandidate = 0;
    struct ReturnCandidateTombstone
    {
        PartyPlayerId playerId;
        std::int64_t characterId;
        std::uint32_t battleId;
        std::uint64_t runId;
        std::int32_t copyId;
        std::uint64_t enterId;
        bool operator==(const ReturnCandidateTombstone&) const = default;
    };
    std::deque<ReturnCandidateTombstone> m_returnCandidateTombstones;
    struct DisconnectedRun
    {
        PartyPlayerId playerId;
        std::int64_t characterId;
        std::uint32_t battleId;
        std::uint64_t runId;
        bool operator==(const DisconnectedRun&) const = default;
    };
    struct RecoveryReturnPermit
    {
        PartyPlayerId playerId;
        std::int64_t characterId;
        std::int32_t copyId;
        PartySessionIdentity identity;
        bool rebound = false;
    };
    struct DeferredDungeonStart
    {
        PartySessionIdentity identity;
        PartyId partyId;
        PartyPlayerId leaderPlayerId;
        PartyDungeonLaunch launch;
    };
    std::optional<DeferredDungeonStart> m_deferredDungeonStart;
    // 有界的跨代关联，不保存旧场景或载荷；空会话的连续重置不能清掉它。
    std::deque<DisconnectedRun> m_disconnectedRuns;
    // 断线前已获准副本的单次个人返城许可，重登后仅对同账号角色与副本生效。
    std::optional<RecoveryReturnPermit> m_recoveryReturnPermit;
    std::uint64_t m_changeSequence = 0;
};

}  // namespace gameui
