#pragma once

#include "net/NetAgent.h"
#include "ui/core/Navigation.h"
#include "ui/party/PartySession.h"
#include "ui/party/PartyWire.h"

#include <cstdint>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace PB::Game { class PartyEnterDungeonResp; }

namespace gameui
{

class MessageDialog;

struct NetBattleParams;

// 组队客户端工作流。规则全部在 game 服：本类只发起请求、投递结果、
// 并把服务端推送的权威快照灌进会话模型，绝不本地重算队伍规则。
class PartyClient : public net::NetAgent
{
public:
    using OpCallback = std::function<void(const PartyOpResult&)>;
    using BrowseCallback = std::function<void(bool ok, std::vector<PartySummary>)>;
    using InspectCallback = std::function<void(bool ok, std::optional<PartyState>)>;
    using EligibleCallback = std::function<void(bool ok, std::vector<PartyEligiblePlayer>)>;

    PartyClient();
    ~PartyClient() override;
    // 页面调度前确认上次挂接，再投递本轮的权威通知。
    void update();
    void invalidateBattleSession();

    // —— 请求：均由 game 服裁可；回执只在会话身份未变化时投递 ——
    void createParty(std::string name, OpCallback callback);
    void leaveParty(OpCallback callback);
    bool canKickOfflineMember(PartyPlayerId target) const noexcept;
    void kickOfflineMember(PartyPlayerId target, OpCallback callback);
    void requestJoin(PartyId partyId, OpCallback callback);
    void invitePlayer(PartyPlayerId target, OpCallback callback);
    void respondInvitation(const PartyInvitation& invitation, bool accept, OpCallback callback);
    void dismissInvitation(std::uint64_t invitationId);
    void transferCaptain(PartyPlayerId target, OpCallback callback);
    void approveJoinRequest(const PartyJoinRequest& request, bool approve, OpCallback callback);
    // 队长发起组队副本入口；全体成员（含队长）由 1423 统一进战。
    void startDungeon(std::int32_t copyId, std::int32_t roomId, OpCallback callback);
    bool canStartDungeon() const noexcept;
    void listParties(BrowseCallback callback);
    void inspectParty(PartyId partyId, InspectCallback callback);
    void listEligiblePlayers(EligibleCallback callback);

    // 1425 结果推送入口：仅本机原始动作的结果提示一次。
    PartyActionDisposition ingestActionResult(const PartyActionResult& result);

    // 会话身份下的权威队伍快照（存于 GameSessionModel；登录/断线时整体失效）。
    const PartySession& session() const;
    PartySession& session();
#if _AX_TESTS
    std::size_t returnCandidateAttemptsForTest() const noexcept { return m_returnCandidateAttempts; }
    NavigationTicket ticketForTest() const { return m_ticket; }
#endif

protected:
    void onDungeonStartResponse(PartySessionIdentity identity, const OpCallback& callback,
                                const PB::Game::PartyEnterDungeonResp* response, std::string_view error);

private:
    class PartyReturnScreen;
    // 注册 1420..1425 推送解码入口。
    void registerPartyPushes();
    bool sessionActive() const;
    bool disconnectedRun(std::uint32_t battleId, std::uint64_t runId) const;
    void confirmNavigation();
    void updateReturnFailure();
    void onPush(std::uint16_t msgId, const std::string_view& payload) override;

    void onStatePush(const PB::Game::PartyStatePush& push);
    void onInvitePush(const PB::Game::PartyInvitePush& push);
    void onJoinRequestPush(const PB::Game::PartyJoinRequestPush& push);
    void onDungeonStartPush(const PB::Game::PartyDungeonStartPush& push);
    void onDungeonReturnPush(const PB::Game::PartyDungeonReturnPush& push);

    // 1423 受理后的入战参数装配：roster/class_ids 槽位对齐；职业不可解析返回空。
    std::optional<NetBattleParams> buildPartyDungeonParams(const PartyDungeonLaunch& launch);

    struct DisconnectedRun
    {
        PartyPlayerId playerId;
        std::int64_t characterId;
        std::uint32_t battleId;
        std::uint64_t runId;
        bool operator==(const DisconnectedRun&) const = default;
    };
    std::deque<DisconnectedRun> m_disconnectedRuns;

    // 结果只对应投递时的那一份载荷，晚到的确认不能清掉下一场。
    NavigationTicket m_ticket;
    std::weak_ptr<const NetBattleParams> m_entering;
    std::weak_ptr<PartyTownDelivery> m_returning;
    std::weak_ptr<MessageDialog> m_returnFailureDialog;
    std::uint64_t m_returnFailureTicket = 0;
#if _AX_TESTS
    std::size_t m_returnCandidateAttempts = 0;
#endif
    // 全局更新持续推进，不依赖队伍窗口是否打开。
    std::chrono::steady_clock::time_point m_lastTimerUpdate = std::chrono::steady_clock::now();
};

}  // namespace gameui
