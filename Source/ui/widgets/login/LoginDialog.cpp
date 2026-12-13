#include "LoginDialog.h"
#include "RegisterDialog.h"
#include "AppContext.h"
#include "ui/screens/CharacterLobbyScreen.h"
#include "ui/screens/LoginScreen.h"
#include "ui/widgets/common/MessageDialog.h"
#include <net/client_game.pb.h>

namespace gameui
{

void LoginDialog::onCreate()
{
    auto usernameInput = this->getChild<GComponent>("usernameInput")->getChild("input")->as<GTextInput>();
    auto passwordInput = this->getChild<GComponent>("passwordInput")->getChild("input")->as<GTextInput>();

    usernameInput->setText(ax::UserDefault::getInstance()->getStringForKey("account", "").data());
    passwordInput->setText(ax::UserDefault::getInstance()->getStringForKey("password", "").data());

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
    auto* screens = getUIManager()->getScreenManager();
    return screens->getCurrentScreen() == m_ownerScreen && dynamic_cast<LoginScreen*>(m_ownerScreen) &&
           !screens->isLeaving(*m_ownerScreen);
}

void LoginDialog::onClickLoginButton(EventContext* context)
{
    if (m_loginPending || !canSubmit())
        return;
    const std::string username(m_usernameInput->getText());
    const std::string password(m_passwordInput->getText());

    if (username.empty() || password.empty())
    {
        MessageDialog::show("请输入账号和密码");
        return;
    }

    AXLOGI("Login with username: {}", username);

    PB::Game::LoginReq req;
    req.set_account(username);
    req.set_password(password);

    const auto& session = *AppContext::get().gameSession();
    const auto identity = session.party.identity();
    const auto playerId = session.account.playerID;
    m_loginPending = true;
    const auto requestId = call(req, [weak = weak_from_this(), owner = m_ownerScreen, identity, playerId,
                                      username, password](const PB::Game::LoginResp* resp, std::string_view error) {
        const auto dialog = std::static_pointer_cast<LoginDialog>(weak.lock());
        if (!dialog)
            return;
        dialog->m_loginPending = false;
        auto& current = *AppContext::get().gameSession();
        if (owner != dialog->m_ownerScreen || !dialog->canSubmit() || current.party.identity() != identity ||
            current.account.playerID != playerId)
            return;
        if (!resp)
        {
            MessageDialog::showNetErr(error);
            return;
        }

        if (resp->code() == 0)
        {
            if (resp->player_id() <= 0 || (resp->has_account_info() &&
                (resp->account_info().player_id() != resp->player_id() || resp->account_info().account() != username)))
            {
                AXLOGE("LoginDialog: login response identity mismatch");
                MessageDialog::show("登录失败");
                return;
            }
            // 回包只对应提交时的账号，输入框可能已经被修改。
            current.setFromLoginResp(*resp, username);
            AXLOGI("Login success, player_id={}, nickname={}", resp->player_id(), resp->nickname());
            ax::UserDefault::getInstance()->setStringForKey("account", username);
            ax::UserDefault::getInstance()->setStringForKey("password", password);
            owner->getScreenManager()->switchFrom<CharacterLobbyScreen>(*owner);
        }
        else
        {
            AXLOGW("Login failed, code={}, message={}", resp->code(), resp->message());
            MessageDialog::show(resp->message().empty() ? "登录失败" : resp->message());
        }
    });
    if (!requestId)
        m_loginPending = false;
}

void LoginDialog::onClickToRegisterButton(EventContext* context)
{
    if (!canSubmit())
        return;
    getUIManager()->open<RegisterDialog>();
    this->close();
}

}  // namespace gameui
