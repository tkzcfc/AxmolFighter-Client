#include "ui/party/PartyInvitePrompt.h"

#include "AppContext.h"
#include "ui/party/PartyClient.h"
#include "ui/widgets/common/MessageDialog.h"

#include <fmt/format.h>

namespace gameui
{

namespace
{
// UIWidget 的 enable_shared_from_this 以基类实例化；派生类取自身弱引用需静态下转。
template <typename Derived>
std::weak_ptr<Derived> weakSelf(UIWidget* self)
{
    return std::static_pointer_cast<Derived>(self->shared_from_this());
}
}  // namespace

PartyInvitePrompt::PartyInvitePrompt(PartyInvitation invitation) : m_invitation(std::move(invitation)) {}

PartyInvitePrompt::~PartyInvitePrompt() = default;

void PartyInvitePrompt::onCreate()
{
    auto* content = getContent();
    m_stateController = content->getController("state");
    // 邀请推送只携带邀请方信息：邀请方名字即展示主体，队伍名以其名义表述。
    content->getChild("leaderNameText")->as<GTextField>()->setText(m_invitation.inviterName);
    content->getChild("teamNameText")->as<GTextField>()->setText(fmt::format("{} 的队伍", m_invitation.inviterName));

    addClickListener(getChild<GButton>("acceptInviteButton"), [this](EventContext*) { respond(true); });
    addClickListener(getChild<GButton>("rejectInviteButton"), [this](EventContext*) { respond(false); });
    addClickListener(getChild<GButton>("closeButton"), [this](EventContext*) { dismiss(); });
}

void PartyInvitePrompt::onUpdate(float)
{
    const auto& invitation = AppContext::get().partyClient()->session().invitation();
    if (!invitation || invitation->invitationId != m_invitation.invitationId)
        dismiss();
}

void PartyInvitePrompt::respond(bool accept)
{
    if (m_dismissed)
        return;
    const auto& invitation = AppContext::get().partyClient()->session().invitation();
    if (!invitation || invitation->invitationId != m_invitation.invitationId)
    {
        dismiss();
        return;
    }
    if (m_stateController->getSelectedPage() == "processing")
        return;
    m_stateController->setSelectedPage("processing");

    std::weak_ptr<PartyInvitePrompt> weak = weakSelf<PartyInvitePrompt>(this);
    AppContext::get().partyClient()->respondInvitation(
        m_invitation, accept, [weak](const PartyOpResult& result) {
            auto self = weak.lock();
            if (!self || !self->getUIManager() || self->getState() == UIState::None || self->m_dismissed)
                return;
            const auto& invitation = AppContext::get().partyClient()->session().invitation();
            if (!invitation || invitation->invitationId != self->m_invitation.invitationId)
            {
                self->dismiss();
                return;
            }
            if (result.accepted())
            {
                // 回执受理即关闭：邀请作废，队伍快照由服务端推送统一刷新。
                self->dismiss();
                return;
            }
            // 回执失败留在 error 页，按钮仍可见可重试。
            self->m_stateController->setSelectedPage("error");
        });
}

void PartyInvitePrompt::dismiss()
{
    if (m_dismissed)
        return;
    m_dismissed = true;
    AppContext::get().partyClient()->dismissInvitation(m_invitation.invitationId);
    close();
}

}  // namespace gameui
