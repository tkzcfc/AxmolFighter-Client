#include "ui/party/PartyClient.h"

#include "AppContext.h"
#include "model/GameSessionModel.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/MapTables.h"
#include "ui/battle/BattleBootParams.h"
#include "ui/battle/LocalRoleUtils.h"
#include "ui/core/ScreenManager.h"
#include "ui/screens/DungeonSelectScreen.h"
#include "ui/screens/GameScreen.h"
#include "ui/screens/TownScreen.h"
#include "ui/widgets/common/MessageDialog.h"

#include <net/client_game.pb.h>
#include <net/client_battle.pb.h>
#include <net/client_town.pb.h>

#include <fmt/format.h>

#include <algorithm>
#include <limits>
#include <utility>

namespace gameui
{

struct PartyTownDelivery
{
    std::uint32_t battleId;
    std::uint64_t runId;
    std::uint64_t enterId;
    bool preStartRestore;
    TownBootParams boot;
    // 1424 与城镇构造之间收到的增量也属于本次入场，不能引用网络回调的临时缓冲。
    std::vector<std::pair<std::uint16_t, std::string>> pushes;
};

// 基类已经按入场编号开始监听。早到的增量必须先进入同一个 FIFO，否则加载中的离开会被旧的进入覆盖。
class PartyClient::PartyReturnScreen final : public TownScreen
{
public:
    explicit PartyReturnScreen(const std::shared_ptr<PartyTownDelivery>& delivery) : TownScreen(delivery->boot)
    {
#if _AX_TESTS
        ++AppContext::get().partyClient()->m_returnCandidateAttempts;
#endif
        // 只分发给本候选，不改队首。取包被拒时随候选销毁，重试仍有完整原件。
        for (const auto& [id, bytes] : delivery->pushes)
            dispatchPush(id, bytes);
    }
};

namespace
{
bool canDeliverReturn(const PartyTownDelivery& delivery)
{
    auto* current = AppContext::get().screenManager()->getCurrentScreen();
    if (auto* town = dynamic_cast<TownScreen*>(current))
    {
        // 普通城镇加载期间还没有入场编号，不能用零作为未知场次恢复的依据。
        if (delivery.preStartRestore && town->acceptsNewerServerEnter(1).value_or(true))
            return false;
        return town->acceptsNewerServerEnter(delivery.enterId).value_or(false);
    }
    if (delivery.preStartRestore)
        return false;
    if (auto* game = dynamic_cast<GameScreen*>(current))
        return game->isPartyBattle(delivery.battleId);
    // 入战尚未挂接就结束，原来的副本页也可能已经关闭。
    return true;
}

// 未登录或未选角色时的中文提示。
constexpr const char* kNoSessionText = "请先进入游戏";
// 传输失败时的中文提示；详细错误只进英文日志。
constexpr const char* kTransportText = "网络异常，请稍后重试";
PartyOpResult serverPartyResult(std::int32_t code, const std::string& message)
{
    if (code != 0)
        AXLOGW("PartyClient: server operation rejected (code={}, message={})", code, message);
    // 服务端不能借用客户端保留码传递上屏字符串。
    return PartyOpResult{code == kPartyLocalRejected ? -1 : code, message};
}
}  // namespace

PartyClient::PartyClient() : net::NetAgent()
{
    registerPartyPushes();
}

PartyClient::~PartyClient()
{
    m_ticket.cancel();
}

void PartyClient::invalidateBattleSession()
{
    auto& party = session();
    m_ticket.cancel();
    m_ticket = {};
    m_entering.reset();
    m_returning.reset();
    // 保留弹窗弱引用，下一次 updateReturnFailure 在动画允许时关闭它。
    m_returnFailureTicket = 0;
    party.invalidateBattleSession();
}

const PartySession& PartyClient::session() const
{
    auto* model = AppContext::get().gameSession();
    AXASSERT(model, "GameSessionModel missing");
    return model->party;
}

PartySession& PartyClient::session()
{
    auto* model = AppContext::get().gameSession();
    AXASSERT(model, "GameSessionModel missing");
    return model->party;
}

bool PartyClient::sessionActive() const
{
    return session().matches(session().identity());
}

void PartyClient::confirmNavigation()
{
    auto& party = session();
    const auto entering = m_entering.lock();
    const auto returning = m_returning.lock();
    const bool sameEntry = entering && entering == party.m_launch;
    const bool sameReturn = returning && returning == party.frontDungeonReturn();
    if (m_ticket.pending() && (sameEntry || sameReturn || !m_ticket.cancel()))
        return;
    // 仲裁失效可以重新核验。资源拒绝保留原票，直到用户明确重试或会话清掉队首。
    if (sameReturn && m_ticket.status() == NavigationStatus::Rejected)
        return;
    if (m_ticket.committed())
    {
        if (sameEntry)
            party.m_launch.reset();
        if (sameReturn)
            party.discardDungeonReturn(returning);
    }
    m_entering.reset();
    m_returning.reset();
    m_ticket = {};
}

void PartyClient::resolveReturnCandidates()
{
    auto& party = session();
    const auto candidates = party.pendingBeforeStartReturns();
    if (candidates.empty())
        return;
    auto* town = dynamic_cast<TownScreen*>(AppContext::get().screenManager()->getCurrentScreen());
    // 选关页没有权威入场水位，城镇尚未同步时也不能用零判定新旧。
    if (!town || town->acceptsNewerServerEnter(1).value_or(true))
        return;
    for (const auto& candidate : candidates)
    {
        const auto acceptedByWatermark = town->acceptsNewerServerEnter(candidate.enterId);
        if (!acceptedByWatermark)
            continue;
        if (*acceptedByWatermark)
            party.acceptBeforeStartReturn(party.identity(), candidate.id);
        else
            party.discardBeforeStartReturn(party.identity(), candidate.id, false);
    }
}

void PartyClient::update()
{
    confirmNavigation();
    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastTimerUpdate).count();
    if (elapsed > 0)
    {
        const auto elapsedMs = static_cast<std::uint64_t>(elapsed) > std::numeric_limits<std::uint32_t>::max()
                                   ? std::numeric_limits<std::uint32_t>::max()
                                   : static_cast<std::uint32_t>(elapsed);
        session().advanceTime(elapsedMs);
        m_lastTimerUpdate += std::chrono::milliseconds(elapsed);
    }
    auto* manager = AppContext::get().screenManager();
    if (!manager)
        return;
    updateReturnFailure();
    if (m_ticket.pending() || m_ticket.status() == NavigationStatus::Rejected)
        return;
    resolveReturnCandidates();
    auto& party = session();
    if (auto launch = party.takeUnblockedDungeonStart())
        admitDungeonStart(*launch);
    const auto identity = party.identity();
    if (party.pendingReturnCount() != 0)
    {
        const auto delivery = party.frontDungeonReturn();
        if (delivery->preStartRestore && !dynamic_cast<TownScreen*>(manager->getCurrentScreen()))
            return;
        if (!canDeliverReturn(*delivery))
        {
            AXLOGW("PartyClient: stale town return ignored (battle={})", delivery->battleId);
            party.discardDungeonReturn(delivery);
            return;
        }
        m_returning = delivery;
        m_ticket = manager->switchFor<PartyReturnScreen>(NavigationPriority::Return, [identity, weak = m_returning] {
            const auto& current = AppContext::get().gameSession()->party;
            const auto pending = weak.lock();
            return current.matches(identity) && pending && current.frontDungeonReturn() == pending &&
                   canDeliverReturn(*pending);
        }, delivery);
        return;
    }
    if (!party.m_launch || manager->isLoading())
        return;
    m_entering = party.m_launch;
    m_ticket = manager->switchFor<GameScreen>(NavigationPriority::Entry, [identity, weak = m_entering] {
        const auto& current = AppContext::get().gameSession()->party;
        const auto pending = weak.lock();
        return current.matches(identity) && pending && current.m_launch == pending && current.pendingReturnCount() == 0;
    }, *party.m_launch);
}

