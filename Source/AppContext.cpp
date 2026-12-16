#include "AppContext.h"
#include "core/audio/AudioManager.h"
#include "ui/core/FGUIPackageManager.h"
#include "ui/widgets/login/ConnectionFeedback.h"
#include "ui/battle/BattleBootParams.h"
#include "ui/battle/LocalRoleUtils.h"
#include "ui/screens/CharacterLobbyScreen.h"
#include "ui/screens/GameScreen.h"
#include "ui/screens/LoginScreen.h"
#include "ui/screens/TownScreen.h"
#include "net/client_game.pb.h"
#include "net/NetErr.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/render/spine/SpineSkeletonCache.h"
#include "core/event/EventDispatcher.h"
#include "ui/progress/ArtifactSave.h"
#include "ui/progress/FashionSave.h"
#include "ui/party/PartyClient.h"
#include "ui/widgets/weapon/WeaponLocalState.h"
#include "ui/widgets/skill/SkillLocalState.h"
#include "ui/widgets/pet/PetLocalState.h"
#include <algorithm>
#include <cmath>
#include <utility>

using namespace fairygui;

namespace
{
constexpr const char* kDefaultServerHost = "alist.argc.online";
constexpr int kDefaultServerPort         = 17000;

template<class Response, class Request, class Callback>
void sendSessionRequest(net::NetClient& client, void* owner, const Request& request, Callback callback)
{
    const auto bytes = request.SerializeAsString();
    client.request(static_cast<uint16_t>(Request::Id), bytes.data(), bytes.size(),
                   [callback = std::move(callback)](bool success, uint16_t id, std::string_view payload) mutable {
        Response response;
        const bool valid = success && id == static_cast<uint16_t>(Response::Id) &&
                           response.ParseFromArray(payload.data(), static_cast<int>(payload.size()));
        callback(valid ? &response : nullptr, success ? std::string_view{} : payload);
    }, owner);
}

std::unique_ptr<gameui::NetBattleParams> resolveRejoin(const PB::Game::BattleRejoinInfo& info,
                                                     gameui::PartySessionIdentity selected)
{
    if (!info.battle_id() || info.room_id() <= 0 || info.class_ids_size() != 2)
        return {};
    const auto* room = mugen::conf::Config::instance().find<mugen::conf::RoomConfig>(info.room_id());
    if (!room || room->mapKey.empty())
        return {};
    const auto layer = room->mapKey.ends_with(".layer") ? room->mapKey : "/mugen/map/" + room->mapKey + ".layer";
    if (!ax::FileUtils::getInstance()->isFileExist(layer))
        return {};
    auto params = std::make_unique<gameui::NetBattleParams>();
    params->battleId = info.battle_id();
    params->roomId = info.room_id();
    // 职业按槽位顺序预热，实际装配取自战斗开始推送。
    for (const auto classId : info.class_ids())
    {
        auto setup = gameui::resolveClassPlayerSetup(classId);
        if (!setup)
            return {};
        params->players.push_back(std::move(*setup));
    }
    params->rejoinIdentity = selected;
    return params;
}

// 与 AppContext 生命周期相同的常驻 FairyGUI 包，按顺序加载，按逆序卸载。
// 同步加载只读取包描述文件，里面的图集/字体等到真正用到时才会加载解码。
const std::vector<std::string> kResidentPackages = {
    "UI/Res_Backgrounds",
    "UI/Res_GeneralIcons",
    "UI/Common_Base",
};
}  // namespace

static AppContext* s_instance = nullptr;

AppContext& AppContext::get()
{
    AXASSERT(s_instance, "AppContext not created yet");
    return *s_instance;
}

