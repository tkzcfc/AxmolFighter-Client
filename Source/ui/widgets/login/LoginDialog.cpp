#include "LoginDialog.h"
#include "RegisterDialog.h"
#include "AppContext.h"
#include "ui/screens/CharacterLobbyScreen.h"
#include "ui/screens/LoginScreen.h"
#include "ui/widgets/common/MessageDialog.h"

namespace gameui
{

void LoginDialog::onCreate()
{
    auto usernameInput = this->getChild<GComponent>("usernameInput")->getChild("input")->as<GTextInput>();
    auto passwordInput = this->getChild<GComponent>("passwordInput")->getChild("input")->as<GTextInput>();

    auto* defaults = ax::UserDefault::getInstance();
    usernameInput->setText(defaults->getStringForKey("account", "").data());
    // 重连凭据只由当前会话持有，登录界面仅记住账号。
    defaults->deleteValueForKey("password");

    m_usernameInput = usernameInput;
    m_passwordInput = passwordInput;

    auto loginButton      = this->getChild<GButton>("loginButton");
    auto toRegisterButton = this->getChild<GButton>("toRegisterButton");

    this->addClickListener(loginButton, AX_CALLBACK_1(LoginDialog::onClickLoginButton, this));
    this->addClickListener(toRegisterButton, AX_CALLBACK_1(LoginDialog::onClickToRegisterButton, this));
}

bool LoginDialog::canSubmit() const
{
    if (getState() != UIState::Visible || !m_stackVisible || !m_ownerScreen)
        return false;
    auto* ui = getUIManager();
    return ui->getTopRenderedWidget() == this && !ui->backBlocked() &&
           !ui->getScreenManager()->isLeaving(*m_ownerScreen) && dynamic_cast<LoginScreen*>(m_ownerScreen);
}

void LoginDialog::cancelLogin()
{
    m_waitingForGateway.reset();
    if (!m_loginPending.expired())
    {
        m_loginPending.reset();
        AppContext::get().cancelSessionRequest();
    }
}

void LoginDialog::onBack()
{
    cancelLogin();
}

void LoginDialog::onHide()
{
    m_lobby.cancel();
    cancelLogin();
}

void LoginDialog::openLobby(uint64_t generation)
{
    if (getState() != UIState::Visible || !m_ownerScreen || getUIManager()->getScreenManager()->isLeaving(*m_ownerScreen))
        return;
    const auto& app = AppContext::get();
    const auto& current = *app.gameSession();
    if (!app.gatewayAuthenticated() || current.party.identity().generation != generation ||
        !current.account.isLoggedIn() || current.selectedCharacterID != 0)
        return;
    m_lobbyGeneration = generation;
    m_lobby = m_ownerScreen->getScreenManager()->switchFrom<CharacterLobbyScreen>(*m_ownerScreen);
}

void LoginDialog::onUpdate(float)
{
    // 从断线提示返回后，首次点击需要先连上网关。连接失败弹窗出现时丢弃旧点击。
    if (m_waitingForGateway && !getUIManager()->backBlocked())
    {
        const auto generation = *m_waitingForGateway;
        m_waitingForGateway.reset();
        const auto& app = AppContext::get();
        if (app.gatewayAuthenticated() && app.gameSession()->party.identity().generation == generation && canSubmit())
            onClickLoginButton(nullptr);
    }
    // 取包在帧末提交时才可能失败。旧页仍在，允许再次提交。
    if (m_lobby.id() && !m_lobby && canSubmit())
    {
        const auto status = m_lobby.status();
        m_lobby = {};
        const auto& app = AppContext::get();
        if (status == NavigationStatus::Rejected && app.gatewayAuthenticated() &&
            app.gameSession()->party.identity().generation == m_lobbyGeneration)
        {
            // 账号已确认，重试切页不重复提交登录。
            MessageDialog::show("无法打开角色列表，是否重试？", [weak = weak_from_this(), generation = m_lobbyGeneration] {
                if (const auto dialog = std::static_pointer_cast<LoginDialog>(weak.lock()))
                    dialog->openLobby(generation);
            }, [] {}, MessageDialog::BackPolicy::Cancel);
        }
    }
}

void LoginDialog::onClickLoginButton(EventContext*)
{
    if (m_waitingForGateway || !m_loginPending.expired() || m_lobby.id() || !canSubmit())
        return;
    const std::string username(m_usernameInput->getText());
    const std::string password(m_passwordInput->getText());

    if (username.empty() || password.empty())
    {
        MessageDialog::show("请输入账号和密码");
        return;
    }

    auto& app = AppContext::get();
    if (!app.gatewayAuthenticated())
    {
        m_waitingForGateway = app.gameSession()->party.identity().generation;
        app.retryConnection();
        return;
    }
    const auto attempt = std::make_shared<const uint64_t>(app.gameSession()->party.identity().generation);
    m_loginPending = attempt;
    const bool started = app.login(username, password, [weak = weak_from_this(), owner = m_ownerScreen, attempt,
                                                       username](std::string error) {
        const auto dialog = std::static_pointer_cast<LoginDialog>(weak.lock());
        if (!dialog || dialog->m_loginPending.lock() != attempt)
            return;
        dialog->m_loginPending.reset();
        if (owner != dialog->m_ownerScreen || !dialog->canSubmit() || !AppContext::get().gatewayAuthenticated())
            return;
        if (!error.empty())
        {
            MessageDialog::show(error);
            return;
        }

        // 回包只对应提交时的账号，输入框可能已经被修改。
        const auto& current = *AppContext::get().gameSession();
        if (!current.account.isLoggedIn() || current.account.account != username || current.selectedCharacterID != 0 ||
            current.party.identity().generation <= *attempt)
        {
            AXLOGE("LoginDialog: confirmed login identity mismatch");
            MessageDialog::show("登录失败，请重试");
            return;
        }
        ax::UserDefault::getInstance()->setStringForKey("account", username);
        dialog->openLobby(current.party.identity().generation);
    });
    if (!started && m_loginPending.lock() == attempt)
    {
        m_loginPending.reset();
        if (canSubmit() && app.gatewayAuthenticated())
            MessageDialog::show("暂时无法登录，请稍后重试");
    }
}

void LoginDialog::onClickToRegisterButton(EventContext* context)
{
    if (!canSubmit())
        return;
    if (!getUIManager()->open<RegisterDialog>().expired())
        close();
}

}  // namespace gameui