void PartyClient::updateReturnFailure()
{
    const bool rejected = m_ticket.status() == NavigationStatus::Rejected;
    if (auto dialog = m_returnFailureDialog.lock(); dialog && dialog->getState() != UIState::None)
    {
        // 开场动画中 close() 无效，保留弱引用直到下一次可关闭。换代后旧按钮也不能退出游戏。
        if (!rejected || m_returnFailureTicket != m_ticket.id())
            dialog->close();
        return;
    }
    if (!rejected)
        return;

    m_returnFailureTicket = m_ticket.id();
    const auto choose = [identity = session().identity(), weak = m_returning, ticket = m_ticket.id()](bool retry) {
        auto& client = *AppContext::get().partyClient();
        const auto& party = client.session();
        const auto delivery = weak.lock();
        if (!party.matches(identity) || !delivery || party.frontDungeonReturn() != delivery ||
            client.m_ticket.id() != ticket || client.m_ticket.status() != NavigationStatus::Rejected)
            return;
        if (retry)
            client.m_ticket = {};
        else
            ax::Director::getInstance()->end();
    };
    m_returnFailureDialog = MessageDialog::show("城镇资源加载失败，无法返城。", [choose] { choose(true); },
                                               [choose] { choose(false); }, MessageDialog::BackPolicy::ExplicitChoice);
    if (auto dialog = m_returnFailureDialog.lock())
    {
        dialog->getChild<GButton>("confirmButton")->setTitle("重试");
        dialog->getChild<GButton>("cancelButton")->setTitle("退出游戏");
    }
}