std::unique_ptr<ResidentResources> ResidentResources::acquire()
{
    if (!gameui::FGUIPackageManager::getInstance().load(kResidentPackages))
        return {};

    fairygui::UIConfig::defaultFont = "font-normal";
    fairygui::UIConfig::buttonSound = "ui://Common_Base/ui_click1";
    fairygui::UIConfig::registerFont("font-normal", "fonts/font-normal.ttf");
    fairygui::UIConfig::registerFont("font-title", "fonts/font-title.ttf");
    fairygui::UIConfig::registerFont("fangzhengzhunyuan_GBK", "fonts/fangzhengzhunyuan_GBK.TTF");
    return std::unique_ptr<ResidentResources>(new ResidentResources());
}

ResidentResources::~ResidentResources()
{
    // 预热也持有图标包。先取消任务并归还预热引用，再按依赖逆序卸载。
    m_loader.reset();
    gameui::FGUIPackageManager::getInstance().unload({kResidentPackages.rbegin(), kResidentPackages.rend()});
}

bool AppContext::create(std::unique_ptr<ResidentResources> resources)
{
    if (s_instance || !resources)
    {
        AXLOGE("AppContext: duplicate creation or missing resident packages");
        return false;
    }
    fairygui::UIConfig::onMusicCallback = [](const std::string& path, float volumnScale) {
        game::AudioManager::getInstance()->playUISFX(path, volumnScale);
    };

    s_instance = new AppContext();
    s_instance->m_resources = std::move(resources);
    // 网络代理在构造时经 AppContext::get() 注册收包监听。
    s_instance->m_fashionSave = std::make_unique<gameui::FashionSave>();
    s_instance->m_artifactSave = std::make_unique<gameui::ArtifactSave>();
    s_instance->m_partyClient = std::make_unique<gameui::PartyClient>();
    s_instance->m_weaponLocalState = std::make_unique<gameui::WeaponLocalState>();
    s_instance->m_skillLocalState = std::make_unique<gameui::SkillLocalState>();
    s_instance->m_petLocalState = std::make_unique<gameui::PetLocalState>();
    return true;
}

bool AppContext::exists()
{
    return s_instance != nullptr;
}

void AppContext::destroy()
{
    if (!s_instance || !s_instance->m_lifetime)
        return;

    // 释放请求和结清保存都可能重入 destroy 或返回登录，先关闭会话入口。
    s_instance->m_lifetime.reset();
    s_instance->m_phase = ConnectionPhase::Resetting;
    ++s_instance->m_requestEpoch;
    ++s_instance->m_connectionEpoch;
    auto& client = *s_instance->m_netClient;
    client.unlistenRecv("AppContext");
    client.setOnDisconnect({});
    client.setOnServiceStatusChange({});
    {
        [[maybe_unused]] auto cancelled = std::exchange(s_instance->m_completion, {});
        client.invalidateSession();
    }
    s_instance->m_artifactSave->resetSession();
    s_instance->m_fashionSave->resetSession();
    s_instance->m_weaponLocalState->resetSession();
    s_instance->m_skillLocalState->resetSession();
    s_instance->m_petLocalState->resetSession();
    s_instance->m_artifactSave->detach();
    s_instance->m_fashionSave->detach();
    s_instance->m_feedback.reset();
    s_instance->m_partyClient->detach();
    // 页面离场仍可查询会话和常驻包。先拆界面树，再释放资源和各服务。
    s_instance->m_screenManager.reset();
    // 本地状态内部的网络代理须在上下文和网络客户端仍有效时退订。
    s_instance->m_petLocalState.reset();
    s_instance->m_skillLocalState.reset();
    s_instance->m_weaponLocalState.reset();
    s_instance->m_resources.reset();
    UIConfig::onMusicCallback = nullptr;
    delete s_instance;
    s_instance = nullptr;

    mugen::SpineSkeletonCache::destroy();
    mugen::AvatarAssetCache::destroy();
}

AppContext::AppContext()
{
    m_netClient   = std::make_unique<net::NetClient>(1);
    m_feedback    = std::make_unique<gameui::ConnectionFeedback>();
    m_gameSession = std::make_unique<game::model::GameSessionModel>();
    m_eventDispatcher  = std::make_unique<game::EventDispatcher>();
}

AppContext::~AppContext() = default;

