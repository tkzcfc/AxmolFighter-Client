#include "ui/party/TeamPanel.h"

#include "AppContext.h"
#include "model/GameSessionModel.h"
#include "ui/party/PartyPermissions.h"
#include "ui/widgets/common/MessageDialog.h"

#include <fmt/format.h>

#include <algorithm>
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
    GButton* kickOfflineButton = nullptr;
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
    row.kickOfflineButton = row.item->getChild("kickOfflineButton")->as<GButton>();
    row.transferButton->setTitle("转让队长");
    row.transferButton->setVisible(false);
    row.kickOfflineButton->setTitle("移除队员");
    row.kickOfflineButton->setVisible(false);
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

void InvitePlayerDialog::onUpdate(float)
{
    if (AppContext::get().gameSession()->party.changeSequence() != m_lastSessionSequence)
        refreshInviteRows();
}

void InvitePlayerDialog::refreshPlayers()
{
    m_loadController->setSelectedPage("loading");
    std::weak_ptr<InvitePlayerDialog> weak = weakSelf<InvitePlayerDialog>(this);
    AppContext::get().partyClient()->listEligiblePlayers(
        [weak](bool ok, std::vector<PartyEligiblePlayer> players) {
            auto self = weak.lock();
            if (!self || !self->getContent())
                return;
            if (!ok)
            {
                self->m_loadController->setSelectedPage("error");
                return;
            }
            self->rebuildPlayerRows(std::move(players));
        });
}

void InvitePlayerDialog::rebuildPlayerRows(std::vector<PartyEligiblePlayer> players)
{
    m_players = std::move(players);
    m_loadController->setSelectedPage(m_players.empty() ? "empty" : "ready");
    m_inviteRows.clear();
    ++m_inviteListGeneration;
    m_playerList->removeChildrenToPool();
    m_playerList->getItemPool()->clear();
    for (const auto& player : m_players)
    {
        auto* item = m_playerList->addItemFromPool()->as<GComponent>();
        item->getChild("playerNameText")->as<GTextField>()->setText(player.displayName);
        item->getChild("playerStatusText")->as<GTextField>()->setText(
            fmt::format("职业{} · 转职{} · Lv.{} · 在线", player.classId, player.professionId, player.level));
        auto* inviteController = item->getController("invite");
        m_inviteRows.push_back(InviteRowBinding{player.playerId, inviteController});
        const PartyPlayerId target = player.playerId;
        const std::uint64_t generation = m_inviteListGeneration;
        std::weak_ptr<InvitePlayerDialog> rowWeak = weakSelf<InvitePlayerDialog>(this);
        addClickListener(item->getChild("invitePlayerButton")->as<GButton>(),
                         [rowWeak, target, generation](EventContext*) {
                             auto self = rowWeak.lock();
                             if (!self || generation != self->m_inviteListGeneration)
                                 return;
                             self->invite(target);
                         });
    }
    refreshInviteRows();
}

void InvitePlayerDialog::refreshInviteRows()
{
    const auto& party = AppContext::get().gameSession()->party;
    for (const auto& row : m_inviteRows)
    {
        switch (party.invitationStatus(row.target))
        {
        case PartyInvitationStatus::Available:
            row.inviteController->setSelectedPage(
                partyCanRecruit(party.state(), party.identity().playerId) && !party.dungeonParticipation()
                    ? "available" : "unavailable");
            break;
        case PartyInvitationStatus::Sending:
            row.inviteController->setSelectedPage("sending");
            break;
        case PartyInvitationStatus::Pending:
            row.inviteController->setSelectedPage("invited");
            break;
        }
    }
    m_lastSessionSequence = party.changeSequence();
}

void InvitePlayerDialog::invite(PartyPlayerId target)
{
    auto* client = AppContext::get().partyClient();
    if (!client)
        return;
    if (client->session().invitationStatus(target) != PartyInvitationStatus::Available)
    {
        refreshInviteRows();
        return;
    }
    std::weak_ptr<InvitePlayerDialog> weak = weakSelf<InvitePlayerDialog>(this);
    client->invitePlayer(target, [weak](const PartyOpResult& result) {
        auto self = weak.lock();
        if (!self || !self->getContent())
            return;
        // 回执只重新投影当前绑定；刷新列表不会阻断在途邀请的状态收敛。
        self->refreshInviteRows();
        if (result.accepted())
        {
            self->m_statusText->setText("已发出邀请");
            return;
        }
        AXLOGW("InvitePlayerDialog: invite rejected (code={}, message={})", result.code, result.message);
        self->m_statusText->setText(partyUserText(result, "邀请发送失败"));
    });
    refreshInviteRows();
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
    refreshDetail();
}

