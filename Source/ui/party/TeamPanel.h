#pragma once

#include "ui/party/PartyClient.h"
#include "ui/widgets/common/Panel.h"

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace fairygui
{
class GController;
class GList;
class GTextInput;
}  // namespace fairygui

namespace gameui
{

// 同城可邀请玩家弹窗：绑定 Screen_Town 包的 InvitePlayerPanel 组件。
class InvitePlayerDialog : public UIWidget
{
public:
    InvitePlayerDialog();
    ~InvitePlayerDialog() override;

protected:
    std::vector<std::string> getPackages() const override { return {"UI/Common_Base", "UI/Screen_Town"}; }
    GComponent* onCreateContent() override { return createCenteredComponent("Screen_Town", "InvitePlayerPanel"); }
    void onCreate() override;

private:
    void refreshPlayers();
    void invite(PartyPlayerId target);
    // 邀请行绑定：目标 + 当代行节点；行只在两次重建之间有效。
    struct InviteRowBinding
    {
        PartyPlayerId target;
        GComponent* item = nullptr;
        fairygui::GController* inviteController = nullptr;
    };
    InviteRowBinding* findInviteRow(PartyPlayerId target);
    fairygui::GController* m_loadController = nullptr;
    fairygui::GList* m_playerList = nullptr;
    GTextField* m_statusText = nullptr;
    std::vector<PartyEligiblePlayer> m_players;
    // 本次弹窗生命周期内已成功发出邀请的目标；重建列表后仍保持「已邀请」状态。
    std::set<PartyPlayerId> m_invitedTargets;
    // 发送中的邀请目标；回执后移除，防止同一目标重复提交。
    std::set<PartyPlayerId> m_pendingInvites;
    // 列表行代：回执只作用于仍在本代列表上的行。
    std::uint64_t m_inviteListGeneration = 0;
    std::vector<InviteRowBinding> m_inviteRows;
};

// 城镇组队主界面：浏览/创建/我的队伍三页，绑定 Screen_Town 包的 TeamMainPanel 组件族。
// 规则与数据全部来自 game 服；本类只发起请求并逐帧投影权威快照，绝不本地重算队伍规则。
class TeamPanel : public Panel
{
public:
    TeamPanel();
    ~TeamPanel() override;

protected:
    std::vector<std::string> getPackages() const override { return {"UI/Common_Base", "UI/Screen_Town"}; }
    GComponent* onCreatePanelContent() override;
    void onCreate() override;
    void onUpdate(float dt) override;

private:
    void setMode(const char* page);
    void showStatus(std::string text);
    void refreshBrowse();
    void selectBrowseEntry(int index);
    // 选中队伍后向 game 服请求成员详情（浏览摘要只带人数）。
    void requestInspect(PartyId partyId);
    void refreshDetail();
    void rebuildDetailMembers(const PartyState& party);
    // 按权威状态刷新详情页申请按钮（容量/在副本/本会话未决申请）。
    void updateJoinPage();
    void onClickCreate();
    void onClickRequestJoin();
    void refreshCreateState();
    void refreshManageFromSession();
    void rebuildManageMembers();
    // 审批队列是推送事实（无查询协议）：直接从会话队列投影。
    void refreshJoinRequests();
    // 审批行绑定：申请编号 + 当代行节点；行只在两次重建之间有效。
    struct RequestRowBinding
    {
        std::uint64_t requestId = 0;
        GComponent* item = nullptr;
        fairygui::GController* stateController = nullptr;
    };
    RequestRowBinding* findRequestRow(std::uint64_t requestId);

    fairygui::GController* m_modeController = nullptr;

    // 浏览页。
    fairygui::GController* m_browseLoadController = nullptr;
    fairygui::GList* m_teamList = nullptr;
    std::vector<PartySummary> m_browseEntries;
    int m_selectedBrowse = -1;
    // 最近一次详情请求对应的队伍与结果。
    PartyId m_inspectedPartyId;
    std::optional<PartyState> m_inspected;
    GComponent* m_detailView = nullptr;
    fairygui::GController* m_selectionController = nullptr;
    fairygui::GController* m_joinController = nullptr;
    GTextField* m_detailNameText = nullptr;
    GTextField* m_detailCountText = nullptr;
    GTextField* m_detailLeaderText = nullptr;
    fairygui::GList* m_detailMemberList = nullptr;

    // 创建页。
    fairygui::GController* m_createStateController = nullptr;
    fairygui::GTextInput* m_nameInput = nullptr;

    // 我的队伍页。
    fairygui::GController* m_membershipController = nullptr;
    GTextField* m_manageNameText = nullptr;
    GTextField* m_manageCountText = nullptr;
    fairygui::GList* m_manageMemberList = nullptr;
    GComponent* m_joinRequestPanel = nullptr;
    fairygui::GController* m_requestsLoadController = nullptr;
    fairygui::GList* m_joinRequestList = nullptr;
    GTextField* m_requestCountText = nullptr;
    // 审批行绑定与行代：回执只作用于仍在本代列表上的行。
    std::uint64_t m_joinRequestGeneration = 0;
    std::vector<RequestRowBinding> m_joinRequestRows;

    GTextField* m_statusText = nullptr;
    // 最近一次投影过的快照变更序号；变化时才重建管理页。
    std::uint64_t m_lastSessionSequence = 0;
};

}  // namespace gameui