void AppContext::init(ax::Scene* scene)
{
    if (m_screenManager)
        return;
    m_screenManager = std::make_unique<gameui::ScreenManager>();
    m_screenManager->init(scene);

    m_netClient->setOnDisconnect([this] { onDisconnected(); });
    m_netClient->listenRecv([this](uint8_t cmd, uint16_t id, int32_t serial, std::string_view) {
        if (cmd == net::CMD_BUSINESS && serial == 0 && id == static_cast<uint16_t>(PB::Game::AccountKickedPush::Id))
            stopWithNotice("账号已下线，请重新登录");
    }, "AppContext");
    m_netClient->setOnServiceStatusChange([this] {
        // 认证前的增量不代表全量快照，不能据此判定维护。
        if (gatewayAuthenticated() && !m_netClient->hasOnlineService(0))
            stopWithNotice("服务器维护中，请稍后重新登录");
    });
}

bool AppContext::retryBudgetActive() const
{
    return m_phase == ConnectionPhase::WaitingRetry || m_phase == ConnectionPhase::Connecting ||
           m_phase == ConnectionPhase::Authenticating || m_phase == ConnectionPhase::Recovering;
}

void AppContext::update(float delta)
{
    const std::weak_ptr alive = m_lifetime;
    // 同帧的组队入场和返城须赶在普通页面导航提交前参与仲裁。
    m_partyClient->update();
    if (alive.expired())
        return;
    m_screenManager->update(delta);
    if (alive.expired())
        return;
    checkNavigation();
    if (alive.expired())
        return;
    if ((m_phase == ConnectionPhase::Ready || m_phase == ConnectionPhase::Recovering) && !gatewayAuthenticated())
        onDisconnected();
    if (alive.expired() || !retryBudgetActive())
        return;
    // 包含连接、网关认证和恢复请求在内，累计 15 秒后交由玩家选择。
    m_reconnectElapsed += delta;
    if (m_reconnectElapsed >= m_reconnectTimeout)
    {
        showRetry();
        return;
    }
    if (m_phase == ConnectionPhase::WaitingRetry)
    {
        m_reconnectTimer += delta;
        if (m_reconnectTimer >= m_reconnectInterval)
            startConnect();
        else
            updateRetryCountdown();
    }
}

void AppContext::updateRetryCountdown()
{
    // 最后一轮等待可能先到达累计超时，倒计时只显示到下一次状态切换。
    const float remaining = std::min(m_reconnectInterval - m_reconnectTimer, m_reconnectTimeout - m_reconnectElapsed);
    const int seconds = static_cast<int>(std::ceil(remaining));
    if (seconds == m_displayedRetrySeconds)
        return;
    m_displayedRetrySeconds = seconds;
    m_feedback->showRetryCountdown(seconds);
}

bool AppContext::clearSession()
{
    const std::weak_ptr alive = m_lifetime;
    const auto epoch = ++m_requestEpoch;
    m_entryReady = false;
    m_rejoin.reset();
    // 先撤下旧回调，待页面和组队都失效后再释放其捕获对象，析构也可能重入。
    {
        [[maybe_unused]] auto cancelled = std::exchange(m_completion, {});
        auto* current = m_screenManager ? m_screenManager->getCurrentScreen() : nullptr;
        if (auto* game = dynamic_cast<gameui::GameScreen*>(current))
            game->invalidateBattleSession();
        if (alive.expired() || epoch != m_requestEpoch)
            return false;
        m_partyClient->invalidateBattleSession();
    }
    if (alive.expired() || epoch != m_requestEpoch)
        return false;
    m_navigation.cancel();
    if (alive.expired() || epoch != m_requestEpoch)
        return false;
    m_navigation = {};
    m_netClient->invalidateSession();
    if (alive.expired() || epoch != m_requestEpoch)
        return false;
    m_gatewayGeneration = m_netClient->sessionGeneration();
    m_gameSession->clear();
    const auto cleared = m_gameSession->party.identity();
    const auto stillCleared = [&] {
        return !alive.expired() && epoch == m_requestEpoch && cleared == m_gameSession->party.identity();
    };
    // 只有等待重连和提示重试保留原选角，连续重试也要保留待核对的编辑。
    const bool recovering = m_confirmed.playerId > 0 && m_confirmed.characterId > 0;
    const auto clearSave = [&](auto& save) {
        if (recovering)
            save.suspendSession();
        else
            save.resetSession();
        return stillCleared();
    };
    return clearSave(*m_artifactSave) && clearSave(*m_fashionSave) && clearSave(*m_weaponLocalState) &&
           clearSave(*m_skillLocalState) && clearSave(*m_petLocalState);
}