void TeamPanel::setMode(const char* page)
{
    if (m_modeController->getSelectedPage() != page)
        ++m_modeSequence;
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
    const std::uint64_t sequence = ++m_browseRequestSequence;
    const auto identity = AppContext::get().partyClient()->session().identity();
    m_browseLoadController->setSelectedPage("loading");
    m_selectedBrowse = -1;
    m_browseEntries.clear();
    ++m_inspectRequestSequence;
    m_inspected.reset();
    m_selectionController->setSelectedPage("empty");
    std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
    AppContext::get().partyClient()->listParties([weak, sequence, identity](bool ok, std::vector<PartySummary> entries) {
        auto self = weak.lock();
        if (!self || !self->getContent() || sequence != self->m_browseRequestSequence ||
            !AppContext::get().partyClient()->session().matches(identity))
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
            self->addClickListener(item, [rowWeak, selected, sequence](EventContext*) {
                // 弱引用捕获：监听器挂在面板自己的控件树上，强引用会造成自保活泄漏。
                if (auto locked = rowWeak.lock(); locked && sequence == locked->m_browseRequestSequence)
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
    // 摘要只有人数；成员列表向 game 服查详情。
    requestInspect(m_browseEntries[static_cast<size_t>(index)].partyId);
}

void TeamPanel::requestInspect(PartyId partyId)
{
    AppContext::get().partyClient()->inspectParty(partyId, beginInspect(partyId));
}

PartyClient::InspectCallback TeamPanel::beginInspect(PartyId partyId)
{
    m_inspectedPartyId = partyId;
    m_inspected.reset();
    m_inspectIdentity = AppContext::get().partyClient()->session().identity();
    const auto identity = m_inspectIdentity;
    const std::uint64_t sequence = ++m_inspectRequestSequence;
    showStatus("");
    refreshDetail();
    std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
    return [weak, partyId, identity, sequence](bool ok, std::optional<PartyState> party) {
        auto self = weak.lock();
        if (!self || !self->getContent() || sequence != self->m_inspectRequestSequence ||
            !AppContext::get().partyClient()->session().matches(identity))
            return;
        // 同队重复查询与切走后返回也必须匹配本次选择，不能只比较队伍编号。
        if (self->m_selectedBrowse < 0 || self->m_selectedBrowse >= static_cast<int>(self->m_browseEntries.size()) ||
            self->m_browseEntries[static_cast<size_t>(self->m_selectedBrowse)].partyId != partyId)
            return;
        if (ok && party && party->partyId == partyId)
            self->m_inspected = std::move(party);
        else
        {
            // 详情不可用：保留摘要信息，清空成员列表并锁定申请按钮。
            self->m_inspected.reset();
            self->showStatus("队伍详情暂时无法获取");
        }
        self->refreshDetail();
    };
}

const PartyState* TeamPanel::selectedDetail() const
{
    if (m_selectedBrowse < 0 || m_selectedBrowse >= static_cast<int>(m_browseEntries.size()) || !m_inspected ||
        !AppContext::get().partyClient()->session().matches(m_inspectIdentity))
        return nullptr;
    const auto partyId = m_browseEntries[static_cast<size_t>(m_selectedBrowse)].partyId;
    return m_inspectedPartyId == partyId && m_inspected->partyId == partyId ? &*m_inspected : nullptr;
}

void TeamPanel::refreshDetail()
{
    if (m_selectedBrowse < 0 || m_selectedBrowse >= static_cast<int>(m_browseEntries.size()))
    {
        m_selectionController->setSelectedPage("empty");
        return;
    }
    const PartySummary& summary = m_browseEntries[static_cast<size_t>(m_selectedBrowse)];
    const PartyState* detail = selectedDetail();
    m_selectionController->setSelectedPage("selected");
    m_detailNameText->setText(detail ? detail->name : summary.name);
    m_detailCountText->setText(fmt::format("{}/{}", detail ? detail->members.size() : summary.memberCount,
                                         kPartyCapacity));
    if (detail)
    {
        const auto leader = std::find_if(detail->members.begin(), detail->members.end(),
                                        [leaderId = detail->leaderPlayerId](const PartyMemberState& member) {
                                            return member.playerId == leaderId;
                                        });
        m_detailLeaderText->setText(leader != detail->members.end() ? fmt::format("队长：{}", leader->displayName)
                                                                 : "队长信息不可用");
        rebuildDetailMembers(*detail);
    }
    else
    {
        m_detailLeaderText->setText("队长信息待确认");
        m_detailMemberList->removeChildrenToPool();
        m_detailMemberList->getItemPool()->clear();
    }
    updateJoinPage();
}

void TeamPanel::updateJoinPage()
{
    if (m_selectedBrowse < 0 || m_selectedBrowse >= static_cast<int>(m_browseEntries.size()))
        return;
    const auto& session = AppContext::get().partyClient()->session();
    const PartyState* detail = selectedDetail();
    // 摘要不能开放申请；详情未就绪、已失效或本机已入队时都保持不可用。
    if (!session.matches(session.identity()) || session.dungeonParticipation() || partyActive(session.state()) ||
        !detail || !partyCanRequestJoin(*detail))
    {
        m_joinController->setSelectedPage("unavailable");
        return;
    }
    const auto& pendingJoin = session.pendingJoin();
    if (pendingJoin && pendingJoin->partyId == detail->partyId)
        m_joinController->setSelectedPage("pending");
    else if (m_joinSubmitting && session.matches(m_joinIdentity) && m_joinPartyId == detail->partyId)
        m_joinController->setSelectedPage("submitting");
    else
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
        row.statusText->setText(fmt::format("职业{} · 转职{} · Lv.{} · {}", member.classId, member.professionId,
                                           member.level, member.online ? "在线" : "离线"));
        row.leaderMark->setVisible(member.playerId == party.leaderPlayerId);
    }
}

void TeamPanel::onClickRequestJoin()
{
    if (getState() != UIState::Visible || m_modeController->getSelectedPage() != "browse" ||
        m_selectedBrowse < 0 || m_selectedBrowse >= static_cast<int>(m_browseEntries.size()))
        return;
    const PartyId partyId = m_browseEntries[static_cast<size_t>(m_selectedBrowse)].partyId;
    updateJoinPage();
    if (m_joinController->getSelectedPage() != "available")
        return;
    AppContext::get().partyClient()->requestJoin(partyId, beginJoinRequest(partyId));
}

PartyClient::OpCallback TeamPanel::beginJoinRequest(PartyId partyId)
{
    m_joinPartyId = partyId;
    m_joinIdentity = AppContext::get().partyClient()->session().identity();
    m_joinSubmitting = true;
    const auto identity = m_joinIdentity;
    const std::uint64_t sequence = ++m_joinRequestSequence;
    const std::uint64_t selection = m_inspectRequestSequence;
    updateJoinPage();
    std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
    return [weak, partyId, identity, sequence, selection](const PartyOpResult& result) {
        auto self = weak.lock();
        if (!self || !self->getContent() || sequence != self->m_joinRequestSequence ||
            !AppContext::get().partyClient()->session().matches(identity))
            return;
        self->m_joinSubmitting = false;
        // 回执只结束在途状态；入队、审批待决和过期均以此刻模型为准。
        self->updateJoinPage();
        if (result.accepted())
            return;
        AXLOGW("TeamPanel: requestJoin rejected (code={}, message={})", result.code, result.message);
        const auto* detail = self->selectedDetail();
        if (selection == self->m_inspectRequestSequence && self->m_modeController->getSelectedPage() == "browse" &&
            detail && detail->partyId == partyId)
            MessageDialog::show(partyUserText(result, "申请加入失败"));
    };
}

void TeamPanel::onClickCreate()
{
    if (getState() != UIState::Visible || m_modeController->getSelectedPage() != "create")
        return;
    refreshCreateState();
    if (m_createStateController->getSelectedPage() == "submitting" ||
        m_createStateController->getSelectedPage() == "unavailable")
        return;
    const std::string name = m_nameInput->getText();
    if (name.empty())
    {
        MessageDialog::show("请输入队伍名称");
        return;
    }
    AppContext::get().partyClient()->createParty(name, beginCreateRequest());
}

PartyClient::OpCallback TeamPanel::beginCreateRequest()
{
    m_createIdentity = AppContext::get().partyClient()->session().identity();
    m_createSubmitting = true;
    const auto identity = m_createIdentity;
    const std::uint64_t sequence = ++m_createRequestSequence;
    const std::uint64_t navigation = m_modeSequence;
    const std::string name = m_nameInput->getText();
    refreshCreateState();
    std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
    return [weak, identity, sequence, navigation, name](const PartyOpResult& result) {
        auto self = weak.lock();
        if (!self || !self->getContent() || sequence != self->m_createRequestSequence ||
            !AppContext::get().partyClient()->session().matches(identity))
            return;
        self->m_createSubmitting = false;
        self->refreshCreateState();
        if (result.accepted())
        {
            if (self->m_nameInput->getText() == name)
                self->m_nameInput->setText("");
            if (navigation == self->m_modeSequence && self->m_modeController->getSelectedPage() == "create" &&
                partyActive(AppContext::get().partyClient()->session().state()))
                self->setMode("manage");
            return;
        }
        AXLOGW("TeamPanel: createParty rejected (code={}, message={})", result.code, result.message);
        if (!partyActive(AppContext::get().partyClient()->session().state()))
            self->m_createStateController->setSelectedPage("error");
        self->showStatus(partyUserText(result, "创建队伍失败"));
    };
}

void TeamPanel::refreshCreateState()
{
    auto* model = AppContext::get().gameSession();
    if (!model)
        return;
    // 有效成员关系（墓碑不算）时创建页固定在 unavailable（文案「你已加入队伍」）。
    if (!model->party.matches(model->party.identity()) || partyActive(model->party.state()))
        m_createStateController->setSelectedPage("unavailable");
    else if (m_createSubmitting && model->party.matches(m_createIdentity))
        m_createStateController->setSelectedPage("submitting");
    else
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
    m_manageCountText->setText(fmt::format("{}/{} · 在线{}", state.members.size(), kPartyCapacity, partyOnlineCount(state)));
    rebuildManageMembers();
    auto* manage = getContent()->getChild("manageView")->as<GComponent>();
    manage->getChild("invitePlayersButton")->setTouchable(
        partyCanRecruit(state, local) && !model->party.dungeonParticipation());
    m_joinRequestPanel->setVisible(partyCanRecruit(state, local) && !model->party.dungeonParticipation());
    if (captain)
        refreshJoinRequests();
    showStatus(partyOnlineCount(state) != state.members.size() ? "有离线队员，无法开始新副本" : "");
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
        row.statusText->setText(fmt::format("职业{} · 转职{} · Lv.{} · {}", member.classId, member.professionId,
                                           member.level, member.online ? "在线" : "离线"));
        row.leaderMark->setVisible(member.playerId == state.leaderPlayerId);
        const bool kick = partyCanKickOffline(state, local, member.playerId);
        const bool transfer = member.online && partyOnlineCaptain(state, local) &&
                              canTransferPartyLeadership(state, local, member.playerId);
        if (transfer)
        {
            row.transferButton->setVisible(true);
            std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
            const PartyPlayerId target = member.playerId;
            const auto identity = model->party.identity();
            const auto partyId = state.partyId;
            addClickListener(row.transferButton, [weak, target, identity, partyId](EventContext*) {
                auto self = weak.lock();
                if (!self)
                    return;
                auto* client = AppContext::get().partyClient();
                if (!client->session().matches(identity) || client->session().state().partyId != partyId)
                    return;
                auto callback = [weak, target](const PartyOpResult& result) {
                        auto inner = weak.lock();
                        if (!inner)
                            return;
                        if (result.accepted())
                        {
                            // 成员和队长变更只通过权威快照落地。
                            AXLOGI("TeamPanel: captain transfer accepted target={}", target.value);
                            return;
                        }
                        AXLOGW("TeamPanel: member operation rejected (code={}, message={})", result.code,
                               result.message);
                        inner->showStatus(partyUserText(result, "转让队长失败"));
                    };
                client->transferCaptain(target, std::move(callback));
            });
        }
        if (kick)
        {
            row.kickOfflineButton->setVisible(true);
            std::weak_ptr<TeamPanel> weak = weakSelf<TeamPanel>(this);
            const PartyPlayerId target = member.playerId;
            const auto identity = model->party.identity();
            const auto partyId = state.partyId;
            addClickListener(row.kickOfflineButton, [weak, target, identity, partyId](EventContext*) {
                auto self = weak.lock();
                if (!self)
                    return;
                auto* client = AppContext::get().partyClient();
                if (!client->session().matches(identity) || client->session().state().partyId != partyId)
                    return;
                client->kickOfflineMember(target, [weak](const PartyOpResult& result) {
                    auto inner = weak.lock();
                    if (!inner)
                        return;
                    if (result.accepted())
                    {
                        AXLOGI("TeamPanel: offline member kick accepted");
                        return;
                    }
                    AXLOGW("TeamPanel: offline member kick rejected (code={}, message={})", result.code,
                           result.message);
                    inner->showStatus(partyUserText(result, "移除离线队员失败"));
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