void PartyClient::onPush(std::uint16_t msgId, const std::string_view& payload)
{
    auto& party = session();
    if (party.pendingReturnCount() == 0 && party.pendingBeforeStartReturns().empty())
        return;
    // 只在返城等待窗口解码这四类增量。挂接后同一包已由 TownSync 的监听直接接收。
    const auto retain = [&]<class Push>() {
        Push push;
        if (!push.ParseFromArray(payload.data(), static_cast<int>(payload.size())))
            return;
        const auto delivery = party.findDungeonReturn(push.enter_id());
        if (delivery && (!m_ticket.committed() || m_returning.lock() != delivery))
            delivery->pushes.emplace_back(msgId, payload);
        for (const auto& candidate : party.pendingBeforeStartReturns())
            if (candidate.enterId == push.enter_id() && candidate.delivery)
                candidate.delivery->pushes.emplace_back(msgId, payload);
    };
    switch (msgId)
    {
    case PB::Town::ScenePlayerEnterPush::Id: retain.operator()<PB::Town::ScenePlayerEnterPush>(); break;
    case PB::Town::ScenePlayerLeavePush::Id: retain.operator()<PB::Town::ScenePlayerLeavePush>(); break;
    case PB::Town::ScenePlayerAppearancePush::Id: retain.operator()<PB::Town::ScenePlayerAppearancePush>(); break;
    case PB::Town::ScenePlayerStatesPush::Id: retain.operator()<PB::Town::ScenePlayerStatesPush>(); break;
    }
}

void PartyClient::registerPartyPushes()
{
    this->listenPush([this](PB::Game::PartyStatePush& push) { onStatePush(push); });
    this->listenPush([this](PB::Game::PartyInvitePush& push) { onInvitePush(push); });
    this->listenPush([this](PB::Game::PartyJoinRequestPush& push) { onJoinRequestPush(push); });
    this->listenPush([this](PB::Game::PartyDungeonStartPush& push) { onDungeonStartPush(push); });
    this->listenPush([this](PB::Game::PartyDungeonReturnPush& push) { onDungeonReturnPush(push); });
    this->listenPush([this](PB::Game::PartyActionResultPush& push) {
        if (!sessionActive())
            return;
        const auto result = actionResultFromPush(push);
        if (!result)
        {
            AXLOGW("PartyClient: malformed PartyActionResultPush dropped (action={})", push.action_id());
            return;
        }
        ingestActionResult(*result);
    });
}

void PartyClient::onStatePush(const PB::Game::PartyStatePush& push)
{
    if (!sessionActive())
    {
        AXLOGW("PartyClient: PartyStatePush dropped without session (party={})", push.party_id());
        return;
    }
    auto state = partyStateFromPush(push);
    if (!state)
    {
        AXLOGW("PartyClient: malformed PartyStatePush dropped (party={}, revision={})", push.party_id(),
               push.revision());
        return;
    }
    PartyStateError error = PartyStateError::None;
    if (!session().receiveState(session().identity(), std::move(*state), error))
        AXLOGW("PartyClient: PartyStatePush rejected (party={}, revision={}, error={})", push.party_id(),
               push.revision(), static_cast<int>(error));
}

void PartyClient::onInvitePush(const PB::Game::PartyInvitePush& push)
{
    if (!sessionActive())
    {
        AXLOGW("PartyClient: PartyInvitePush dropped without session (invitation={})", push.invitation_id());
        return;
    }
    auto invitation = invitationFromPush(push);
    if (!invitation || !session().receiveInvitation(session().identity(), std::move(*invitation)))
        AXLOGW("PartyClient: PartyInvitePush rejected (invitation={})", push.invitation_id());
}

void PartyClient::onJoinRequestPush(const PB::Game::PartyJoinRequestPush& push)
{
    if (!sessionActive())
    {
        AXLOGW("PartyClient: PartyJoinRequestPush dropped without session (request={})", push.request_id());
        return;
    }
    auto request = joinRequestFromPush(push);
    if (!request || !session().receiveJoinRequest(session().identity(), std::move(*request)))
        AXLOGW("PartyClient: PartyJoinRequestPush rejected (request={})", push.request_id());
}

void PartyClient::onDungeonStartPush(const PB::Game::PartyDungeonStartPush& push)
{
    confirmNavigation();
    if (!sessionActive())
    {
        AXLOGW("PartyClient: PartyDungeonStartPush dropped without session (battle={})", push.battle_id());
        return;
    }
    auto launch = dungeonLaunchFromPush(push);
    if (!launch || !dungeonLaunchMatchesSession(*launch, session().identity().playerId, session().state()))
    {
        AXLOGW("PartyClient: malformed PartyDungeonStartPush dropped (battle={})", push.battle_id());
        return;
    }
    auto& party = session();
    auto* currentScreen = AppContext::get().screenManager()->getCurrentScreen();
    const bool candidateMustWaitForTown = dynamic_cast<DungeonSelectScreen*>(currentScreen) ||
                                          dynamic_cast<TownScreen*>(currentScreen);
    resolveReturnCandidates();
    if (party.hasPendingDungeonReturn(launch->battleId, launch->partyDungeonId, launch->copyId))
        return;
    if (candidateMustWaitForTown && party.deferDungeonStart(party.identity(), *launch))
        return;
    admitDungeonStart(*launch);
}