bool AppContext::resetConnection(ConnectionPhase next)
{
    const std::weak_ptr alive = m_lifetime;
    if (alive.expired())
        return false;
    const auto epoch = ++m_connectionEpoch;
    const bool keepBudget = next == ConnectionPhase::WaitingRetry && retryBudgetActive();
    // 清理待发请求会同步通知旧页面。期间禁止重试，嵌套返回登录可接管本次重置。
    m_phase = next == ConnectionPhase::ReturningToLogin ? next : ConnectionPhase::Resetting;
    m_reconnectTimer = 0;
    if (!keepBudget)
        m_reconnectElapsed = 0;
    m_displayedRetrySeconds = 0;
    if (next != ConnectionPhase::WaitingRetry && next != ConnectionPhase::RetryPrompt)
        m_confirmed = {};
    if (!clearSession() || alive.expired() || epoch != m_connectionEpoch)
        return false;
    m_netClient->disconnect();
    if (alive.expired() || epoch != m_connectionEpoch)
        return false;
    if (next != ConnectionPhase::WaitingRetry)
        m_feedback->hide();
    if (alive.expired() || epoch != m_connectionEpoch)
        return false;
    m_phase = next;
    return true;
}

void AppContext::connectToServer(const std::string& host, int port)
{
    if (m_phase == ConnectionPhase::Resetting || m_phase == ConnectionPhase::ReturningToLogin ||
        !resetConnection(ConnectionPhase::Paused))
        return;
    m_serverHost = host;
    m_serverPort = port;
    retryConnection();
}

void AppContext::connectToDefaultServer()
{
    connectToServer(kDefaultServerHost, kDefaultServerPort);
}

void AppContext::retryConnection()
{
    if (m_serverHost.empty() || (m_phase != ConnectionPhase::Paused && m_phase != ConnectionPhase::RetryPrompt))
        return;
    startConnect();
}

void AppContext::startConnect()
{
    m_phase = ConnectionPhase::Connecting;
    m_reconnectTimer = 0;
    m_displayedRetrySeconds = 0;
    m_feedback->showProgress("正在连接服务器...");
    m_netClient->setHost(m_serverHost, m_serverPort);
    m_netClient->connect([this, alive = std::weak_ptr(m_lifetime), epoch = ++m_connectionEpoch](bool success, std::string_view) {
        if (alive.expired() || epoch != m_connectionEpoch || m_phase != ConnectionPhase::Connecting)
            return;
        if (success)
            onConnected();
        else
        {
            m_phase = ConnectionPhase::WaitingRetry;
            updateRetryCountdown();
        }
    });
}

void AppContext::onConnected()
{
    m_phase = ConnectionPhase::Authenticating;
    m_feedback->showProgress("正在验证身份...");
    m_gatewayGeneration = m_netClient->sessionGeneration();
    m_netClient->requestServerStatus([this, alive = std::weak_ptr(m_lifetime), generation = m_gatewayGeneration]
                                     (bool success, uint16_t, std::string_view payload) {
        if (alive.expired() || generation != m_netClient->sessionGeneration() || m_phase != ConnectionPhase::Authenticating)
            return;
        if (!success)
            return handleRecoveryFailure(payload);
        if (!m_netClient->hasOnlineService(0))
            return stopWithNotice("服务器维护中，请稍后重新登录");
        if (m_confirmed.playerId > 0)
        {
            m_phase = ConnectionPhase::Recovering;
            m_feedback->showProgress("正在恢复登录...");
            requestLogin(m_confirmed.account, m_confirmed.password);
            return;
        }
        m_phase = ConnectionPhase::Ready;
        m_feedback->hide();
    }, this);
}

