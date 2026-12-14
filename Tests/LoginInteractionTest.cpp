#include "doctest/doctest.h"
#include "mugen/core/StdC.h"

#if defined(RUNTIME_IN_AXMOL) && _AX_TESTS
#    include "GhostRenderScene.h"
#    include "NetRecoveryTransportTest.h"
#    include "WidgetTestContext.h"
#    include "SessionRecoveryTestAccess.h"
#    include "fairygui/GLoader3D.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/avatar/render/Avatar.h"
#    include "mugen/conf/CharacterClassRules.h"
#    include "mugen/conf/ProfessionRules.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/render/spine/SpineSkeletonCache.h"
#    include "net/client_game.pb.h"
#    include "net/gateway_client.pb.h"
#    include "ui/screens/CharacterLobbyScreen.h"
#    include "ui/screens/LoginScreen.h"
#    include "ui/widgets/character_lobby/CharacterCreationChooseClouthPanel.h"
#    include "ui/widgets/character_lobby/CharacterCreationPanel.h"
#    include "ui/widgets/common/MessageDialog.h"
#    include "ui/widgets/login/LoginDialog.h"
#    include <chrono>
#    include <optional>
#    include <thread>

namespace
{
using namespace gameui;
using namespace fairygui;
using Wire = net::NetRecoveryTransportTest;
constexpr float kStep = 1.0f / 60.0f;
constexpr auto kAccount = "login-test";
constexpr int kConnection = 704;

std::string loginReply()
{
    PB::Game::LoginResp reply;
    reply.set_player_id(1001);
    reply.set_nickname("Test");
    auto* account = reply.mutable_account_info();
    account->set_player_id(1001);
    account->set_account(kAccount);
    account->set_nickname("Test");
    reply.mutable_server_config()->set_max_character_count(4);
    return reply.SerializeAsString();
}

// 登录框创建时会清除旧密码，成功时会保存账号。即使断言中断也要还原原来的键。
class SavedDefault
{
public:
    explicit SavedDefault(const char* key) : m_key(key)
    {
        constexpr std::string_view absent = "missing";
        const auto value = ax::UserDefault::getInstance()->getStringForKey(key, absent);
        if (value.data() != absent.data())
            m_value = std::string(value);
    }

    ~SavedDefault()
    {
        auto* defaults = ax::UserDefault::getInstance();
        if (m_value)
            defaults->setStringForKey(m_key, *m_value);
        else
            defaults->deleteValueForKey(m_key);
        defaults->flush();
    }

private:
    const char* m_key;
    std::optional<std::string> m_value;
};

class LoginFixture
{
public:
    explicit LoginFixture(bool needsPreview = false)
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("LoginInteraction", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        if (needsPreview)
            m_running.emplace();
        m_context.create();
        m_scene = ax::Scene::create();
        app().init(m_scene.get());
        m_scene->onEnter();
        // 引擎测试禁用实际连接。保留服务器地址，模拟玩家从断线提示返回登录。
        app().connectToServer("localhost", 17000);
        app().returnToLogin();
        app().update(kStep);
        REQUIRE(dynamic_cast<LoginScreen*>(screens().getCurrentScreen()));
        REQUIRE_FALSE(ui().backBlocked());
        auto* dialog = loginDialog();
        dialog->getChild<GComponent>("usernameInput")->getChild("input")->as<GTextInput>()->setText(kAccount);
        dialog->getChild<GComponent>("passwordInput")->getChild("input")->as<GTextInput>()->setText("fixture-pass");
    }

    ~LoginFixture() { m_scene->onExit(); }

    AppContext& app() { return AppContext::get(); }
    ScreenManager& screens() { return *app().screenManager(); }
    UIManager& ui() { return *app().uiManager(); }
    net::NetClient& client() { return *app().netClient(); }
    int32_t serial() { return Wire::lastSerial(client()); }

    LoginDialog* loginDialog()
    {
        auto* dialog = dynamic_cast<LoginDialog*>(ui().getTopRenderedWidget());
        REQUIRE(dialog);
        REQUIRE(dialog->getState() == UIState::Visible);
        return dialog;
    }

