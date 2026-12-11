#include "ui/party/PartyClient.h"

#include "AppContext.h"
#include "model/GameSessionModel.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/MapTables.h"
#include "ui/battle/BattleBootParams.h"
#include "ui/battle/LocalRoleUtils.h"
#include "ui/core/ScreenManager.h"
#include "ui/screens/GameScreen.h"
#include "ui/screens/TownScreen.h"
#include "ui/widgets/common/MessageDialog.h"

#include <net/client_game.pb.h>
#include <net/client_battle.pb.h>

#include <fmt/format.h>

#include <algorithm>
#include <limits>
#include <utility>

namespace gameui
{

// 待应用的返城参数盒：完整类型只在实现内可见。
struct PartyClient::PendingTownReturn
{
    PartySessionIdentity identity;
    std::uint32_t battleId = 0;
    TownBootParams boot;
    // 尚未入战就收到返城时，由 PartyClient 投递，不等待不存在的 GameScreen。
    bool deliverFromClient = false;
    std::uint64_t partyDungeonId = 0;
    std::int32_t copyId = 0;
    // 建房失败的回滚没有 1423，只能在当前城镇证明入场编号更新后登记关闭。
    bool preStartRestore = false;
    bool ledgerAccepted = false;
};

struct PartyClient::PendingDungeonLaunch
{
    PartySessionIdentity identity;
    NetBattleParams params;
    // 只比较指针身份，不解引用；ScreenManager 拥有已排队的界面。
    GameScreen* queuedScreen = nullptr;
};

namespace
{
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

PartyClient::~PartyClient() = default;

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

void PartyClient::discardStalePending()
{
    if (m_pendingLaunch && !session().matches(m_pendingLaunch->identity))
        m_pendingLaunch.reset();
    if (m_pendingReturn && !session().matches(m_pendingReturn->identity))
        m_pendingReturn.reset();
}

void PartyClient::update()
{
    discardStalePending();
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
    // ScreenManager 已挂载入战界面后，普通返城继续由 GameScreen 消费。
    if (m_pendingLaunch && m_pendingLaunch->queuedScreen &&
        manager->getCurrentScreen() == m_pendingLaunch->queuedScreen)
        m_pendingLaunch.reset();
    if (manager->isLoading())
        return;
    if (m_pendingReturn && m_pendingReturn->deliverFromClient)
    {
        auto* town = dynamic_cast<TownScreen*>(manager->getCurrentScreen());
        if (m_pendingReturn->preStartRestore && !town)
        {
            AXLOGW("PartyClient: pre-start town restore dropped outside TownScreen (battle={})", m_pendingReturn->battleId);
            if (!m_pendingReturn->ledgerAccepted)
            {
                auto& ledger = session().dungeonLedger();
                const auto& pending = *m_pendingReturn;
                if (ledger.tryStart(pending.battleId, pending.partyDungeonId, pending.copyId))
                    session().acceptDungeonReturn(pending.identity, pending.battleId, pending.partyDungeonId, pending.copyId);
            }
            m_pendingReturn.reset();
            return;
        }
        if (town)
        {
            if (!town->isActive())
                return;
            const auto newer = town->acceptsNewerServerEnter(m_pendingReturn->boot.serverReturn->enterId);
            if (!newer)
            {
                AXLOGW("PartyClient: active TownScreen has no enter authority for retained restore (battle={})",
                       m_pendingReturn->battleId);
                if (!m_pendingReturn->ledgerAccepted)
                {
                    auto& ledger = session().dungeonLedger();
                    const auto& pending = *m_pendingReturn;
                    if (ledger.tryStart(pending.battleId, pending.partyDungeonId, pending.copyId))
                        session().acceptDungeonReturn(pending.identity, pending.battleId, pending.partyDungeonId, pending.copyId);
                }
                m_pendingReturn.reset();
                return;
            }
            if (!*newer)
            {
                AXLOGI("PartyClient: stale town restore ignored (battle={})", m_pendingReturn->battleId);
                if (!m_pendingReturn->ledgerAccepted)
                {
                    auto& ledger = session().dungeonLedger();
                    const auto& pending = *m_pendingReturn;
                    if (ledger.tryStart(pending.battleId, pending.partyDungeonId, pending.copyId))
                        session().acceptDungeonReturn(pending.identity, pending.battleId, pending.partyDungeonId, pending.copyId);
                }
                m_pendingReturn.reset();
                return;
            }
        }
        if (!m_pendingReturn->ledgerAccepted)
        {
            auto& ledger = session().dungeonLedger();
            const auto& pending = *m_pendingReturn;
            if ((pending.preStartRestore && !ledger.tryStart(pending.battleId, pending.partyDungeonId, pending.copyId)) ||
                !session().acceptDungeonReturn(pending.identity, pending.battleId, pending.partyDungeonId, pending.copyId))
            {
                AXLOGW("PartyClient: retained town restore correlation rejected (battle={})", pending.battleId);
                m_pendingReturn.reset();
                return;
            }
            m_pendingReturn->ledgerAccepted = true;
        }
        if (manager->switchScreen<TownScreen>(m_pendingReturn->boot))
            m_pendingReturn.reset();
        return;
    }
    // 普通战斗返城先由 GameScreen 消费；下一次副本可保留但不能抢过这次返城。
    if (m_pendingReturn)
        return;
    if (!m_pendingLaunch || m_pendingLaunch->queuedScreen)
        return;
    const auto& params = m_pendingLaunch->params;
    AXLOGI("PartyClient: delivering retained party dungeon (battle={}, copy={}, partyRun={})",
           params.battleId, params.copyId, params.partyDungeonId);
    m_pendingLaunch->queuedScreen = manager->switchScreen<GameScreen>(params);
    if (m_pendingLaunch->queuedScreen)
    {
        manager->flushPendingScreens();
        if (manager->getCurrentScreen() == m_pendingLaunch->queuedScreen)
            m_pendingLaunch.reset();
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
    discardStalePending();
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
    // 先完整校验（含职业解析），全部通过才登记簿记；非法推送不占用启动名额。
    auto params = buildPartyDungeonParams(*launch);
    if (!params)
    {
        AXLOGE("PartyClient: refusing party dungeon with unusable roster (battle={})", launch->battleId);
        return;
    }
    // 已受理的运行归当前投递项所有；重复或冲突推送不得替换它。
    if (m_pendingLaunch || m_pendingReturn)
    {
        AXLOGI("PartyClient: dungeon start ignored while a transition is retained (battle={})", launch->battleId);
        return;
    }
    if (!session().startDungeon(session().identity(), launch->battleId, launch->partyDungeonId, launch->copyId))
    {
        AXLOGI("PartyClient: duplicate party dungeon start ignored (battle={})", launch->battleId);
        return;
    }
    AXLOGI("PartyClient: retaining party dungeon (battle={}, room={}, copy={}, partyRun={}, roster={})",
            launch->battleId, launch->roomId, launch->copyId, launch->partyDungeonId, params->players.size());
    auto pending = std::make_unique<PendingDungeonLaunch>();
    pending->identity = session().identity();
    pending->params = std::move(*params);
    m_pendingLaunch = std::move(pending);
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
    discardStalePending();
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
    // 一个待投递返城拥有其快照；重复或冲突消息不得替换它。
    if (m_pendingReturn)
    {
        AXLOGI("PartyClient: dungeon return ignored while a return is retained (battle={})", push.battle_id());
        return;
    }
    PendingTownReturn pending;
    pending.identity = session().identity();
    pending.battleId = push.battle_id();
    pending.partyDungeonId = push.party_dungeon_id();
    pending.copyId = push.copy_id();
    auto& ledger = session().dungeonLedger();
    if (m_pendingLaunch && m_pendingLaunch->params.battleId == push.battle_id())
    {
        const auto& launch = m_pendingLaunch->params;
        if (launch.battleId != push.battle_id() || launch.partyDungeonId != push.party_dungeon_id() ||
            launch.copyId != push.copy_id())
        {
            AXLOGW("PartyClient: return mismatches retained launch (battle={})", push.battle_id());
            return;
        }
        // 返城优先于仍在等待投递的入战；不能在加载结束后启动已结束的 battle。
        pending.deliverFromClient = true;
        m_pendingLaunch.reset();
    }
    else if (ledger.started(push.battle_id()))
    {
        // 已知 battle 绝不能进入未建房回滚路径，错配或已返城一律拒收。
        if (!session().acceptDungeonReturn(session().identity(), push.battle_id(), push.party_dungeon_id(), push.copy_id()))
        {
            AXLOGW("PartyClient: PartyDungeonReturnPush correlation rejected (battle={})", push.battle_id());
            return;
        }
        pending.ledgerAccepted = true;
        auto* manager = AppContext::get().screenManager();
        pending.deliverFromClient = !manager ||
            dynamic_cast<GameScreen*>(manager->getCurrentScreen()) == nullptr;
    }
    else
    {
        auto* manager = AppContext::get().screenManager();
        if (m_pendingLaunch || !manager || !dynamic_cast<TownScreen*>(manager->getCurrentScreen()))
        {
            AXLOGW("PartyClient: unknown battle return rejected outside TownScreen (battle={})", push.battle_id());
            return;
        }
        pending.preStartRestore = true;
        pending.deliverFromClient = true;
    }
    // 服务端已代办城镇入场：只携带权威场景切回，客户端不再发 EnterSceneReq。
    pending.boot.townId = static_cast<std::int32_t>(push.scene().map_id());
    pending.boot.serverReturn = TownServerReturn{push.enter_id(), push.scene(),
                                                 std::vector<PB::Types::TownPlayerInfo>(push.players().begin(),
                                                                                        push.players().end())};
    m_pendingReturn = std::make_unique<PendingTownReturn>(std::move(pending));
    AXLOGI("PartyClient: dungeon return accepted (battle={}, town={}, enterId={}, players={})", push.battle_id(),
           push.scene().map_id(), push.enter_id(), push.players_size());
    // 若入战刚排队但还没挂载，覆盖该排队项；正在加载时由全局 update 延后投递。
    if (m_pendingReturn->deliverFromClient)
        update();
}

std::optional<TownBootParams> PartyClient::takeDungeonReturnBoot(std::uint32_t battleId)
{
    if (!m_pendingReturn || m_pendingReturn->battleId != battleId || m_pendingReturn->deliverFromClient)
        return std::nullopt;
    // 换号/换角色后旧返城参数作废。
    if (!session().matches(m_pendingReturn->identity))
    {
        AXLOGW("PartyClient: dungeon return dropped after identity change (battle={})", battleId);
        m_pendingReturn.reset();
        return std::nullopt;
    }
    auto boot = std::move(m_pendingReturn->boot);
    m_pendingReturn.reset();
    return boot;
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
    if (!canStartDungeon() || session().dungeonParticipation() || m_pendingLaunch || m_pendingReturn)
    {
        callback(PartyOpResult{kPartyLocalRejected, "请先完成当前副本返城"});
        return;
    }
    const PartySessionIdentity identity = session().identity();
    PB::Game::PartyEnterDungeonReq req;
    req.set_copy_id(copyId);
    req.set_room_id(roomId);
    this->call(req, [this, identity, cb = std::move(callback)](const PB::Game::PartyEnterDungeonResp* resp,
                                                               std::string_view error) mutable {
        if (!session().matches(identity))
        {
            AXLOGW("PartyClient: startDungeon response dropped after identity change");
            return;
        }
        if (!resp)
        {
            AXLOGW("PartyClient: startDungeon transport failed: {}", error);
            cb(PartyOpResult{kPartyLocalRejected, kTransportText});
            return;
        }
        if (resp->code() == 0)
        {
            // 队长的 1343 只是受理回执：队长与成员一致经 1423 统一进战，本地不自行组局。
            AXLOGI("PartyClient: party dungeon accepted (copy={}, battle={}, partyRun={})", resp->copy_id(),
                   resp->battle_id(), resp->party_dungeon_id());
        }
        cb(serverPartyResult(resp->code(), resp->message()));
    });
}

bool PartyClient::canStartDungeon() const noexcept
{
    const auto* model = AppContext::get().gameSession();
    if (!model || !model->party.matches(model->party.identity()))
        return false;
    const auto& state = model->party.state();
    return !model->party.dungeonParticipation() && !m_pendingLaunch && !m_pendingReturn &&
           partyCanStartDungeon(state, model->party.identity().playerId);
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
