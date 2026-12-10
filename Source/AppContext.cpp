#include "AppContext.h"
#include "core/audio/AudioManager.h"
#include "ui/core/FGUIPackageManager.h"
#include "ui/widgets/common/MessageDialog.h"
#include "net/client_game.pb.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/render/spine/SpineSkeletonCache.h"
#include "resource/builtin/ConfigResource.h"
#include "resource/builtin/FguiPackageResource.h"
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

void AppContext::create()
{
    fairygui::UIConfig::defaultFont = "font-normal";
    fairygui::UIConfig::buttonSound = "ui://Common_Base/ui_click1";
    fairygui::UIConfig::registerFont("font-normal", "fonts/font-normal.ttf");
    fairygui::UIConfig::registerFont("font-title", "fonts/font-title.ttf");
    fairygui::UIConfig::registerFont("fangzhengzhunyuan_GBK", "fonts/fangzhengzhunyuan_GBK.ttf");
    fairygui::UIConfig::onMusicCallback = [](const std::string& path, float volumnScale) {
        game::AudioManager::getInstance()->playUISFX(path, volumnScale);
    };

    AXASSERT(!s_instance, "AppContext already created");
    s_instance = new AppContext();
    // FeatureProgressSync is a NetAgent — construct only after s_instance is set
    // so NetAgent can bind to netClient via AppContext::get().
    s_instance->m_featureProgressSync = std::make_unique<gameui::FeatureProgressSync>();
    // PartyClient 同理：构造时经 AppContext 绑定收包监听，全局唯一、跨界面存活。
    s_instance->m_partyClient = std::make_unique<gameui::PartyClient>();

    gameui::FGUIPackageManager::getInstance().load(kResidentPackages);
}

void AppContext::destroy()
{
    if (s_instance)
    {
        // ConnectMask is a child of GRoot — remove it before ScreenManager tears GRoot down.
        if (s_instance->m_connectMask)
        {
            s_instance->m_connectMask->removeFromParent();
            s_instance->m_connectMask = nullptr;
        }

        if (s_instance->m_featureProgressSync)
            s_instance->m_featureProgressSync->detach();
        s_instance->m_featureProgressSync.reset();
        if (s_instance->m_partyClient)
            s_instance->m_partyClient->detach();
        s_instance->m_partyClient.reset();
        // Drop screens / GRoot while EventDispatcher and FairyGUI packages are still alive.
        s_instance->m_screenManager.reset();
    }

    // Unload resident packages only after all FairyGUI trees are gone.
    gameui::FGUIPackageManager::getInstance().unload({kResidentPackages.rbegin(), kResidentPackages.rend()});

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

    // 生命周期与 AppContext 相同的常驻资源：配置表，以及之后可能加入的其他常驻资源
    // （不一定都在 UI/Common_Base 里）。由 LaunchScreen 通过 setResourceLoader() 共同持有并驱动加载；
    // LaunchScreen 销毁后 AppContext 这份引用还在，资源不会被释放，直到 AppContext 自己销毁。
    m_globalLoader = std::make_shared<gameres::ResourceLoader>();
    m_globalLoader->add<gameres::ConfigResource>(gameres::ConfigResource::Kind::Mugen, "/mugen/config/config.bin");
    m_globalLoader->add<gameres::ConfigResource>(gameres::ConfigResource::Kind::AvatarAssets,
                                                 "/mugen/config/avatar.bin");
    m_globalLoader->add<gameres::FguiPackageResource>("UI/Res_GeneralIcons", true, false);
}

AppContext::~AppContext()
{
    // ConnectMask is removed in destroy() before GRoot dies; only clear the dangling pointer here.
    m_connectMask = nullptr;
}

void AppContext::init(ax::Scene* scene)
{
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
    m_screenManager->update(delta);
    m_partyClient->update();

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
}

void AppContext::hideConnectMask()
{
    if (m_connectMask)
    {
        m_connectMask->setVisible(false);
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
