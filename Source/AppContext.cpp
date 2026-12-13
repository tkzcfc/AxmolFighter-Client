#include "AppContext.h"
#include "core/audio/AudioManager.h"
#include "ui/core/FGUIPackageManager.h"
#include "ui/widgets/common/MessageDialog.h"
#include "net/client_game.pb.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/render/spine/SpineSkeletonCache.h"
#include "core/event/EventDispatcher.h"
#include "ui/progress/FeatureProgressSync.h"
#include "ui/party/PartyClient.h"
#include "ui/widgets/weapon/WeaponLocalState.h"
#include "ui/widgets/skill/SkillLocalState.h"
#include "ui/widgets/pet/PetLocalState.h"

using namespace fairygui;

namespace
{
constexpr const char* kDefaultServerHost = "ngm.argc.online";
constexpr int kDefaultServerPort         = 17000;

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
    s_instance->m_featureProgressSync = std::make_unique<gameui::FeatureProgressSync>();
    s_instance->m_partyClient = std::make_unique<gameui::PartyClient>();
    return true;
}

bool AppContext::exists()
{
    return s_instance != nullptr;
}

void AppContext::destroy()
{
    if (!s_instance)
        return;

    // NetClient 析构时会结清在途请求，先撤下可能访问界面的认证回调。
    auto& client = *s_instance->m_netClient;
    client.cancelByTarget(s_instance);
    client.unlistenRecv("AppContext");
    client.setOnDisconnect({});
    client.setOnServiceStatusChange({});
    if (s_instance->m_connectMask)
    {
        s_instance->hideConnectMask();
        s_instance->m_connectMask->removeFromParent();
        s_instance->m_connectMask = nullptr;
    }
    s_instance->m_featureProgressSync->detach();
    s_instance->m_partyClient->detach();
    // 页面离场仍可查询会话和常驻包。先拆界面树，再释放资源和各服务。
    s_instance->m_screenManager.reset();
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
    m_gameSession = std::make_unique<game::model::GameSessionModel>();
    m_eventDispatcher  = std::make_unique<game::EventDispatcher>();
    m_weaponLocalState = std::make_unique<gameui::WeaponLocalState>();
    m_skillLocalState  = std::make_unique<gameui::SkillLocalState>();
    m_petLocalState    = std::make_unique<gameui::PetLocalState>();
}

AppContext::~AppContext() = default;

void AppContext::init(ax::Scene* scene)
{
    if (m_screenManager)
        return;
    m_screenManager = std::make_unique<gameui::ScreenManager>();
    m_screenManager->init(scene);

    // 监听断线
    m_netClient->setOnDisconnect([this]() { onDisconnected(); });
    m_netClient->listenRecv([this](uint8_t cmd, uint16_t msgId, int32_t serial, const std::string_view& payload) {
        if (cmd == net::CMD_BUSINESS)
        {
            // 主动被服务器踢下线
            if (msgId == static_cast<uint16_t>(PB::Game::AccountKickedPush::Id))
            {
                m_gameSession->party.clear();
                m_serverHost.clear();

                std::string text = "网络连接中断";

                PB::Game::AccountKickedPush push;
                if (push.ParseFromArray(payload.data(), static_cast<int>(payload.size())))
                {
                    AXLOGE("AccountKickedPush received: {}, reason: {}", push.message(), push.reason());
                    text = push.message();
                }

                gameui::MessageDialog::showGlobal(text, []() { ax::Director::getInstance()->end(); });
            }
        }
    }, "AppContext");
    m_netClient->setOnServiceStatusChange([this]() {
        if (!m_netClient->hasOnlineService(0))
        {
            m_gameSession->party.clear();
            m_serverHost.clear();
            gameui::MessageDialog::showGlobal("服务器维护中", []() { ax::Director::getInstance()->end(); });
        }
    });
}

void AppContext::update(float delta)
{
    // 同帧的组队入场和返城须赶在普通页面导航提交前参与仲裁。
    m_partyClient->update();
    m_screenManager->update(delta);

    // 重连计时
    if (m_shouldReconnect && !m_connecting)
    {
        m_reconnectTimer += delta;
        if (m_reconnectTimer >= m_reconnectInterval)
        {
            m_reconnectTimer = 0.0f;
            startConnect();
        }
    }
}

