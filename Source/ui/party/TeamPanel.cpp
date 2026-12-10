#include "ui/party/TeamPanel.h"

#include "AppContext.h"
#include "model/GameSessionModel.h"
#include "ui/party/PartyPermissions.h"
#include "ui/widgets/common/MessageDialog.h"

#include <fmt/format.h>

#include <utility>

namespace gameui
{

namespace
{
// TeamMemberItem 一行的绑定句柄；浏览详情与我的队伍两处共用。
struct MemberRow
{
    GComponent* item = nullptr;
    GTextField* nameText = nullptr;
    GTextField* statusText = nullptr;
    GTextField* leaderMark = nullptr;
    GButton* transferButton = nullptr;
};

// 从成员列表池取一行并绑定子节点契约。
MemberRow takeMemberRow(GList* list)
{
    MemberRow row;
    row.item = list->addItemFromPool()->as<GComponent>();
    row.nameText = row.item->getChild("memberNameText")->as<GTextField>();
    row.statusText = row.item->getChild("memberStatusText")->as<GTextField>();
    row.leaderMark = row.item->getChild("leaderMark")->as<GTextField>();
    row.transferButton = row.item->getChild("transferCaptainButton")->as<GButton>();
    row.transferButton->setVisible(false);
    row.leaderMark->setVisible(false);
    return row;
}

// UIWidget 的 enable_shared_from_this 以基类实例化；派生类取自身弱引用需静态下转。
template <typename Derived>
std::weak_ptr<Derived> weakSelf(UIWidget* self)
{
    return std::static_pointer_cast<Derived>(self->shared_from_this());
}
}  // namespace

InvitePlayerDialog::InvitePlayerDialog() = default;

InvitePlayerDialog::~InvitePlayerDialog() = default;

void InvitePlayerDialog::onCreate()
{
    auto* content = getContent();
    m_loadController = content->getController("load");
    m_playerList = content->getChild("onlinePlayerList")->as<GList>();
    m_statusText = content->getChild("inviteStatusText")->as<GTextField>();

    addClickListener(getChild<GButton>("closeButton"), [this](EventContext*) { close(); });
    addClickListener(getChild<GButton>("refreshPlayersButton"), [this](EventContext*) { refreshPlayers(); });
    refreshPlayers();
}

void InvitePlayerDialog::refreshPlayers()
{
    m_loadController->setSelectedPage("loading");
    std::weak_ptr<InvitePlayerDialog> weak = weakSelf<InvitePlayerDialog>(this);
    AppContext::get().partyClient()->listEligiblePlayers(
        [weak](bool ok, std::vector<PartyEligiblePlayer> players) {
            auto self = weak.lock();
            if (!self)
                return;
            if (!ok)
            {
                self->m_loadController->setSelectedPage("error");
                return;
            }
            self->m_players = std::move(players);
            self->m_loadController->setSelectedPage(self->m_players.empty() ? "empty" : "ready");
            self->m_playerList->removeChildrenToPool();
            self->m_playerList->getItemPool()->clear();
            self->m_inviteRows.clear();
            // 行代随重建推进：RPC 回执只作用于仍在本代列表上的行。
            ++self->m_inviteListGeneration;
            for (const auto& player : self->m_players)
            {
                auto* item = self->m_playerList->addItemFromPool()->as<GComponent>();
                item->getChild("playerNameText")->as<GTextField>()->setText(player.displayName);
                item->getChild("playerStatusText")->as<GTextField>()->setText(fmt::format("Lv.{}", player.level));
                auto* inviteController = item->getController("invite");
                inviteController->setSelectedPage(self->m_invitedTargets.contains(player.playerId) ? "invited"
                                                                                                   : "available");
                self->m_inviteRows.push_back(InviteRowBinding{player.playerId, item, inviteController});
                const PartyPlayerId target = player.playerId;
                std::weak_ptr<InvitePlayerDialog> rowWeak = weak;
                self->addClickListener(item->getChild("invitePlayerButton")->as<GButton>(),
                                       [rowWeak, target](EventContext*) {
                                           auto rowSelf = rowWeak.lock();
                                           if (!rowSelf)
                                               return;
                                           // 点击时按目标重解当代行，绝不沿用捕获的行指针。
                                           if (auto* row = rowSelf->findInviteRow(target))
                                               row->inviteController->setSelectedPage("sending");
                                           rowSelf->invite(target);
                                       });
            }
        });
}

// 按目标找当前代的邀请行；行只在两次重建之间有效。
InvitePlayerDialog::InviteRowBinding* InvitePlayerDialog::findInviteRow(PartyPlayerId target)
{
    for (auto& row : m_inviteRows)
        if (row.target == target)
            return &row;
    return nullptr;
}

void InvitePlayerDialog::invite(PartyPlayerId target)
{
    // 同一目标只保留一条在途邀请。
    if (!m_pendingInvites.insert(target).second)
        return;
    auto* client = AppContext::get().partyClient();
    if (!client)
    {
        m_pendingInvites.erase(target);
        return;
    }
    const std::uint64_t generation = m_inviteListGeneration;
    std::weak_ptr<InvitePlayerDialog> weak = weakSelf<InvitePlayerDialog>(this);
    client->invitePlayer(target, [weak, target, generation](const PartyOpResult& result) {
        auto self = weak.lock();
        if (!self)
            return;
        self->m_pendingInvites.erase(target);
        // 行状态按目标重解当代行；列表已重建时不碰旧行。
        if (generation == self->m_inviteListGeneration)
            if (auto* row = self->findInviteRow(target))
                row->inviteController->setSelectedPage(result.accepted() ? "invited" : "available");
        if (result.accepted())
        {
            self->m_invitedTargets.insert(target);
            self->m_statusText->setText("已发出邀请");
            return;
        }
        AXLOGW("InvitePlayerDialog: invite rejected (code={}, message={})", result.code, result.message);
        self->m_statusText->setText(partyUserText(result, "邀请发送失败"));
    });
}

TeamPanel::TeamPanel() = default;

TeamPanel::~TeamPanel() = default;

GComponent* TeamPanel::onCreatePanelContent()
{
    return UIPackage::createObject("Screen_Town", "TeamMainPanel")->as<GComponent>();
}

void TeamPanel::onCreate()
{
    auto* content = getContent();
    m_modeController = content->getController("mode");
    m_statusText = content->getChild("statusText")->as<GTextField>();

    addClickListener(content->getChild("closeButton")->as<GButton>(), [this](EventContext*) { close(); });
    addClickListener(content->getChild("browseTab")->as<GButton>(), [this](EventContext*) { setMode("browse"); });
    addClickListener(content->getChild("createTab")->as<GButton>(), [this](EventContext*) { setMode("create"); });
    addClickListener(content->getChild("myTeamTab")->as<GButton>(), [this](EventContext*) { setMode("manage"); });

    // 浏览页：列表 + 详情。
    auto* browseView = content->getChild("browseView")->as<GComponent>();
    m_browseLoadController = browseView->getController("load");
    m_teamList = browseView->getChild("teamList")->as<GList>();
    addClickListener(browseView->getChild("refreshButton")->as<GButton>(),
                     [this](EventContext*) { refreshBrowse(); });

    m_detailView = browseView->getChild("teamDetail")->as<GComponent>();
    m_selectionController = m_detailView->getController("selection");
    m_joinController = m_detailView->getController("join");
    m_detailNameText = m_detailView->getChild("teamNameText")->as<GTextField>();
    m_detailCountText = m_detailView->getChild("memberCountText")->as<GTextField>();
    m_detailLeaderText = m_detailView->getChild("leaderNameText")->as<GTextField>();
    m_detailMemberList = m_detailView->getChild("memberList")->as<GList>();
    addClickListener(m_detailView->getChild("requestToJoinButton")->as<GButton>(),
                     [this](EventContext*) { onClickRequestJoin(); });
    m_selectionController->setSelectedPage("empty");

    // 创建页：队伍名输入 + 提交。
    auto* createView = content->getChild("createView")->as<GComponent>();
    m_createStateController = createView->getController("state");
    m_nameInput = createView->getChild("teamNameInput")->as<GComponent>()->getChild("title")->as<GTextInput>();
    addClickListener(createView->getChild("createTeamButton")->as<GButton>(),
                     [this](EventContext*) { onClickCreate(); });

    // 我的队伍页：成员 + 离队 + 邀请 + 审批。
    auto* manageView = content->getChild("manageView")->as<GComponent>();
    m_membershipController = manageView->getController("membership");
    m_manageNameText = manageView->getChild("teamNameText")->as<GTextField>();
    m_manageCountText = manageView->getChild("memberCountText")->as<GTextField>();
    m_manageMemberList = manageView->getChild("memberList")->as<GList>();
    addClickListener(manageView->getChild("leaveTeamButton")->as<GButton>(), [this](EventContext*) {
        auto* client = AppContext::get().partyClient();
        if (!client)
            return;
        std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
        client->leaveParty([weak](const PartyOpResult& result) {
            auto self = weak.lock();
            if (!self)
                return;
            if (result.accepted())
                return;
            AXLOGW("TeamPanel: leaveParty rejected (code={}, message={})", result.code, result.message);
            self->showStatus(partyUserText(result, "退出队伍失败"));
        });
    });
    addClickListener(manageView->getChild("invitePlayersButton")->as<GButton>(),
                     [this](EventContext*) { getUIManager()->open<InvitePlayerDialog>(); });

    m_joinRequestPanel = manageView->getChild("joinRequestPanel")->as<GComponent>();
    m_requestsLoadController = m_joinRequestPanel->getController("load");
    m_joinRequestList = m_joinRequestPanel->getChild("joinRequestList")->as<GList>();
    m_requestCountText = m_joinRequestPanel->getChild("requestCountText")->as<GTextField>();
    addClickListener(m_joinRequestPanel->getChild("refreshRequestsButton")->as<GButton>(),
                     [this](EventContext*) { refreshJoinRequests(); });

    setMode("browse");
    refreshBrowse();
    refreshCreateState();
    refreshManageFromSession();
    m_lastSessionSequence = AppContext::get().gameSession()->party.changeSequence();
}

void TeamPanel::onUpdate(float)
{
    auto* model = AppContext::get().gameSession();
    if (!model)
        return;
    const std::uint64_t sequence = model->party.changeSequence();
    if (sequence == m_lastSessionSequence)
        return;
    m_lastSessionSequence = sequence;
    refreshCreateState();
    refreshManageFromSession();
    // 未决申请（受理/被拒）变化时同步详情页按钮状态。
    updateJoinPage();
}

void TeamPanel::setMode(const char* page)
{
    m_modeController->setSelectedPage(page);
    if (m_modeController->getSelectedPage() == "manage")
        refreshManageFromSession();
}

void TeamPanel::showStatus(std::string text)
{
    m_statusText->setText(std::move(text));
}

void TeamPanel::refreshBrowse()
{
    m_browseLoadController->setSelectedPage("loading");
    m_selectedBrowse = -1;
    m_selectionController->setSelectedPage("empty");
    std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
    AppContext::get().partyClient()->listParties([weak](bool ok, std::vector<PartySummary> entries) {
        auto self = weak.lock();
        if (!self)
            return;
        if (!ok)
        {
            self->m_browseLoadController->setSelectedPage("error");
            return;
        }
        self->m_browseEntries = std::move(entries);
        self->m_browseLoadController->setSelectedPage(self->m_browseEntries.empty() ? "empty" : "ready");
        self->m_teamList->removeChildrenToPool();
        self->m_teamList->getItemPool()->clear();
        for (size_t index = 0; index < self->m_browseEntries.size(); ++index)
        {
            const PartySummary& summary = self->m_browseEntries[index];
            auto* item = self->m_teamList->addItemFromPool()->as<GButton>();
            item->getChild("teamNameText")->as<GTextField>()->setText(summary.name);
            item->getChild("memberCountText")->as<GTextField>()->setText(
                fmt::format("{}/{}", summary.memberCount, kPartyCapacity));
            item->getChild("leaderNameText")->as<GTextField>()->setText(fmt::format("队长：{}", summary.leaderName));
            const size_t selected = index;
            std::weak_ptr<TeamPanel> rowWeak = weak;
            self->addClickListener(item, [rowWeak, selected](EventContext*) {
                // 弱引用捕获：监听器挂在面板自己的控件树上，强引用会造成自保活泄漏。
                if (auto locked = rowWeak.lock())
                    locked->selectBrowseEntry(static_cast<int>(selected));
            });
        }
    });
}

void TeamPanel::selectBrowseEntry(int index)
{
    if (index < 0 || index >= static_cast<int>(m_browseEntries.size()))
        return;
    m_selectedBrowse = index;
    m_inspected.reset();
    refreshDetail();
    // 摘要只有人数；成员列表向 game 服查详情。
    requestInspect(m_browseEntries[static_cast<size_t>(index)].partyId);
}

void TeamPanel::requestInspect(PartyId partyId)
{
    m_inspectedPartyId = partyId;
    std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
    AppContext::get().partyClient()->inspectParty(
        partyId, [weak, partyId](bool ok, std::optional<PartyState> party) {
            auto self = weak.lock();
            if (!self)
                return;
            // 迟到回执：选中项已切换时丢弃。
            if (self->m_selectedBrowse < 0 || self->m_selectedBrowse >= static_cast<int>(self->m_browseEntries.size()) ||
                self->m_browseEntries[static_cast<size_t>(self->m_selectedBrowse)].partyId != partyId)
                return;
            if (ok && party)
            {
                self->m_inspected = std::move(party);
                self->refreshDetail();
            }
            else
            {
                // 详情不可用：保留摘要信息，清空成员列表并锁定申请按钮。
                self->m_joinController->setSelectedPage("unavailable");
                self->m_detailMemberList->removeChildrenToPool();
                self->m_detailMemberList->getItemPool()->clear();
                self->showStatus("队伍详情暂时无法获取");
            }
        });
}

void TeamPanel::refreshDetail()
{
    if (m_selectedBrowse < 0 || m_selectedBrowse >= static_cast<int>(m_browseEntries.size()))
    {
        m_selectionController->setSelectedPage("empty");
        return;
    }
    const PartySummary& summary = m_browseEntries[static_cast<size_t>(m_selectedBrowse)];
    m_selectionController->setSelectedPage("selected");
    m_detailNameText->setText(summary.name);
    m_detailCountText->setText(fmt::format("{}/{}", summary.memberCount, kPartyCapacity));
    m_detailLeaderText->setText(fmt::format("队长：{}", summary.leaderName));
    if (m_inspected)
        rebuildDetailMembers(*m_inspected);
    else
    {
        m_detailMemberList->removeChildrenToPool();
        m_detailMemberList->getItemPool()->clear();
    }
    updateJoinPage();
}

void TeamPanel::updateJoinPage()
{
    if (m_selectedBrowse < 0 || m_selectedBrowse >= static_cast<int>(m_browseEntries.size()))
        return;
    const PartySummary& summary = m_browseEntries[static_cast<size_t>(m_selectedBrowse)];
    // 在副本或满员的队伍不可申请；本会话已有未决申请时停在 pending 页。
    if (summary.inDungeon || summary.memberCount >= static_cast<std::int32_t>(kPartyCapacity))
    {
        m_joinController->setSelectedPage("unavailable");
        return;
    }
    const auto& pendingJoin = AppContext::get().gameSession()->party.pendingJoin();
    if (pendingJoin && pendingJoin->partyId == summary.partyId)
        m_joinController->setSelectedPage("pending");
    else if (m_joinController->getSelectedPage() != "submitting")
        m_joinController->setSelectedPage("available");
}

void TeamPanel::rebuildDetailMembers(const PartyState& party)
{
    m_detailMemberList->removeChildrenToPool();
    m_detailMemberList->getItemPool()->clear();
    for (const auto& member : party.members)
    {
        MemberRow row = takeMemberRow(m_detailMemberList);
        row.nameText->setText(member.displayName);
        row.statusText->setText(fmt::format("Lv.{}", member.level));
        row.leaderMark->setVisible(member.playerId == party.leaderPlayerId);
    }
}

void TeamPanel::onClickRequestJoin()
{
    if (m_selectedBrowse < 0 || m_selectedBrowse >= static_cast<int>(m_browseEntries.size()))
        return;
    const PartyId partyId = m_browseEntries[static_cast<size_t>(m_selectedBrowse)].partyId;
    if (m_joinController->getSelectedPage() != "available")
        return;
    m_joinController->setSelectedPage("submitting");
    std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
    AppContext::get().partyClient()->requestJoin(
        partyId, [weak](const PartyOpResult& result) {
            auto self = weak.lock();
            if (!self)
                return;
            if (result.accepted())
            {
                // 受理后停在 pending 页，入队与否由队长审批与状态推送决定。
                self->m_joinController->setSelectedPage("pending");
                return;
            }
            AXLOGW("TeamPanel: requestJoin rejected (code={}, message={})", result.code, result.message);
            self->m_joinController->setSelectedPage("available");
            MessageDialog::show(partyUserText(result, "申请加入失败"));
        });
}

void TeamPanel::onClickCreate()
{
    const std::string name = m_nameInput->getText();
    if (name.empty())
    {
        MessageDialog::show("请输入队伍名称");
        return;
    }
    if (m_createStateController->getSelectedPage() == "submitting")
        return;
    m_createStateController->setSelectedPage("submitting");
    std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
    AppContext::get().partyClient()->createParty(name, [weak, name](const PartyOpResult& result) {
        auto self = weak.lock();
        if (!self)
            return;
        if (result.accepted())
        {
            // 受理即回 idle；队伍快照由状态推送落地后经 onUpdate 自动进管理页。
            self->m_createStateController->setSelectedPage("idle");
            self->m_nameInput->setText("");
            return;
        }
        AXLOGW("TeamPanel: createParty rejected (code={}, message={})", result.code, result.message);
        self->m_createStateController->setSelectedPage("error");
        self->showStatus(partyUserText(result, "创建队伍失败"));
    });
}

void TeamPanel::refreshCreateState()
{
    auto* model = AppContext::get().gameSession();
    if (!model)
        return;
    // 有效成员关系（墓碑不算）时创建页固定在 unavailable（文案「你已加入队伍」）。
    if (partyActive(model->party.state()))
        m_createStateController->setSelectedPage("unavailable");
    else if (m_createStateController->getSelectedPage() != "submitting")
        m_createStateController->setSelectedPage("idle");
}

void TeamPanel::refreshManageFromSession()
{
    auto* model = AppContext::get().gameSession();
    if (!model)
        return;
    const PartyState& state = model->party.state();
    if (!partyActive(state))
    {
        // 墓碑/空态都按未入队呈现；墓碑只用于拒收旧快照。
        m_membershipController->setSelectedPage("none");
        return;
    }
    const PartyPlayerId local{model->account.playerID};
    const bool captain = state.leaderPlayerId == local;
    m_membershipController->setSelectedPage(captain ? "captain" : "member");
    m_manageNameText->setText(state.name);
    m_manageCountText->setText(fmt::format("{}/{}", state.members.size(), kPartyCapacity));
    rebuildManageMembers();
    if (captain)
        refreshJoinRequests();
}

void TeamPanel::rebuildManageMembers()
{
    auto* model = AppContext::get().gameSession();
    const PartyState& state = model->party.state();
    const PartyPlayerId local{model->account.playerID};
    m_manageMemberList->removeChildrenToPool();
    m_manageMemberList->getItemPool()->clear();
    for (const auto& member : state.members)
    {
        MemberRow row = takeMemberRow(m_manageMemberList);
        row.nameText->setText(member.displayName);
        row.statusText->setText(fmt::format("Lv.{}", member.level));
        row.leaderMark->setVisible(member.playerId == state.leaderPlayerId);
        if (canTransferPartyLeadership(state, local, member.playerId))
        {
            row.transferButton->setVisible(true);
            std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
            const PartyPlayerId target = member.playerId;
            addClickListener(row.transferButton, [weak, target](EventContext*) {
                auto self = weak.lock();
                if (!self)
                    return;
                AppContext::get().partyClient()->transferCaptain(
                    target, [weak, target](const PartyOpResult& result) {
                        auto inner = weak.lock();
                        if (!inner)
                            return;
                        if (result.accepted())
                        {
                            // 新队长身份由回执快照权威下发，本地不改写。
                            AXLOGI("TeamPanel: captain transferred to {}", target.value);
                            return;
                        }
                        AXLOGW("TeamPanel: transferCaptain rejected (code={}, message={})", result.code,
                               result.message);
                        inner->showStatus(partyUserText(result, "转让队长失败"));
                    });
            });
        }
    }
}

void TeamPanel::refreshJoinRequests()
{
    // 审批面板只在队长页可见；成员页不呈现队列。
    if (m_membershipController->getSelectedPage() != "captain")
        return;
    const auto& queue = AppContext::get().gameSession()->party.joinRequests();
    m_requestCountText->setText(fmt::format("待审批 {}", queue.size()));
    m_joinRequestRows.clear();
    m_joinRequestList->removeChildrenToPool();
    m_joinRequestList->getItemPool()->clear();
    m_requestsLoadController->setSelectedPage(queue.empty() ? "empty" : "ready");
    // 行代随重建推进：RPC 回执只作用于仍在本代列表上的行。
    ++m_joinRequestGeneration;
    for (const auto& request : queue)
    {
        auto* item = m_joinRequestList->addItemFromPool()->as<GComponent>();
        item->getChild("applicantNameText")->as<GTextField>()->setText(request.applicant.displayName);
        // 推送不携带申请时间；该位展示等级事实。
        item->getChild("requestTimeText")->as<GTextField>()->setText(fmt::format("Lv.{}", request.applicant.level));
        auto* stateController = item->getController("state");
        stateController->setSelectedPage("pending");
        const std::uint64_t generation = m_joinRequestGeneration;
        m_joinRequestRows.push_back(RequestRowBinding{request.requestId, item, stateController});
        std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
        const PartyJoinRequest rowRequest = request;
        auto respond = [weak, generation, rowRequest](bool approve) {
            auto self = weak.lock();
            if (!self)
                return;
            // 点击时行仍存活，立即投影 processing。
            if (generation == self->m_joinRequestGeneration)
                if (auto* row = self->findRequestRow(rowRequest.requestId))
                    row->stateController->setSelectedPage("processing");
            AppContext::get().partyClient()->approveJoinRequest(
                rowRequest, approve, [weak, generation, rowRequest, approve](const PartyOpResult& result) {
                    auto inner = weak.lock();
                    if (!inner)
                        return;
                    if (result.accepted())
                    {
                        // 成员变更由回执快照/推送权威下发；队列行经序列变化整体重排。
                        AXLOGI("TeamPanel: join request {} {} by captain", rowRequest.requestId,
                               approve ? "approved" : "rejected");
                        return;
                    }
                    AXLOGW("TeamPanel: join request {} rejected by server (code={}, message={})",
                           rowRequest.requestId, result.code, result.message);
                    inner->showStatus(partyUserText(result, approve ? "同意入队申请失败" : "拒绝入队申请失败"));
                    // 只有仍在本代的行才回退 pending；列表已重建时由重建状态呈现。
                    if (generation == inner->m_joinRequestGeneration)
                        if (auto* row = inner->findRequestRow(rowRequest.requestId))
                            row->stateController->setSelectedPage("pending");
                });
        };
        addClickListener(item->getChild("approveRequestButton")->as<GButton>(),
                                [respond](EventContext*) { respond(true); });
        addClickListener(item->getChild("rejectRequestButton")->as<GButton>(),
                               [respond](EventContext*) { respond(false); });
    }
}

// 按申请编号找当前代的行绑定；行只在两次重建之间有效。
TeamPanel::RequestRowBinding* TeamPanel::findRequestRow(std::uint64_t requestId)
{
    for (auto& row : m_joinRequestRows)
        if (row.requestId == requestId)
            return &row;
    return nullptr;
}

}  // namespace gameui