void PartyClient::admitDungeonStart(const PartyDungeonLaunch& launch)
{
    if (!dungeonLaunchMatchesSession(launch, session().identity().playerId, session().state()))
        return;
    // 先完整校验（含职业解析），全部通过才登记簿记；非法推送不占用启动名额。
    auto params = buildPartyDungeonParams(launch);
    if (!params)
    {
        AXLOGE("PartyClient: refusing party dungeon with unusable roster (battle={})", launch.battleId);
        return;
    }
    if (!session().startDungeon(session().identity(), launch.battleId, launch.partyDungeonId, launch.copyId,
                                std::make_shared<NetBattleParams>(std::move(*params)), launch.roomId))
        AXLOGI("PartyClient: duplicate or conflicting dungeon start ignored (battle={})", launch.battleId);
}

// 组队副本入战参数装配：roster/class_ids 槽位对齐；本机槽位由 BattleStartPush 下发。
std::optional<NetBattleParams> PartyClient::buildPartyDungeonParams(const PartyDungeonLaunch& launch)
{
    NetBattleParams params;
    params.kind = NetBattleKind::PartyDungeon;
    params.battleId = launch.battleId;
    params.roomId = launch.roomId;
    params.copyId = launch.copyId;
    params.partyDungeonId = launch.partyDungeonId;
    // 队长标记来自权威快照；墓碑快照取不到时为 0（HUD 不标记队长）。
    params.captainPlayerId = session().state().leaderPlayerId.value;
    for (std::size_t index = 0; index < launch.roster.size(); ++index)
    {
        auto setup = resolveClassPlayerSetup(launch.classIds[index]);
        if (!setup)
            return std::nullopt;
        setup->slot = static_cast<std::uint32_t>(index);
        params.players.push_back(std::move(*setup));
    }
    if (params.players.empty())
        return std::nullopt;
    mugen::sim::WorldSetup setup;
    setup.roomId = launch.roomId;
    setup.copyId = launch.copyId;
    setup.players = params.players;
    std::string error;
    if (!mugen::sim::validateWorldSetup(setup, error))
    {
        AXLOGW("PartyClient: invalid dungeon world setup: {}", error);
        return std::nullopt;
    }
    return params;
}

void PartyClient::onDungeonReturnPush(const PB::Game::PartyDungeonReturnPush& push)
{
    confirmNavigation();
    if (!sessionActive())
    {
        AXLOGW("PartyClient: PartyDungeonReturnPush dropped without session (battle={})", push.battle_id());
        return;
    }
    // 先校验载荷：缺入场编号或场景不可用的推送不消耗返城名额。
    if (!validDungeonReturn(push, session().identity().playerId) ||
        !mugen::conf::Config::instance().find<mugen::conf::TownConfig>(static_cast<std::int32_t>(push.scene().map_id())))
    {
        AXLOGW("PartyClient: PartyDungeonReturnPush missing usable scene (battle={})", push.battle_id());
        return;
    }
    auto& party = session();
    const auto identity = party.identity();
    auto delivery = std::make_shared<PartyTownDelivery>();
    delivery->battleId = push.battle_id();
    delivery->runId = push.party_dungeon_id();
    delivery->enterId = push.enter_id();
    delivery->preStartRestore = !party.dungeonLedger().started(push.battle_id());
    delivery->boot.townId = static_cast<std::int32_t>(push.scene().map_id());
    delivery->boot.serverReturn = TownServerReturn{push.enter_id(), push.scene(),
        std::vector<PB::Types::TownPlayerInfo>(push.players().begin(), push.players().end())};

    // 旧城镇或错误战场的消息不能关闭本场。排队中的返城按入场编号严格递增。
    auto* manager = AppContext::get().screenManager();
    if (!manager || (!delivery->preStartRestore && party.pendingReturnCount() == 0 && !canDeliverReturn(*delivery)))
    {
        AXLOGW("PartyClient: return rejected for current screen or enter id (battle={})", push.battle_id());
        return;
    }
    if (delivery->preStartRestore)
    {
        if (!dynamic_cast<TownScreen*>(manager->getCurrentScreen()) &&
            !dynamic_cast<DungeonSelectScreen*>(manager->getCurrentScreen()))
            return;
        if (!party.deferBeforeStartReturn(identity, push.battle_id(), push.party_dungeon_id(), push.copy_id(),
                                          delivery->enterId, delivery))
            return;
        resolveReturnCandidates();
        return;
    }
    if (!party.acceptDungeonReturn(identity, push.battle_id(), push.party_dungeon_id(), push.copy_id(), delivery,
                                   push.enter_id()))
    {
        AXLOGW("PartyClient: dungeon return correlation rejected (battle={})", push.battle_id());
        return;
    }
    // 只有精确匹配的返城能撤回入战。上一场尚未交付的返城票不能动。
    confirmNavigation();
}