bool AppContext::gatewayAuthenticated() const
{
    return (m_phase == ConnectionPhase::Ready || m_phase == ConnectionPhase::Recovering) &&
           m_netClient->isConnected() && m_gatewayGeneration == m_netClient->sessionGeneration();
}

void AppContext::handleRecoveryFailure(std::string_view error)
{
    // 写失败也在下一次超时检查中交付。业务拒绝交由玩家选择，避免自动重复提交。
    if (error == net::NET_ERR_TIMEOUT || error == net::NET_ERR_CONNECTION_LOST || error == net::NET_ERR_DISCONNECTED)
        return onDisconnected();
    if (error == net::NET_GATEWAY_ERR_SERVICE_UNAVAILABLE)
        return stopWithNotice("服务器维护中，请稍后重新登录");
    showRetry();
}

void AppContext::onDisconnected()
{
    if (!retryBudgetActive() && m_phase != ConnectionPhase::Ready)
        return;
    auto done = std::move(m_completion);
    if (!resetConnection(m_serverHost.empty() ? ConnectionPhase::Paused : ConnectionPhase::WaitingRetry))
        return;
    if (m_phase == ConnectionPhase::WaitingRetry)
        updateRetryCountdown();
    if (done)
        done("网络连接已断开");
}

void AppContext::showRetry()
{
    if (!resetConnection(ConnectionPhase::RetryPrompt))
        return;
    const auto epoch = m_connectionEpoch;
    const std::weak_ptr alive = m_lifetime;
    m_feedback->showRetry([this, alive, epoch] {
        if (!alive.expired() && epoch == m_connectionEpoch)
            retryConnection();
    }, [this, alive, epoch] {
        if (!alive.expired() && epoch == m_connectionEpoch)
            returnToLogin();
    });
}

void AppContext::stopWithNotice(const std::string& message)
{
    if (!resetConnection(ConnectionPhase::Notice))
        return;
    m_feedback->showNotice(message, [this, alive = std::weak_ptr(m_lifetime), epoch = m_connectionEpoch] {
        if (!alive.expired() && epoch == m_connectionEpoch)
            returnToLogin();
    });
}

void AppContext::returnToLogin()
{
    if (m_phase == ConnectionPhase::ReturningToLogin || !resetConnection(ConnectionPhase::ReturningToLogin))
        return;
    m_navigation = m_screenManager->switchFor<gameui::LoginScreen>(gameui::NavigationPriority::SessionReset,
        [this, epoch = m_connectionEpoch] { return epoch == m_connectionEpoch; });
}

bool AppContext::login(std::string account, std::string password, SessionCompletion done)
{
    if (!done || account.empty() || password.empty() || m_completion || m_navigation.pending())
        return false;
    if (!gatewayAuthenticated())
    {
        // 返回登录后不自动重连，玩家再次主动登录才恢复连接。
        retryConnection();
        return false;
    }
    if (m_phase != ConnectionPhase::Ready)
        return false;
    m_confirmed = {};
    // 清理旧的保存请求可能同步触发另一次登录或退出。
    if (!clearSession() || !gatewayAuthenticated())
        return false;
    m_completion = std::move(done);
    requestLogin(std::move(account), std::move(password));
    return true;
}