void AppContext::connectToServer(const std::string& host, int port)
{
    m_serverHost        = host;
    m_serverPort        = port;
    m_shouldReconnect   = true;
    m_reconnectElapsed  = 0.0f;
    m_reconnectAttempts = 0;
    m_authenticated     = false;
    startConnect();
}

void AppContext::connectToDefaultServer()
{
    connectToServer(kDefaultServerHost, kDefaultServerPort);
}

void AppContext::startConnect()
{
    m_connecting = true;
    m_reconnectAttempts++;

    showConnectMask("正在连接服务器...");

    m_netClient->setHost(m_serverHost, m_serverPort);
    m_netClient->connect([this](bool success, const std::string_view& msg) {
        if (success)
        {
            onConnected();
        }
        else
        {
            m_connecting = false;
            m_reconnectElapsed += m_reconnectInterval;

            if (m_reconnectElapsed >= m_reconnectTimeout)
            {
                // 超时，提示用户
                m_shouldReconnect = false;
                showConnectMask("网络连接失败，是否继续连接？", true);
            }
            else
            {
                showConnectMask("连接失败，正在重试...");
            }
        }
    });
}

void AppContext::onConnected()
{
    m_connecting        = false;
    m_shouldReconnect   = false;
    m_reconnectTimer    = 0.0f;
    m_reconnectElapsed  = 0.0f;
    m_reconnectAttempts = 0;
    m_authenticated     = false;

    // 向网关请求服务列表,顺便完成网关认证
    showConnectMask("正在验证身份...");
    m_netClient->requestServerStatus([this](bool success, uint16_t, const std::string_view& error) {
        this->m_authenticated = success;
        hideConnectMask();
        if (!success)
        {
            AXLOGE("request server status failed: {}", error);
            gameui::MessageDialog::showGlobal("网关认证失败", []() { ax::Director::getInstance()->end(); });
        }
    }, this);
}

void AppContext::onDisconnected()
{
    if (m_gameSession)
    {
        m_gameSession->clear();
    }

    if (m_serverHost.empty())
    {
        // m_serverHost 被清空了，说明是主动断开连接，不需要重连
        return;
    }

    // 断线后启动自动重连
    m_shouldReconnect   = true;
    m_reconnectTimer    = 0.0f;
    m_reconnectElapsed  = 0.0f;
    m_reconnectAttempts = 0;
    showConnectMask("连接已断开，正在重连...");
}

void AppContext::showConnectMask(const std::string& text, bool showRetryButton)
{
    auto* groot = GRoot::getInstance();
    if (!groot)
        return;

    hideConnectMask();

    if (showRetryButton)
    {
        gameui::MessageDialog::show(text, [this]() {
            m_reconnectElapsed  = 0.0f;
            m_reconnectAttempts = 0;
            m_shouldReconnect   = true;
            m_reconnectTimer    = m_reconnectInterval;
            showConnectMask("正在连接服务器...");
        }, []() { ax::Director::getInstance()->end(); });
        return;
    }

    if (m_connectMask == nullptr)
    {
        m_connectMask = UIPackage::createObject("Common_Base", "ConnectMaskLayer")->as<GComponent>();
        m_connectMask->setSize(groot->getWidth(), groot->getHeight());
        m_connectMask->addRelation(groot, RelationType::Size);
        m_connectMask->setSortingOrder(INT_MAX);
        groot->addChild(m_connectMask);
    }
    m_connectMask->setVisible(true);
    m_connectMask->setText(text);
    uiManager()->setBackBlocked(true);
}

void AppContext::hideConnectMask()
{
    if (m_connectMask)
    {
        m_connectMask->setVisible(false);
        uiManager()->setBackBlocked(false);
    }
}

gameui::UIManager* AppContext::uiManager() const
{
    return m_screenManager ? m_screenManager->getUIManager() : nullptr;
}

gameui::FeatureProgressSync* AppContext::featureProgressSync()
{
    return m_featureProgressSync.get();
}