PartyActionDisposition PartyClient::ingestActionResult(const PartyActionResult& result)
{
    const auto identity = session().identity();
    const auto disposition = session().receiveActionResult(identity, result);
    if (disposition == PartyActionDisposition::Ignored)
        return disposition;
    // 中文提示只对本会话发出的未决动作弹一次（受理即消耗）。
    const std::string actor = result.actorName.empty() ? std::string("对方") : result.actorName;
    switch (result.kind)
    {
    case PartyActionKind::Invitation:
        MessageDialog::show(fmt::format("{}{}了你的组队邀请", actor, result.accepted ? "接受" : "拒绝"));
        break;
    case PartyActionKind::JoinRequest:
        MessageDialog::show(fmt::format("{}{}了你的入队申请", actor, result.accepted ? "同意" : "拒绝"));
        break;
    }
    return disposition;
}

void PartyClient::createParty(std::string name, OpCallback callback)
{
    if (!sessionActive())
    {
        callback(PartyOpResult{kPartyLocalRejected, kNoSessionText});
        return;
    }
    if (session().dungeonParticipation() || session().state().inDungeon)
    {
        callback(PartyOpResult{kPartyLocalRejected, "请先完成当前副本返城"});
        return;
    }
    const PartySessionIdentity identity = session().identity();
    PB::Game::PartyCreateReq req;
    req.set_name(name);
    this->call(req, [this, identity, cb = std::move(callback)](const PB::Game::PartyCreateResp* resp,
                                                               std::string_view error) mutable {
        if (!session().matches(identity))
        {
            AXLOGW("PartyClient: createParty response dropped after identity change");
            return;
        }
        if (!resp)
        {
            AXLOGW("PartyClient: createParty transport failed: {}", error);
            cb(PartyOpResult{kPartyLocalRejected, kTransportText});
            return;
        }
        if (resp->code() == 0)
        {
            PartyStateError stateError = PartyStateError::None;
            auto state = partyStateFromCreate(*resp);
            if (!state || !session().receiveState(identity, std::move(*state), stateError))
                AXLOGW("PartyClient: create accepted but snapshot rejected (party={}, error={})", resp->party_id(),
                       static_cast<int>(stateError));
        }
        cb(serverPartyResult(resp->code(), resp->message()));
    });
}

void PartyClient::leaveParty(OpCallback callback)
{
    if (!sessionActive())
    {
        callback(PartyOpResult{kPartyLocalRejected, kNoSessionText});
        return;
    }
    const PartySessionIdentity identity = session().identity();
    std::uint32_t leavingBattleId = 0;
    if (const auto active = session().dungeonParticipation())
    {
        if (!session().requestDungeonLeave(identity, active->battleId))
        {
            callback(PartyOpResult{kPartyLocalRejected, "正在退出副本，请稍候"});
            return;
        }
        leavingBattleId = active->battleId;
    }
    PB::Game::PartyLeaveReq req;
    this->call(req, [this, identity, leavingBattleId, cb = std::move(callback)](const PB::Game::PartyLeaveResp* resp,
                                                               std::string_view error) mutable {
        if (!session().matches(identity))
        {
            AXLOGW("PartyClient: leaveParty response dropped after identity change");
            return;
        }
        if (!resp)
        {
            AXLOGW("PartyClient: leaveParty transport failed: {}", error);
            session().cancelDungeonLeave(identity, leavingBattleId);
            cb(PartyOpResult{kPartyLocalRejected, kTransportText});
            return;
        }
        if (resp->code() != 0)
            session().cancelDungeonLeave(identity, leavingBattleId);
        // 受理即回执；成员余量与队长继任由后续 PartyStatePush（墓碑/新快照）权威下发。
        cb(serverPartyResult(resp->code(), resp->message()));
    });
}

bool PartyClient::canKickOfflineMember(PartyPlayerId target) const noexcept
{
    const auto* model = AppContext::get().gameSession();
    return model && model->party.matches(model->party.identity()) &&
           partyCanKickOffline(model->party.state(), model->party.identity().playerId, target);
}

void PartyClient::kickOfflineMember(PartyPlayerId target, OpCallback callback)
{
    if (!sessionActive() || !canKickOfflineMember(target))
    {
        callback(PartyOpResult{kPartyLocalRejected, "只能移除离线队员"});
        return;
    }
    const auto identity = session().identity();
    const auto partyId = session().state().partyId;
    PB::Game::PartyKickReq request;
    request.set_target_player_id(target.value);
    this->call(request, [this, identity, partyId, callback = std::move(callback)](const PB::Game::PartyKickResp* response,
                                                                         std::string_view error) mutable {
        if (!session().matches(identity))
            return;
        if (!response)
        {
            AXLOGW("PartyClient: kickOfflineMember transport failed: {}", error);
            callback(PartyOpResult{kPartyLocalRejected, kTransportText});
            return;
        }
        if (response->code() == 0 && response->has_party() && session().state().partyId == partyId)
        {
            PartyStateError error = PartyStateError::None;
            auto state = partyStateFromInfo(response->party());
            if (!state || state->partyId != partyId || !session().receiveState(identity, std::move(*state), error))
                AXLOGW("PartyClient: kick accepted but snapshot rejected (party={}, error={})", partyId.value,
                       static_cast<int>(error));
        }
        callback(serverPartyResult(response->code(), response->message()));
    });
}

