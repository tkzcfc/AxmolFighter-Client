#include "RegisterDialog.h"
#include "LoginDialog.h"
#include "AppContext.h"
#include "ui/screens/LoginScreen.h"
#include "ui/widgets/common/MessageDialog.h"
#include <net/client_game.pb.h>

namespace gameui
{

void RegisterDialog::onCreate()
{
    auto backButton     = this->getChild<GButton>("backButton");
    auto registerButton = this->getChild<GButton>("registerButton");

    this->addClickListener(backButton, AX_CALLBACK_1(RegisterDialog::onClickBackButton, this));
    this->addClickListener(registerButton, AX_CALLBACK_1(RegisterDialog::onClickRegisterButton, this));
}

bool RegisterDialog::canSubmit() const
{
    if (getState() != UIState::Visible || !m_stackVisible || !m_ownerScreen)
        return false;
    auto* ui = getUIManager();
    return ui->getTopRenderedWidget() == this && !ui->backBlocked() &&
           !ui->getScreenManager()->isLeaving(*m_ownerScreen) && dynamic_cast<LoginScreen*>(m_ownerScreen);
}

void RegisterDialog::onDeactivate()
{
    m_network.detach();
}

void RegisterDialog::onBack()
{
    if (canSubmit() && !getUIManager()->open<LoginDialog>().expired())
        close();
}

void RegisterDialog::onClickBackButton(EventContext*)
{
    onBack();
}

void RegisterDialog::onUpdate(float)
{
    if (m_waitingForGateway && !getUIManager()->backBlocked())
    {
        const auto generation = *m_waitingForGateway;
        m_waitingForGateway.reset();
        const auto& app = AppContext::get();
        if (app.gatewayAuthenticated() && app.gameSession()->party.identity().generation == generation && canSubmit())
            onClickRegisterButton(nullptr);
    }
}

void RegisterDialog::onClickRegisterButton(EventContext*)
{
    if (m_waitingForGateway || !m_registerPending.expired() || !canSubmit())
        return;

    auto usernameInput        = this->getChild<GComponent>("usernameInput")->getChild("input")->as<GTextInput>();
    auto passwordInput        = this->getChild<GComponent>("passwordInput")->getChild("input")->as<GTextInput>();
    auto confirmPasswordInput = this->getChild<GComponent>("confirmPasswordInput")->getChild("input")->as<GTextInput>();

    auto username        = usernameInput->getText();
    auto password        = passwordInput->getText();
    auto confirmPassword = confirmPasswordInput->getText();

    if (username.empty() || password.empty())
    {
        MessageDialog::show("请输入账号和密码");
        return;
    }

    if (password != confirmPassword)
    {
        MessageDialog::show("两次密码输入不一致");
        return;
    }

    if (!AppContext::get().gatewayAuthenticated())
    {
        m_waitingForGateway = AppContext::get().gameSession()->party.identity().generation;
        AppContext::get().retryConnection();
        return;
    }

    PB::Game::RegisterReq req;
    req.set_account(username);
    req.set_password(password);
    req.set_nickname(username);

    const auto attempt = std::make_shared<int>(0);
    m_registerPending = attempt;
    m_network.call(req, [weak = weak_from_this(), attempt, identity = AppContext::get().gameSession()->party.identity()](
                            const PB::Game::RegisterResp* resp, std::string_view error) {
        const auto dialog = std::static_pointer_cast<RegisterDialog>(weak.lock());
        if (!dialog || dialog->m_registerPending.lock() != attempt || !dialog->canSubmit() ||
            !AppContext::get().gatewayAuthenticated() || AppContext::get().gameSession()->party.identity() != identity)
            return;
        dialog->m_registerPending.reset();
        if (!resp)
        {
            MessageDialog::showNetErr(error);
            return;
        }

        if (resp->code() == 0)
        {
            dialog->onBack();
            MessageDialog::show("注册成功，请登录");
        }
        else
        {
            AXLOGW("Register failed, code={}", resp->code());
            MessageDialog::show(resp->message().empty() ? "注册失败" : resp->message());
        }
    });
}

}  // namespace gameui
