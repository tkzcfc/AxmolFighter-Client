#pragma once

#include "net/NetAgent.h"
#include "ui/widgets/common/Dialog.h"

#include <optional>

namespace gameui
{

class RegisterDialog : public Dialog
{
public:
    RegisterDialog()
    {
        m_options.hasBackground  = false;
        m_options.draggable      = false;
        m_options.fullscreen     = false;
        m_options.closeOnClickBg = false;
        m_playAnimation          = false;
    }

    virtual ~RegisterDialog() = default;

protected:
    virtual std::vector<std::string> getPackages() const override { return {"UI/Screen_Login"}; }

    virtual GComponent* onCreateContent() override { return createCenteredComponent("Screen_Login", "RegisterDialog"); }

    virtual void onCreate() override;
    void onDeactivate() override;
    void onBack() override;
    void onUpdate(float dt) override;

    void onClickBackButton(EventContext* context);

    void onClickRegisterButton(EventContext* context);

private:
    bool canSubmit() const;
    net::NetAgent m_network;
    std::weak_ptr<const void> m_registerPending;
    std::optional<uint64_t> m_waitingForGateway;
};

}  // namespace gameui