void PartyClient::requestJoin(PartyId partyId, OpCallback callback)
{
    if (!sessionActive())
    {
        callback(PartyOpResult{kPartyLocalRejected, kNoSessionText});
        return;
    }
    const PartySessionIdentity identity = session().identity();
    PB::Game::PartyJoinReq req;
    const auto action = session().beginJoin(identity, partyId);
    if (action == 0)
    {
        callback(PartyOpResult{kPartyLocalRejected, "请刷新队伍信息后重试"});
        return;
    }
    req.set_party_id(partyId.value);
    this->call(req, [this, identity, action, cb = std::move(callback)](const PB::Game::PartyJoinResp* resp,
                                                                         std::string_view error) mutable {
        if (!session().matches(identity))
        {
            AXLOGW("PartyClient: requestJoin response dropped after identity change");
            return;
        }
        if (!resp)
        {
            AXLOGW("PartyClient: requestJoin transport failed: {}", error);
            session().acknowledgeAction(identity, action, 0, 0);
            cb(PartyOpResult{kPartyLocalRejected, kTransportText});
            return;
        }
        const auto early = session().acknowledgeAction(identity, action, resp->code() == 0 ? resp->request_id() : 0,
                                                       resp->remaining_ms());
        cb(serverPartyResult(resp->code(), resp->message()));
        if (early)
            ingestActionResult(*early);
    });
}

void PartyClient::invitePlayer(PartyPlayerId target, OpCallback callback)
{
    if (!sessionActive())
    {
        callback(PartyOpResult{kPartyLocalRejected, kNoSessionText});
        return;
    }
    const PartySessionIdentity identity = session().identity();
    PB::Game::PartyInviteReq req;
    const auto action = session().beginInvitation(identity, target);
    if (action == 0)
    {
        callback(PartyOpResult{kPartyLocalRejected, "当前无法邀请该玩家"});
        return;
    }
    req.set_target_player_id(target.value);
    this->call(req, [this, identity, action, cb = std::move(callback)](const PB::Game::PartyInviteResp* resp,
                                                                std::string_view error) mutable {
        if (!session().matches(identity))
        {
            AXLOGW("PartyClient: invitePlayer response dropped after identity change");
            return;
        }
        if (!resp)
        {
            AXLOGW("PartyClient: invitePlayer transport failed: {}", error);
            session().acknowledgeAction(identity, action, 0, 0);
            cb(PartyOpResult{kPartyLocalRejected, kTransportText});
            return;
        }
        const auto early = session().acknowledgeAction(identity, action,
            resp->code() == 0 ? resp->invitation_id() : 0, resp->remaining_ms());
        cb(serverPartyResult(resp->code(), resp->message()));
        if (early)
            ingestActionResult(*early);
    });
}

void PartyClient::respondInvitation(const PartyInvitation& invitation, bool accept, OpCallback callback)
{
    if (!sessionActive())
    {
        callback(PartyOpResult{kPartyLocalRejected, kNoSessionText});
        return;
    }
    if (session().dungeonParticipation() || session().state().inDungeon)
    {
        callback(PartyOpResult{kPartyLocalRejected, "副本进行中，无法加入队伍"});
        return;
    }
    const PartySessionIdentity identity = session().identity();
    PB::Game::PartyRespondReq req;
    req.set_from_player_id(invitation.inviterPlayerId.value);
    req.set_accept(accept ? 1 : 0);
    req.set_party_id(invitation.partyId.value);
    req.set_invitation_id(invitation.invitationId);
    this->call(req, [this, identity, invitationId = invitation.invitationId, accept,
                     cb = std::move(callback)](const PB::Game::PartyRespondResp* resp, std::string_view error) mutable {
        if (!session().matches(identity))
        {
            AXLOGW("PartyClient: respondInvitation response dropped after identity change");
            return;
        }
        if (!resp)
        {
            AXLOGW("PartyClient: respondInvitation transport failed: {}", error);
            cb(PartyOpResult{kPartyLocalRejected, kTransportText});
            return;
        }
        if (resp->code() == 0)
        {
            if (accept)
            {
                // 接受成功即携带全量快照；墓碑/被拒由服务端推送另行纠正。
                PartyStateError stateError = PartyStateError::None;
                auto state = partyStateFromRespond(*resp);
                if (!state || !session().receiveState(identity, std::move(*state), stateError))
                    AXLOGW("PartyClient: invitation accept but snapshot rejected (party={}, error={})",
                           resp->party_id(), static_cast<int>(stateError));
            }
            // 受理后本地邀请即作废，不再重复弹窗。
            session().dismissInvitation(identity, invitationId);
        }
        cb(serverPartyResult(resp->code(), resp->message()));
    });
}

void PartyClient::dismissInvitation(std::uint64_t invitationId)
{
    session().dismissInvitation(session().identity(), invitationId);
}