    void click() { loginDialog()->getChild<GButton>("loginButton")->dispatchEvent(UIEventType::Click); }

    void waitForGateway()
    {
        REQUIRE_FALSE(app().gatewayAuthenticated());
        click();
        REQUIRE(ui().backBlocked());
        click();
        app().update(kStep);
        REQUIRE(ui().backBlocked());
        REQUIRE(serial() == 0);
        REQUIRE_FALSE(app().gameSession()->account.isLoggedIn());
    }

    void beginGateway()
    {
        waitForGateway();
        Wire::begin(client(), kConnection, [this](bool success, auto) {
            REQUIRE(success);
            SessionRecoveryTestAccess::connected(app());
        });
        Wire::event(client(), kConnection, net::YasioClient::Event::ConnectSuccess);
        REQUIRE(serial() == 1);
        REQUIRE(Wire::pending(client(), 1));
        Wire::sent(client(), 1);
        app().update(kStep);
        REQUIRE_FALSE(app().gatewayAuthenticated());
        REQUIRE(serial() == 1);
    }

    void finishGateway()
    {
        PB::GatewayClient::ServerStatusPush status;
        auto* service = status.add_services();
        service->set_service_id(0);
        service->set_instance_id(1);
        service->set_online(true);
        Wire::receive(client(), kConnection, 1, status.SerializeAsString(), net::CMD_GATEWAY_MESSAGE,
                      static_cast<uint16_t>(PB::GatewayClient::ServerStatusPush::Id));
        REQUIRE(app().gatewayAuthenticated());
        REQUIRE_FALSE(ui().backBlocked());
        app().update(kStep);
        app().update(kStep);
    }

    void pendingLogin()
    {
        beginGateway();
        finishGateway();
        REQUIRE(serial() == 2);
        REQUIRE(Wire::pending(client(), 2));
        Wire::sent(client(), 2);
        const auto sequence = ui().openSequence();
        click();
        click();
        app().update(kStep);
        REQUIRE(ui().openSequence() == sequence);
        REQUIRE(serial() == 2);
        REQUIRE(Wire::pending(client(), 2));
    }

    void leave()
    {
        const auto ticket = screens().switchScreen<Screen>();
        app().update(kStep);
        REQUIRE(ticket.committed());
        REQUIRE_FALSE(ui().hasRenderedWidget());
    }

private:
    SavedDefault m_account{"account"};
    SavedDefault m_password{"password"};
    std::optional<ghost_render_test::SceneScope> m_running;
    ax::RefPtr<ax::Scene> m_scene;
    gameui::test::WidgetTestContext m_context;
};

using AppearancePanel = CharacterCreationChooseClouthPanel;

class LobbyFixture : public LoginFixture
{
public:
    LobbyFixture() : LoginFixture(true)
    {
        auto& config = mugen::conf::Config::instance();
        REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
        auto* assets = mugen::AvatarAssetCache::getInstance();
        REQUIRE((assets->isLoaded() || assets->load("/mugen/config/avatar.bin")));
        const auto classes = mugen::character_class::selectableClasses();
        REQUIRE_FALSE(classes.empty());
        m_classId = static_cast<int32_t>(classes.front());
        m_professionId = static_cast<int32_t>(mugen::profession::baseProfession(classes.front()).id);
        pendingLogin();
        Wire::receive(client(), kConnection, 2, loginReply(), net::CMD_BUSINESS,
                      static_cast<uint16_t>(PB::Game::LoginResp::Id));
        app().update(kStep);
        m_lobby = dynamic_cast<CharacterLobbyScreen*>(screens().getCurrentScreen());
        REQUIRE(m_lobby);
        REQUIRE(serial() == 3);
        REQUIRE(Wire::pending(client(), 3));
    }

    PB::Types::CharacterInfo character(const char* name = "Nova") const
    {
        PB::Types::CharacterInfo result;
        result.set_character_id(7001);
        result.set_name(name);
        result.set_class_id(m_classId);
        result.set_profession_id(m_professionId);
        result.set_level(1);
        return result;
    }

