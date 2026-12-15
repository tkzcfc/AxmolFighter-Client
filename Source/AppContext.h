#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include "net/NetClient.h"
#include "model/GameSessionModel.h"
#include "resource/ResourceLoader.h"
#include "ui/core/UIManager.h"
#include "ui/core/ScreenManager.h"
#include "axmol.h"
#include "FairyGUI.h"

namespace game
{
class EventDispatcher;
}

namespace gameui
{
class ArtifactSave;
class FashionSave;
class ConnectionFeedback;
struct NetBattleParams;
class PartyClient;
class WeaponLocalState;
class SkillLocalState;
class PetLocalState;
}

// 先取得基础包，再启动预热。成功后整批移交上下文，失败时只退还本批引用。
class ResidentResources final
{
public:
    static std::unique_ptr<ResidentResources> acquire();
    ~ResidentResources();
    gameres::ResourceLoader& loader() { return *m_loader; }

private:
    ResidentResources() = default;
    std::unique_ptr<gameres::ResourceLoader> m_loader = std::make_unique<gameres::ResourceLoader>();
};

class AppContext
{
public:
    static AppContext& get();
    static bool create(std::unique_ptr<ResidentResources> resources = ResidentResources::acquire());
    static void destroy();
    static bool exists();

    void init(ax::Scene* scene);
    void update(float delta);

    net::NetClient* netClient() const { return m_netClient.get(); }
    game::model::GameSessionModel* gameSession() const { return m_gameSession.get(); }
    gameui::ScreenManager* screenManager() const { return m_screenManager.get(); }
    gameui::UIManager* uiManager() const;

    game::EventDispatcher* eventDispatcher() const { return m_eventDispatcher.get(); }
    gameui::FashionSave* fashionSave() const { return m_fashionSave.get(); }
    gameui::ArtifactSave* artifactSave() const { return m_artifactSave.get(); }
    gameui::PartyClient* partyClient() const { return m_partyClient.get(); }
    gameui::WeaponLocalState* weaponLocalState() const { return m_weaponLocalState.get(); }
    gameui::SkillLocalState* skillLocalState() const { return m_skillLocalState.get(); }
    gameui::PetLocalState* petLocalState() const { return m_petLocalState.get(); }

    /// 连接到服务器
    void connectToServer(const std::string& host, int port);
    /// 连接到默认服务器
    void connectToDefaultServer();

    using SessionCompletion = std::function<void(std::string error)>;
    bool login(std::string account, std::string password, SessionCompletion done);
    bool selectCharacter(int64_t characterId, SessionCompletion done);
    void cancelSessionRequest();
    void returnToLogin();
    void retryConnection();
    bool gatewayAuthenticated() const;
    void enterSelectedCharacter();

private:
#if _AX_TESTS
    friend class SessionRecoveryTestAccess;
#endif
    AppContext();
    ~AppContext();

    AppContext(const AppContext&)            = delete;
    AppContext& operator=(const AppContext&) = delete;

    enum class ConnectionPhase
    {
        Paused,
        WaitingRetry,
        Connecting,
        Authenticating,
        Recovering,
        Ready,
        Resetting,
        RetryPrompt,
        Notice,
        ReturningToLogin,
    };
    bool retryBudgetActive() const;
    void startConnect();
    void onConnected();
    void onDisconnected();
    void handleRecoveryFailure(std::string_view error);
    [[nodiscard]] bool resetConnection(ConnectionPhase next);
    void updateRetryCountdown();
    void showRetry();
    void stopWithNotice(const std::string& message);
    [[nodiscard]] bool clearSession();
    void requestLogin(std::string account, std::string password);
    void requestSelection(int64_t characterId);
    void completeRequest(std::string error);
    void routeToLobby();
    void checkNavigation();

    std::unique_ptr<net::NetClient> m_netClient;
    std::unique_ptr<game::model::GameSessionModel> m_gameSession;
    // 页面和本地状态退出时还会取消事件订阅，事件分发器须最后释放。
    std::unique_ptr<game::EventDispatcher> m_eventDispatcher;
    std::unique_ptr<gameui::FashionSave> m_fashionSave;
    std::unique_ptr<gameui::ArtifactSave> m_artifactSave;
    std::unique_ptr<gameui::PartyClient> m_partyClient;
    std::unique_ptr<gameui::WeaponLocalState> m_weaponLocalState;
    std::unique_ptr<gameui::SkillLocalState> m_skillLocalState;
    std::unique_ptr<gameui::PetLocalState> m_petLocalState;
    std::unique_ptr<gameui::ScreenManager> m_screenManager;
    std::unique_ptr<ResidentResources> m_resources;

    std::unique_ptr<gameui::ConnectionFeedback> m_feedback;
    struct ConfirmedLogin
    {
        std::string account;
        std::string password;
        int64_t playerId = 0;
        int64_t characterId = 0;
    };
    ConfirmedLogin m_confirmed;
    SessionCompletion m_completion;
    // 已从网络队列取出的回调可能晚于整个上下文析构。
    std::shared_ptr<const int> m_lifetime = std::make_shared<const int>(0);
    uint64_t m_requestEpoch = 0;
    uint64_t m_gatewayGeneration = 0;
    uint64_t m_connectionEpoch = 0;
    ConnectionPhase m_phase = ConnectionPhase::Paused;
    bool m_entryReady = false;
    std::unique_ptr<gameui::NetBattleParams> m_rejoin;
    gameui::NavigationTicket m_navigation;

    // 重连状态
    std::string m_serverHost;
    int m_serverPort          = 0;
    float m_reconnectTimer    = 0.0f;
    float m_reconnectInterval = 3.0f;   // 每次重试间隔（秒）
    float m_reconnectElapsed  = 0.0f;   // 累计重连时间
    float m_reconnectTimeout  = 15.0f;  // 超过此时间提示用户
    int m_displayedRetrySeconds = 0;
};