void PartyClient::transferCaptain(PartyPlayerId target, OpCallback callback)
{
    if (!sessionActive())
    {
        callback(PartyOpResult{kPartyLocalRejected, kNoSessionText});
        return;
    }
    const auto& state = session().state();
    if (state.inDungeon || !partyOnlineCaptain(state, session().identity().playerId) ||
        target == session().identity().playerId ||
        std::none_of(state.members.begin(), state.members.end(), [target](const auto& member) {
            return member.playerId == target && member.online;
        }))
    {
        callback(PartyOpResult{kPartyLocalRejected, "当前无法转让队长"});
        return;
    }
    const PartySessionIdentity identity = session().identity();
    PB::Game::PartyTransferCaptainReq req;
    req.set_target_player_id(target.value);
    this->call(req, [this, identity, cb = std::move(callback)](const PB::Game::PartyTransferCaptainResp* resp,
                                                               std::string_view error) mutable {
        if (!session().matches(identity))
        {
            AXLOGW("PartyClient: transferCaptain response dropped after identity change");
            return;
        }
        if (!resp)
        {
            AXLOGW("PartyClient: transferCaptain transport failed: {}", error);
            cb(PartyOpResult{kPartyLocalRejected, kTransportText});
            return;
        }
        if (resp->code() == 0 && resp->has_party())
        {
            PartyStateError stateError = PartyStateError::None;
            auto state = partyStateFromInfo(resp->party());
            if (!state || !session().receiveState(identity, std::move(*state), stateError))
                AXLOGW("PartyClient: transfer accepted but snapshot rejected (party={}, error={})",
                       resp->party().party_id(), static_cast<int>(stateError));
        }
        cb(serverPartyResult(resp->code(), resp->message()));
    });
}

void PartyClient::approveJoinRequest(const PartyJoinRequest& request, bool approve, OpCallback callback)
{
    if (!sessionActive())
    {
        callback(PartyOpResult{kPartyLocalRejected, kNoSessionText});
        return;
    }
    if (session().dungeonParticipation() || !partyCanRecruit(session().state(), session().identity().playerId))
    {
        callback(PartyOpResult{kPartyLocalRejected, "当前无法处理入队申请"});
        return;
    }
    const PartySessionIdentity identity = session().identity();
    PB::Game::PartyJoinRespondReq req;
    req.set_party_id(request.partyId.value);
    req.set_requester_player_id(request.applicant.playerId.value);
    req.set_accept(approve ? 1 : 0);
    req.set_request_id(request.requestId);
    this->call(req, [this, identity, cb = std::move(callback)](const PB::Game::PartyJoinRespondResp* resp,
                                                               std::string_view error) mutable {
        if (!session().matches(identity))
        {
            AXLOGW("PartyClient: approveJoinRequest response dropped after identity change");
            return;
        }
        if (!resp)
        {
            AXLOGW("PartyClient: approveJoinRequest transport failed: {}", error);
            cb(PartyOpResult{kPartyLocalRejected, kTransportText});
            return;
        }
        if (resp->code() == 0)
        {
            // 审批回执按编号移除队列项；批准后的成员变更以回执快照/后续推送为准。
            session().resolveJoinRequest(identity, resp->request_id());
            if (resp->has_party())
            {
                PartyStateError stateError = PartyStateError::None;
                auto state = partyStateFromInfo(resp->party());
                if (!state || !session().receiveState(identity, std::move(*state), stateError))
                    AXLOGW("PartyClient: approval accepted but snapshot rejected (party={}, error={})",
                           resp->party().party_id(), static_cast<int>(stateError));
            }
        }
        cb(serverPartyResult(resp->code(), resp->message()));
    });
}

void PartyClient::startDungeon(std::int32_t copyId, std::int32_t roomId, OpCallback callback)
{
    if (!sessionActive())
    {
        callback(PartyOpResult{kPartyLocalRejected, kNoSessionText});
        return;
    }
    if (copyId <= 0 || roomId <= 0)
    {
        callback(PartyOpResult{kPartyLocalRejected, "副本信息无效"});
        return;
    }
    if (!canStartDungeon())
    {
        callback(PartyOpResult{kPartyLocalRejected, dungeonStartState() == PartyDungeonStartState::Idle
                                                       ? "请先完成当前副本返城" : "请勿重复请求组队副本"});
        return;
    }
    auto& party = session();
    const auto identity = party.identity();
    const auto token = party.beginDungeonStart(identity, copyId, roomId);
    if (!token.value)
    {
        callback(PartyOpResult{kPartyLocalRejected, "当前无法开始组队副本"});
        return;
    }
    PB::Game::PartyEnterDungeonReq req;
    req.set_copy_id(copyId);
    req.set_room_id(roomId);
    const auto requestId = this->call(req, [this, identity, token, cb = callback](
                                               const PB::Game::PartyEnterDungeonResp* resp, std::string_view error) {
        onDungeonStartResponse(identity, token, cb, resp, error);
    });
    if (requestId == 0)
        onDungeonStartResponse(identity, token, callback, nullptr, net::NET_ERR_SERIALIZE_FAILED);
}