    template <class Message>
    void deliver(int32_t request, const Message& response)
    {
        Wire::receive(client(), kConnection, request, response.SerializeAsString(), net::CMD_BUSINESS,
                      static_cast<uint16_t>(Message::Id));
    }

    void listReply(const PB::Game::FetchCharacterListResp& response)
    {
        const auto request = serial();
        REQUIRE(Wire::pending(client(), request));
        Wire::sent(client(), request);
        deliver(request, response);
        REQUIRE_FALSE(Wire::pending(client(), request));
    }

    void settle()
    {
        for (int frame = 0; frame < 60; ++frame)
            TweenManager::update(kStep);
        app().update(kStep);
        REQUIRE(screens().getCurrentScreen() == m_lobby);
    }

    template <class T>
    T* top()
    {
        auto* panel = dynamic_cast<T*>(ui().getTopRenderedWidget());
        REQUIRE(panel);
        REQUIRE(panel->getState() == UIState::Visible);
        return panel;
    }

    void openCreation()
    {
        listReply({});
        settle();
        REQUIRE_FALSE(ui().hasRenderedWidget());
        // 预热默认职业，避免快速返回时把职业预览的异步回调留到下个夹具。
        const auto* role = mugen::conf::Config::instance().find<mugen::conf::CreateRoleConfig>(m_classId);
        REQUIRE(role);
        REQUIRE(mugen::SpineSkeletonCache::getInstance()->getOrCreate(role->previewSpineId));
        clickCreate();
        settle();
        auto* first = top<CharacterCreationPanel>();
        auto* container = first->getChild<GLoader>("container")->getComponent();
        container->getChild("createButton")->dispatchEvent(UIEventType::Click);
        settle();
        auto* appearance = top<AppearancePanel>()->getChild<GLoader>("container")->getComponent();
        finishPreview(appearance->getChild("loaderAvatar")->as<GLoader3D>());
        REQUIRE(serial() == 3);
    }

    void submit()
    {
        openCreation();
        auto* container = top<AppearancePanel>()->getChild<GLoader>("container")->getComponent();
        container->getChild("inputTextName")->as<GTextInput>()->setText("Nova");
        auto* button = container->getChild("createButton")->as<GButton>();
        button->dispatchEvent(UIEventType::Click);
        REQUIRE(serial() == 4);
        REQUIRE(Wire::pending(client(), 4));
        Wire::sent(client(), 4);
        REQUIRE_FALSE(top<AppearancePanel>()->getContent()->isTouchable());
        CHECK(button->getTitle() == "正在创建…");
        button->dispatchEvent(UIEventType::Click);
        REQUIRE(serial() == 4);
        REQUIRE(Wire::pending(client(), 4));
        REQUIRE(app().gameSession()->characters.empty());
    }

    void back(bool escape)
    {
        if (escape)
        {
            ax::EventKeyboard key(ax::EventKeyboard::KeyCode::KEY_ESCAPE, true, false);
            ax::Director::getInstance()->getEventDispatcher()->dispatchEvent(&key);
            REQUIRE(key.isStopped());
        }
        else
        {
            auto* button = ui().getTopRenderedWidget()->getChild<GButton>("backButton");
            REQUIRE(button->isVisible());
            button->dispatchEvent(UIEventType::Click);
        }
        settle();
    }

    void clickCreate() { m_lobby->getChild<GButton>("createPlayerBtn")->dispatchEvent(UIEventType::Click); }

    GList* rows()
    {
        return m_lobby->getChild<GLoader>("charactorList")->getComponent()->getChild("list")->as<GList>();
    }

