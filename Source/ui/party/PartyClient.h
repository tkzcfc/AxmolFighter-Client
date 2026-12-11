#pragma once

#include "net/NetAgent.h"
#include "ui/party/PartyDungeonLedger.h"
#include "ui/party/PartySession.h"
#include "ui/party/PartyWire.h"

#include <cstdint>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gameui
{

struct TownBootParams;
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
    // 加载结束后投递已验证的入战或未入战即结束的权威返城。
    void update();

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

    // 组队副本返城参数（1424）：battle 匹配且身份未变时取走，取走即消耗。
    std::optional<TownBootParams> takeDungeonReturnBoot(std::uint32_t battleId);

private:
    // 注册 1420..1425 推送解码入口。
    void registerPartyPushes();
    bool sessionActive() const;
    void discardStalePending();

    void onStatePush(const PB::Game::PartyStatePush& push);
    void onInvitePush(const PB::Game::PartyInvitePush& push);
    void onJoinRequestPush(const PB::Game::PartyJoinRequestPush& push);
    void onDungeonStartPush(const PB::Game::PartyDungeonStartPush& push);
    void onDungeonReturnPush(const PB::Game::PartyDungeonReturnPush& push);

    // 1423 受理后的入战参数装配：roster/class_ids 槽位对齐；职业不可解析返回空。
    std::optional<NetBattleParams> buildPartyDungeonParams(const PartyDungeonLaunch& launch);

    // 待应用的返城参数盒（内含 TownBootParams；完整类型只在 .cpp 可见）。
    struct PendingTownReturn;
    std::unique_ptr<PendingTownReturn> m_pendingReturn;
    // 跨当前界面加载保留入战参数；副本结束推送可在真正入战前撤销它。
    struct PendingDungeonLaunch;
    std::unique_ptr<PendingDungeonLaunch> m_pendingLaunch;
    // 全局更新持续推进，不依赖队伍窗口是否打开。
    std::chrono::steady_clock::time_point m_lastTimerUpdate = std::chrono::steady_clock::now();
};

}  // namespace gameui
