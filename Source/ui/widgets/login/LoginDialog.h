#pragma once

#include "ui/core/Navigation.h"
#include "ui/widgets/common/Dialog.h"

#include <optional>

namespace gameui
{

class LoginDialog : public Dialog
{
public:
    LoginDialog()
    {
        m_options.hasBackground  = false;
        m_options.draggable      = false;
        m_options.fullscreen     = false;
        m_options.closeOnClickBg = false;
        m_playAnimation          = false;
    }

    virtual ~LoginDialog() {}

protected:
    virtual std::vector<std::string> getPackages() const override { return {"UI/Screen_Login"}; }

    virtual GComponent* onCreateContent() override { return createCenteredComponent("Screen_Login", "LoginDialog"); }

    virtual void onCreate() override;
    void onBack() override;
    void onHide() override;
    void onUpdate(float dt) override;

    void onClickLoginButton(EventContext* context);

    void onClickToRegisterButton(EventContext* context);

private:
    bool canSubmit() const;
    void cancelLogin();
    void openLobby(uint64_t generation);

    // 取消或被重连替代时不一定收到回调，等待状态只随本次回调存活。
    std::weak_ptr<const uint64_t> m_loginPending;
    std::optional<uint64_t> m_waitingForGateway;
    NavigationTicket m_lobby;
    uint64_t m_lobbyGeneration = 0;
    GTextInput* m_usernameInput = nullptr;
    GTextInput* m_passwordInput = nullptr;
};

}  // namespace gameui