    void checkRow(const char* name)
    {
        const auto& session = *app().gameSession();
        REQUIRE_FALSE(ui().hasRenderedWidget());
        CHECK(m_lobby->getContent()->isTouchable());
        REQUIRE(session.characters.size() == 1);
        CHECK(session.characters.front().characterID == 7001);
        CHECK(session.characters.front().name == name);
        CHECK(session.selectedCharacterID == 0);
        REQUIRE(rows()->getNumItems() == 1);
        auto* item = rows()->getChildAt(0)->as<GButton>();
        CHECK(item->getChild("nameText")->as<GTextField>()->getText() == std::string("Lv1 ") + name);
        CHECK(rows()->getSelectedIndex() == 0);
        finishPreview(item->getChild("avatarLoader")->as<GLoader3D>());
    }

private:
    // 只交付异步资源，不推进登录超时。退出页面前等本次装配结束。
    static void finishPreview(GLoader3D* loader)
    {
        auto* avatar = dynamic_cast<mugen::Avatar*>(loader->getContent());
        REQUIRE(avatar);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!avatar->currentAppearanceReady() && !avatar->hasSettledFailure())
        {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            ax::Director::getInstance()->getScheduler()->update(0.0f);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    int32_t m_classId = 0;
    int32_t m_professionId = 0;
    CharacterLobbyScreen* m_lobby = nullptr;
};
}  // namespace

TEST_SUITE("LoginInteraction")
{
    TEST_CASE_FIXTURE(LobbyFixture, "creation panels return one step at a time by button or Escape")
    {
        openCreation();
        bool escape = false;
        SUBCASE("visible back buttons") { escape = false; }
        SUBCASE("Escape") { escape = true; }
        back(escape);
        top<CharacterCreationPanel>();
        back(escape);
        CHECK_FALSE(ui().hasRenderedWidget());
        CHECK(serial() == 3);
        CHECK(app().gameSession()->characters.empty());
        CHECK(app().gameSession()->selectedCharacterID == 0);
    }

    TEST_CASE_FIXTURE(LobbyFixture, "creation double click keeps one request through blocked back and late success")
    {
        submit();
        auto* panel = top<AppearancePanel>();
        SUBCASE("normal success") {}
        SUBCASE("visible back while pending") { back(false); }
        SUBCASE("Escape while pending") { back(true); }
        REQUIRE(top<AppearancePanel>() == panel);
        REQUIRE_FALSE(panel->getContent()->isTouchable());
        REQUIRE(serial() == 4);
        REQUIRE(Wire::pending(client(), 4));
        PB::Game::CreateCharacterResp created;
        *created.mutable_character() = character();
        deliver(4, created);
        settle();
        CHECK_FALSE(Wire::pending(client(), 4));
        CHECK(serial() == 4);
        checkRow("Nova");
    }

    TEST_CASE_FIXTURE(LobbyFixture, "rejected creation allows one renamed retry and ignores the first callback")
    {
        openCreation();
        auto* panel = top<AppearancePanel>();
        auto* container = panel->getChild<GLoader>("container")->getComponent();
        auto* input = container->getChild("inputTextName")->as<GTextInput>();
        auto* button = container->getChild("createButton")->as<GButton>();
        const std::string title(button->getTitle());
        input->setText("Nova");
        button->dispatchEvent(UIEventType::Click);
        REQUIRE(serial() == 4);
        REQUIRE(Wire::pending(client(), 4));
        Wire::sent(client(), 4);
        const auto late = Wire::snapshot(client(), 4);
        PB::Game::CreateCharacterResp rejected;
        rejected.set_code(1);
        rejected.set_message("角色名已存在");
        deliver(4, rejected);
        settle();
        REQUIRE_FALSE(Wire::pending(client(), 4));
        auto* prompt = top<MessageDialog>();
        CHECK(prompt->getChild<GLabel>("textContent")->getText() == rejected.message());
        prompt->getChild<GButton>("confirmButtonCenter")->dispatchEvent(UIEventType::Click);
        settle();
        REQUIRE(top<AppearancePanel>() == panel);
        REQUIRE(panel->getContent()->isTouchable());
        REQUIRE(button->isTouchable());
        CHECK(button->getTitle() == title);
        REQUIRE(serial() == 4);
        REQUIRE(app().gameSession()->characters.empty());
        REQUIRE(rows()->getNumItems() == 0);

        input->setText("Vega");
        button->dispatchEvent(UIEventType::Click);
        button->dispatchEvent(UIEventType::Click);
        REQUIRE(serial() == 5);
        REQUIRE(Wire::pending(client(), 5));
        Wire::sent(client(), 5);
        // 同一面板、同一登录身份，只有请求本身能区分两次提交。
        PB::Game::CreateCharacterResp stale;
        *stale.mutable_character() = character("Nova");
        stale.mutable_character()->set_character_id(7002);
        late(true, static_cast<uint16_t>(PB::Game::CreateCharacterResp::Id), stale.SerializeAsString());
        settle();
        REQUIRE(top<AppearancePanel>() == panel);
        REQUIRE_FALSE(panel->getContent()->isTouchable());
        CHECK(button->getTitle() == "正在创建…");
        CHECK(input->getText() == "Vega");
        REQUIRE(serial() == 5);
        REQUIRE(Wire::pending(client(), 5));
        REQUIRE(app().gameSession()->characters.empty());
        REQUIRE(rows()->getNumItems() == 0);

        PB::Game::CreateCharacterResp created;
        *created.mutable_character() = character("Vega");
        deliver(5, created);
        settle();
        CHECK_FALSE(Wire::pending(client(), 5));
        CHECK(serial() == 5);
        checkRow("Vega");
    }

    TEST_CASE_FIXTURE(LobbyFixture, "invalid list cannot enable creation and explicit retry accepts a valid list")
    {
        PB::Game::FetchCharacterListResp invalid;
        *invalid.add_characters() = character();
        *invalid.add_characters() = character();
        SUBCASE("duplicate id") {}
        SUBCASE("invalid id") { invalid.mutable_characters(1)->set_character_id(0); }
        listReply(invalid);
        settle();
        auto* prompt = top<MessageDialog>();
        REQUIRE(app().gameSession()->characters.empty());
        REQUIRE(serial() == 3);
        prompt->getChild<GButton>("confirmButton")->dispatchEvent(UIEventType::Click);
        settle();
        REQUIRE(serial() == 4);
        REQUIRE(Wire::pending(client(), 4));
        clickCreate();
        REQUIRE_FALSE(ui().hasRenderedWidget());
        PB::Game::FetchCharacterListResp valid;
        *valid.add_characters() = character();
        listReply(valid);
        settle();
        checkRow("Nova");
    }

    TEST_CASE_FIXTURE(LobbyFixture, "unknown creation result refreshes the list and stale success cannot overwrite it")
    {
        submit();
        const auto late = Wire::snapshot(client(), 4);
        SUBCASE("timeout after server creation") { Wire::tick(client(), 11.0f); }
        SUBCASE("success code without character") { deliver(4, PB::Game::CreateCharacterResp{}); }
        settle();
        REQUIRE_FALSE(Wire::pending(client(), 4));
        REQUIRE(app().gameSession()->characters.empty());
        REQUIRE(rows()->getNumItems() == 0);
        REQUIRE(serial() == 4);
        auto* prompt = top<MessageDialog>();
        CHECK(prompt->getChild<GLabel>("textContent")->getText().find("刷新角色列表") != std::string::npos);
        prompt->getChild<GButton>("confirmButtonCenter")->dispatchEvent(UIEventType::Click);
        settle();
        REQUIRE(serial() == 5);
        REQUIRE(Wire::pending(client(), 5));
        clickCreate();
        REQUIRE_FALSE(ui().hasRenderedWidget());
        PB::Game::CreateCharacterResp stale;
        *stale.mutable_character() = character();
        deliver(4, stale);
        REQUIRE(Wire::pending(client(), 5));
        REQUIRE(app().gameSession()->characters.empty());
        PB::Game::FetchCharacterListResp refreshed;
        *refreshed.add_characters() = character("Vega");
        listReply(refreshed);
        settle();
        checkRow("Vega");
        // 换一个可追加的 ID，避免模型去重掩盖旧回调越权写入。
        stale.mutable_character()->set_character_id(7002);
        late(true, static_cast<uint16_t>(PB::Game::CreateCharacterResp::Id), stale.SerializeAsString());
        settle();
        CHECK(serial() == 5);
        checkRow("Vega");
    }

    TEST_CASE_FIXTURE(LoginFixture, "leaving during gateway verification discards the queued click")
    {
        beginGateway();
        leave();
        finishGateway();
        CHECK(serial() == 1);
        CHECK_FALSE(app().gameSession()->account.isLoggedIn());
        CHECK_FALSE(ui().hasRenderedWidget());
    }

    TEST_CASE_FIXTURE(LoginFixture, "back or page exit cancels pending login even with a late success")
    {
        pendingLogin();
        const auto late = Wire::snapshot(client(), 2);
        SUBCASE("back allows an immediate replacement")
        {
            REQUIRE(ui().requestBack());
            REQUIRE_FALSE(Wire::pending(client(), 2));
            click();
            REQUIRE(serial() == 3);
            REQUIRE(Wire::pending(client(), 3));
        }
        SUBCASE("page exit") { leave(); }
        REQUIRE_FALSE(Wire::pending(client(), 2));
        auto* current = screens().getCurrentScreen();
        const auto last = serial();
        const auto sequence = ui().openSequence();
        const auto id = static_cast<uint16_t>(PB::Game::LoginResp::Id);
        // 同时覆盖仍在传输中的包和取消前已取出的回调。
        Wire::receive(client(), kConnection, 2, loginReply(), net::CMD_BUSINESS, id);
        late(true, id, loginReply());
        app().update(kStep);
        CHECK_FALSE(app().gameSession()->account.isLoggedIn());
        CHECK(screens().getCurrentScreen() == current);
        CHECK(ui().openSequence() == sequence);
        CHECK(serial() == last);
        if (last == 3)
            CHECK(Wire::pending(client(), 3));
    }

    TEST_CASE_FIXTURE(LoginFixture, "gateway success submits once and creation waits for the lobby list")
    {
        pendingLogin();
        Wire::receive(client(), kConnection, 2, loginReply(), net::CMD_BUSINESS,
                      static_cast<uint16_t>(PB::Game::LoginResp::Id));
        REQUIRE(app().gameSession()->account.account == kAccount);
        click();
        REQUIRE(serial() == 2);
        app().update(kStep);
        auto* lobby = dynamic_cast<CharacterLobbyScreen*>(screens().getCurrentScreen());
        REQUIRE(lobby);
        REQUIRE(serial() == 3);
        REQUIRE(Wire::pending(client(), 3));
        const auto sequence = ui().openSequence();
        lobby->getChild<GButton>("createPlayerBtn")->dispatchEvent(UIEventType::Click);
        CHECK(ui().openSequence() == sequence);
        CHECK_FALSE(ui().hasRenderedWidget());
        CHECK(serial() == 3);
        CHECK(app().gameSession()->selectedCharacterID == 0);
    }

    TEST_CASE_FIXTURE(LoginFixture, "gateway timeout releases the mask and offers a fresh login")
    {
        waitForGateway();
        app().update(16.0f);
        REQUIRE_FALSE(ui().backBlocked());
        auto* prompt = dynamic_cast<MessageDialog*>(ui().getTopRenderedWidget());
        REQUIRE(prompt);
        for (int i = 0; i < 90 && prompt->getState() != UIState::Visible; ++i)
            TweenManager::update(kStep);
        REQUIRE(prompt->getState() == UIState::Visible);
        app().update(kStep);
        prompt->getChild<GButton>("cancelButton")->dispatchEvent(UIEventType::Click);
        for (int i = 0; i < 90; ++i)
            TweenManager::update(kStep);
        app().update(kStep);
        REQUIRE(dynamic_cast<LoginScreen*>(screens().getCurrentScreen()));
        auto* input = loginDialog()->getChild<GComponent>("passwordInput")->getChild("input")->as<GTextInput>();
        CHECK(input->getText().empty());
        CHECK_FALSE(ui().backBlocked());
        CHECK(serial() == 0);
    }
}
#endif