void AppContext::requestLogin(std::string account, std::string password)
{
    PB::Game::LoginReq request;
    request.set_account(account);
    request.set_password(password);
    sendSessionRequest<PB::Game::LoginResp>(*m_netClient, this, request,
        [this, alive = std::weak_ptr(m_lifetime), epoch = ++m_requestEpoch, identity = m_gameSession->party.identity(),
         account = std::move(account), password = std::move(password)]
        (const PB::Game::LoginResp* response, std::string_view error) mutable {
        if (alive.expired() || epoch != m_requestEpoch || !gatewayAuthenticated())
            return;
        ++m_requestEpoch;
        const bool recovering = m_phase == ConnectionPhase::Recovering;
        if (recovering && !response)
            return handleRecoveryFailure(error);
        if (!response || identity != m_gameSession->party.identity() ||
            (recovering && response->player_id() != m_confirmed.playerId) ||
            !m_gameSession->setFromLoginResp(*response, account))
            return completeRequest("登录失败，请检查账号和密码后重试");

        if (!recovering)
            m_confirmed = {std::move(account), std::move(password), m_gameSession->account.playerID, 0};
        else if (m_confirmed.characterId > 0)
            return requestSelection(m_confirmed.characterId);
        completeRequest({});
    });
}

bool AppContext::selectCharacter(int64_t characterId, SessionCompletion done)
{
    if (!done || characterId <= 0 || m_completion || m_phase != ConnectionPhase::Ready || m_navigation.pending() ||
        !gatewayAuthenticated() || m_confirmed.playerId <= 0 || m_gameSession->account.playerID != m_confirmed.playerId)
        return false;
    if (m_artifactSave->saving())
    {
        done("神器装配正在保存，请稍候再切换角色");
        return true;
    }
    if (m_fashionSave->saving() || m_weaponLocalState->saving() || m_skillLocalState->saving() || m_petLocalState->saving())
    {
        done("角色数据正在保存，请稍候再切换角色");
        return true;
    }
    // 重选当前角色可取得权威数据，换到其他角色则无法核对上次提交。
    if (characterId != m_confirmed.characterId &&
        (m_artifactSave->state() == gameui::ArtifactSave::State::Unknown || m_fashionSave->resultUnknown() ||
         m_weaponLocalState->resultUnknown() || m_skillLocalState->resultUnknown() || m_petLocalState->resultUnknown()))
    {
        done("保存结果待确认，请先重选当前角色或重新登录。重新登录会清除未提交的编辑");
        return true;
    }
    m_completion = std::move(done);
    requestSelection(characterId);
    return true;
}

void AppContext::requestSelection(int64_t characterId)
{
    PB::Game::SelectCharacterReq request;
    request.set_character_id(characterId);
    sendSessionRequest<PB::Game::SelectCharacterResp>(*m_netClient, this, request,
        [this, alive = std::weak_ptr(m_lifetime), epoch = ++m_requestEpoch, identity = m_gameSession->party.identity(), characterId]
        (const PB::Game::SelectCharacterResp* response, std::string_view error) {
        if (alive.expired() || epoch != m_requestEpoch || !gatewayAuthenticated())
            return;
        // 先消费响应。清理旧请求及装载角色期间，已取出的同一回调不能再次完成。
        const auto commit = ++m_requestEpoch;
        if (m_phase == ConnectionPhase::Recovering && !response)
            return handleRecoveryFailure(error);
        if (!response || identity != m_gameSession->party.identity() || m_gameSession->account.playerID != m_confirmed.playerId ||
            !m_gameSession->setSelectedFromSelectResp(*response, characterId))
            return completeRequest("进入游戏失败，请重试");

        // 选角确认才切换角色代次，候选角色不能替换断线恢复目标。
        const auto selected = m_gameSession->party.identity();
        m_confirmed.characterId = characterId;
        m_entryReady = false;
        m_rejoin.reset();
        m_netClient->invalidateSession();
        if (alive.expired() || commit != m_requestEpoch || !m_gameSession->party.matches(selected))
            return;
        m_gatewayGeneration = m_netClient->sessionGeneration();
        // 旧保存的结束通知可能同步退出或重新选角，不能继续装载已失效的响应。
        const auto stillSelected = [&] {
            return !alive.expired() && commit == m_requestEpoch && gatewayAuthenticated() &&
                   m_gameSession->party.matches(selected);
        };
        if (!stillSelected())
            return;
        // 每个模块自行核对断线前的编辑；初始化写入和旧请求的结束通知都可能重入。
        const auto hydrate = [&](auto& save) {
            save.hydrateFromCharacter(response->character());
            return stillSelected();
        };
        if (!hydrate(*m_artifactSave) || !hydrate(*m_fashionSave) || !hydrate(*m_weaponLocalState) ||
            !hydrate(*m_skillLocalState) || !hydrate(*m_petLocalState))
            return;
        auto rejoin = response->has_rejoin() ? resolveRejoin(response->rejoin(), selected) : nullptr;
        if (!stillSelected())
            return;
        m_rejoin = std::move(rejoin);
        m_entryReady = true;
        completeRequest({});
    });
}