void PartyClient::onDungeonStartResponse(PartySessionIdentity identity, PartyDungeonRequestToken token,
                                         const OpCallback& callback,
                                         const PB::Game::PartyEnterDungeonResp* response, std::string_view error)
{
    PartyDungeonStartReply reply;
    reply.kind = !response && error == net::NET_ERR_SERIALIZE_FAILED
                     ? PartyDungeonReplyKind::NotSent
                     : (response ? PartyDungeonReplyKind::Response : PartyDungeonReplyKind::Unknown);
    if (response)
    {
        reply.code = response->code();
        reply.copyId = response->copy_id();
        reply.roomId = response->room_id();
        reply.battleId = response->battle_id();
        reply.runId = response->party_dungeon_id();
    }
    const auto disposition = session().receiveDungeonStartReply(identity, token, reply);
    switch (disposition)
    {
    case PartyDungeonReplyDisposition::Ignored:
        return;
    case PartyDungeonReplyDisposition::Rejected:
        if (response)
            callback(serverPartyResult(response->code(), response->message()));
        else
            callback(PartyOpResult{kPartyLocalRejected, kTransportText});
        return;
    case PartyDungeonReplyDisposition::Accepted:
        callback(serverPartyResult(response->code(), response->message()));
        return;
    case PartyDungeonReplyDisposition::Unknown:
        AXLOGW("PartyClient: dungeon request outcome unknown (error={})", error);
        callback(PartyOpResult{kPartyLocalRejected, "组队副本请求结果待确认"});
        return;
    }
}

PartyDungeonStartState PartyClient::dungeonStartState() const noexcept
{
    return session().dungeonStartState();
}

bool PartyClient::canStartDungeon() const noexcept
{
    const auto* model = AppContext::get().gameSession();
    return model && model->party.canStartDungeon();
}

void PartyClient::listParties(BrowseCallback callback)
{
    if (!sessionActive())
    {
        callback(false, {});
        return;
    }
    const PartySessionIdentity identity = session().identity();
    PB::Game::PartyBrowseReq req;
    this->call(req, [this, identity, cb = std::move(callback)](const PB::Game::PartyBrowseResp* resp,
                                                                std::string_view error) mutable {
        if (!session().matches(identity))
        {
            AXLOGW("PartyClient: listParties response dropped after identity change");
            return;
        }
        if (!resp || resp->code() != 0)
        {
            AXLOGW("PartyClient: listParties failed: {}", resp ? resp->message() : error);
            cb(false, {});
            return;
        }
        std::vector<PartySummary> summaries;
        summaries.reserve(static_cast<std::size_t>(resp->parties_size()));
        for (const auto& party : resp->parties())
            if (auto summary = summaryFromProto(party))
            {
                session().rememberLeader(identity, summary->partyId, summary->leaderPlayerId);
                summaries.push_back(std::move(*summary));
            }
        cb(true, std::move(summaries));
    });
}

void PartyClient::inspectParty(PartyId partyId, InspectCallback callback)
{
    if (!sessionActive())
    {
        callback(false, std::nullopt);
        return;
    }
    const PartySessionIdentity identity = session().identity();
    PB::Game::PartyInspectReq req;
    req.set_party_id(partyId.value);
    this->call(req, [this, identity, cb = std::move(callback)](const PB::Game::PartyInspectResp* resp,
                                                               std::string_view error) mutable {
        if (!session().matches(identity))
        {
            AXLOGW("PartyClient: inspectParty response dropped after identity change");
            return;
        }
        if (!resp || resp->code() != 0 || !resp->has_party())
        {
            AXLOGW("PartyClient: inspectParty failed: {}", resp ? resp->message() : error);
            cb(false, std::nullopt);
            return;
        }
        auto state = partyStateFromInfo(resp->party());
        if (state)
            session().rememberLeader(identity, state->partyId, state->leaderPlayerId);
        cb(true, std::move(state));
    });
}

void PartyClient::listEligiblePlayers(EligibleCallback callback)
{
    if (!sessionActive())
    {
        callback(false, {});
        return;
    }
    const PartySessionIdentity identity = session().identity();
    PB::Game::PartyNearbyReq req;
    this->call(req, [this, identity, cb = std::move(callback)](const PB::Game::PartyNearbyResp* resp,
                                                                std::string_view error) mutable {
        if (!session().matches(identity))
        {
            AXLOGW("PartyClient: listEligiblePlayers response dropped after identity change");
            return;
        }
        if (!resp || resp->code() != 0)
        {
            AXLOGW("PartyClient: listEligiblePlayers failed: {}", resp ? resp->message() : error);
            cb(false, {});
            return;
        }
        std::vector<PartyEligiblePlayer> players;
        players.reserve(static_cast<std::size_t>(resp->players_size()));
        for (const auto& player : resp->players())
            if (auto eligible = eligibleFromMember(player))
                players.push_back(std::move(*eligible));
        cb(true, std::move(players));
    });
}

}  // namespace gameui
