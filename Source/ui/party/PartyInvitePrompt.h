#pragma once

#include "ui/core/UIWidget.h"
#include "ui/party/PartyState.h"

namespace fairygui
{
class GController;
}

namespace gameui
{

// 组队邀请弹窗：绑定 Screen_Town 包的 TeamInvitePrompt 组件。
// 接受/拒绝都提交 game 服裁可；结果回执前按钮锁定在 processing 页。
class PartyInvitePrompt : public UIWidget
{
public:
    explicit PartyInvitePrompt(PartyInvitation invitation);
    ~PartyInvitePrompt() override;

protected:
    std::vector<std::string> getPackages() const override { return {"UI/Common_Base", "UI/Screen_Town"}; }
    GComponent* onCreateContent() override { return createCenteredComponent("Screen_Town", "TeamInvitePrompt"); }
    void onCreate() override;
    void onUpdate(float dt) override;

private:
    // accept=true 接受邀请，false 拒绝；两者都等服务端回执。
    void respond(bool accept);
    // 关闭弹窗并让会话忘掉该邀请，避免重复弹窗。
    void dismiss();

    PartyInvitation m_invitation;
    fairygui::GController* m_stateController = nullptr;
    bool m_dismissed = false;
};

}  // namespace gameui