void AppContext::cancelSessionRequest()
{
    // 离场只撤销页面发起的请求，恢复流程不属于旧页面。
    if (!m_completion)
        return;
    ++m_requestEpoch;
    [[maybe_unused]] auto cancelled = std::exchange(m_completion, {});
    m_netClient->cancelByTarget(this);
}

void AppContext::completeRequest(std::string error)
{
    if (m_phase != ConnectionPhase::Recovering)
    {
        auto done = std::exchange(m_completion, {});
        return done(std::move(error));
    }
    if (!error.empty())
        return showRetry();
    const std::weak_ptr alive = m_lifetime;
    const auto epoch = m_requestEpoch;
    m_phase = ConnectionPhase::Ready;
    m_feedback->hide();
    if (alive.expired() || epoch != m_requestEpoch || !gatewayAuthenticated())
        return;
    if (m_confirmed.characterId > 0)
        enterSelectedCharacter();
    else
        routeToLobby();
}

void AppContext::routeToLobby()
{
    const auto identity = m_gameSession->party.identity();
    m_navigation = m_screenManager->switchFor<gameui::CharacterLobbyScreen>(gameui::NavigationPriority::SessionReset,
        [this, identity] {
            return gatewayAuthenticated() && m_gameSession->party.identity() == identity &&
                   m_gameSession->account.playerID == m_confirmed.playerId;
        });
}

void AppContext::enterSelectedCharacter()
{
    if (!m_entryReady || m_completion || m_phase != ConnectionPhase::Ready || m_navigation.pending())
        return;
    const auto identity = m_gameSession->party.identity();
    auto current = [this, identity] {
        return gatewayAuthenticated() && m_gameSession->party.matches(identity) &&
               identity.playerId.value == m_confirmed.playerId && identity.characterId == m_confirmed.characterId &&
               m_gameSession->account.playerID == m_confirmed.playerId &&
               m_gameSession->selectedCharacterID == identity.characterId &&
               m_gameSession->selectedCharacter.characterID == identity.characterId;
    };
    if (!current())
        return;
    m_entryReady = false;
    constexpr auto priority = gameui::NavigationPriority::SessionReset;
    // 缺少有效对决恢复信息时重新进城，不重放上次组队副本的入场或返城消息。
    if (m_rejoin)
        m_navigation = m_screenManager->switchFor<gameui::GameScreen>(priority, current, std::move(*m_rejoin));
    else
        m_navigation = m_screenManager->switchFor<gameui::TownScreen>(priority, current);
    m_rejoin.reset();
}

void AppContext::checkNavigation()
{
    if (!m_navigation.id() || m_navigation.pending())
        return;
    const bool committed = m_navigation.committed();
    m_navigation = {};
    const bool returning = m_phase == ConnectionPhase::ReturningToLogin;
    if (returning)
        m_phase = ConnectionPhase::Paused;
    if (!committed)
    {
        if (returning)
            stopWithNotice("返回登录失败，请重试");
        else
            showRetry();
    }
}

gameui::UIManager* AppContext::uiManager() const
{
    return m_screenManager ? m_screenManager->getUIManager() : nullptr;
}
