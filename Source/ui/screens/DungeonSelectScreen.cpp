#include "DungeonSelectScreen.h"

#include "AppContext.h"
#include "GameScreen.h"
#include "model/GameSessionModel.h"
#include "mugen/conf/ReflectedConfig.h"
#include "ui/core/ScreenManager.h"
#include "ui/core/UIManager.h"
#include "ui/party/PartyClient.h"
#include "ui/widgets/common/MessageDialog.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

#include <fmt/format.h>

using namespace mugen;

namespace gameui
{

namespace
{
// 副本文本文件路径：界面负责读字节，路径仅作为 Store 的错误上下文。
constexpr const char* kDungeonTextPath = "/UI/dungeon_text.json";
constexpr const char* kDungeonEntriesPath = "/UI/dungeon_entries.json";

struct CategoryPresentation
{
    DungeonEntryCategory category;
    const char* title;
    const char* description;
};

constexpr std::array kCategories{
    CategoryPresentation{DungeonEntryCategory::Stage, "主线", "按章节选择主线关卡，可单人挑战或由队长发起组队副本。"},
    CategoryPresentation{DungeonEntryCategory::Explore, "探索", "查看探索玩法；关卡练习仅体验静态场景，不包含正式玩法、进度与奖励。"},
    CategoryPresentation{DungeonEntryCategory::Challenge, "挑战", "查看挑战玩法；关卡练习仅体验静态场景，不包含正式玩法、进度与奖励。"},
    CategoryPresentation{DungeonEntryCategory::Nest, "狩猎", "查看狩猎与巢穴；关卡练习仅体验静态场景，不包含正式玩法、进度与奖励。"},
    CategoryPresentation{DungeonEntryCategory::Activity, "活动", "查看活动玩法；正式开放状态与关卡练习条件分别显示。"},
};

const char* entryStatusText(const DungeonCopyEntry& entry)
{
    switch (entry.status)
    {
    case DungeonEntryStatus::Ready:
        return entry.kind == DungeonEntryKind::Copy ? "主线副本" : "仅关卡练习 · 本地 PvE";
    case DungeonEntryStatus::LevelLocked: return "等级未达到";
    case DungeonEntryStatus::Disabled: return "尚未开放";
    case DungeonEntryStatus::Unsupported: return "正式玩法暂不可用";
    case DungeonEntryStatus::MissingResource: return "关卡数据不可用";
    }
    return "";
}
// 文本不可用时的固定文案（整文件拒绝、缺失或任一条目缺名）。
constexpr std::string_view kTextUnavailableMessage = "副本数据不可用";
// 目录为空时的固定空态文案。
constexpr std::string_view kEmptyCatalogMessage = "暂无可用副本";
// 无选择时的操作提示。
constexpr std::string_view kNoSelectionMessage = "请先选择关卡";
// 复核未通过时的提示。
constexpr std::string_view kCopyUnavailableMessage = "当前关卡不可用";
std::string rosterText(const PartyState& state)
{
    std::string captain;
    std::string members;
    for (const auto& member : state.members)
    {
        if (member.playerId == state.leaderPlayerId)
        {
            captain = fmt::format("队长：{}", member.displayName);
            continue;
        }
        members += members.empty() ? "\n队员：" : "  ·  ";
        members += member.displayName;
        if (!member.online)
            members += "（离线）";
    }
    return captain + members;
}

struct DungeonActions
{
    const char* title;
    const char* hint;
    bool startEnabled = false;
    bool practiceEnabled = false;
};

// 展示与点击共用会话的开战判定。仅在不可用时按当前事实选择说明。
DungeonActions dungeonActions(const PartyClient& client, bool sameSession, const DungeonCopyEntry* entry)
{
    if (!sameSession)
        return {"开始", "角色信息已更新，请返回城镇"};

    switch (client.dungeonStartState())
    {
    case PartyDungeonStartState::Requesting: return {"正在请求", "返回城镇后，请求仍然有效。"};
    case PartyDungeonStartState::AwaitingEntry: return {"等待入场", "返回城镇后，请求仍然有效。"};
    case PartyDungeonStartState::Unknown: return {"结果待确认", "可返回城镇，请勿重复开战。"};
    case PartyDungeonStartState::Idle: break;
    }

    if (!entry)
        return {"开始", ""};
    const auto& party = client.session();
    const auto& state = party.state();
    const auto& participation = party.dungeonParticipation();
    if (party.pendingReturnCount() || (participation && participation->leavePending))
        return {"开始", "请先完成当前副本返城"};
    if (participation || state.inDungeon)
        return {"开始", "队伍正在副本中"};
    if (entry->status != DungeonEntryStatus::Ready)
        return {"开始", ""};
    if (entry->kind != DungeonEntryKind::Copy)
    {
        if (partyActive(state))
            return {"正式挑战", "组队中无法进行关卡练习"};
        return {"正式挑战", "", false, entry->kind == DungeonEntryKind::PracticeRoom};
    }
    if (!partyActive(state))
        return {"开始", "", true, true};
    if (client.canStartDungeon())
        return {"开始", "组队中无法离线练习", true};
    if (partyOnlineCount(state) != state.members.size())
        return {"开始", "有离线队员，无法开始新副本"};
    if (state.leaderPlayerId != party.identity().playerId)
        return {"开始", "组队中仅队长可以开始副本"};
    return {"开始", "当前无法开始组队副本"};
}
}  // namespace

DungeonSelectScreen::DungeonSelectScreen(DungeonSelectParams params)
    : m_params(std::move(params)), m_identity(AppContext::get().gameSession()->party.identity())
{}

std::vector<std::string> DungeonSelectScreen::getPackages() const
{
    // Common_Base：btnBack/btnStart 的跨包按钮与字体；Screen_Dungeon：本页组件。
    return {"UI/Common_Base", "UI/Screen_Dungeon"};
}

GComponent* DungeonSelectScreen::onCreateContent()
{
    return UIPackage::createObject("Screen_Dungeon", "DungeonSelectPanel")->as<GComponent>();
}

void DungeonSelectScreen::onEnter()
{
    Super::onEnter();
    bindContent();
    loadDungeonText();
    rebuildCategoryList();
    buildGroups();
    // 文本不可用时列表保持空、详情保持空白，只呈现固定不可用文案。
    if (m_textUsable)
    {
        rebuildChapterList();
        rebuildCopyList();
        refreshDetail();
    }
    refreshEmptyState();
    refreshPartyActions();
}

void DungeonSelectScreen::onUpdate(float)
{
    refreshPartyActions();
}

void DungeonSelectScreen::onExit()
{
    m_lifetime.reset();
    getChild<GButton>("btnBack")->removeEventListener(UIEventType::Click);
    Super::onExit();
}

void DungeonSelectScreen::bindAction(GButton* button, std::function<void()> action)
{
    const std::weak_ptr<const void> lifetime = m_lifetime;
    addClickListener(button, [this, lifetime, action = std::move(action)](EventContext*) {
        if (lifetime.expired())
            return;
        auto* screens = getScreenManager();
        auto* ui = screens->getUIManager();
        if (screens->isLeaving(*this) || isLoadingCovered() || ui->backBlocked() || ui->hasRenderedWidget())
            return;
        action();
    });
}

void DungeonSelectScreen::bindContent()
{
    getScreenManager()->getUIManager()->bindScreenBack(*getChild<GButton>("btnBack"));

    m_container          = getChild<GLoader>("container")->getComponent();
    m_categoryList       = m_container->getChild("categoryList")->as<GList>();
    m_categoryDescription = m_container->getChild("categoryDescription")->as<GTextField>();
    m_chapterList        = m_container->getChild("chapterList")->as<GList>();
    m_copyList           = m_container->getChild("copyList")->as<GList>();
    m_detail             = m_container->getChild("detail")->as<GComponent>();
    m_emptyText          = m_container->getChild("emptyText")->as<GTextField>();
    m_chapterNameText    = m_detail->getChild("chapterName")->as<GTextField>();
    m_copyNameText       = m_detail->getChild("copyName")->as<GTextField>();
    m_recommendText      = m_detail->getChild("recommendText")->as<GTextField>();
    m_entryReasonText    = m_detail->getChild("entryReasonText")->as<GTextField>();
    m_btnStart           = m_detail->getChild("btnStart")->as<GButton>();
    m_btnPractice        = m_detail->getChild("btnPractice")->as<GButton>();
    // 队伍信息与操作提示使用包内固定区域，文本换行不会挤占关卡名称和操作按钮。
    m_partyRosterText = m_container->getChild("partyRosterText")->as<GTextField>();
    m_partyStatusText = m_detail->getChild("partyStatusText")->as<GTextField>();
    m_emptyText->setVisible(false);
    bindAction(m_btnStart, [this]() { launchSelected(false); });
    bindAction(m_btnPractice, [this]() { launchSelected(true); });
}

void DungeonSelectScreen::loadDungeonText()
{
    // 文件字节由界面读取，Store 只做纯校验；整文件拒绝并清空旧数据。
    const std::string json = ax::FileUtils::getInstance()->getStringFromFile(kDungeonTextPath);
    std::string error;
    m_mainlineTextUsable = m_text.load(kDungeonTextPath, json, error);
    if (!m_mainlineTextUsable)
        AXLOGE("DungeonSelectScreen: dungeon text unavailable: {}", error);
    const std::string entriesJson = ax::FileUtils::getInstance()->getStringFromFile(kDungeonEntriesPath);
    if (!m_entries.load(kDungeonEntriesPath, entriesJson, error))
        AXLOGE("DungeonSelectScreen: dungeon entries unavailable: {}", error);
}

void DungeonSelectScreen::buildGroups()
{
    m_groups.clear();
    m_selectedGroup  = 0;
    m_selectedEntryId.clear();
    m_textUsable = m_entries.loaded() &&
                   (m_params.category != DungeonEntryCategory::Stage || m_mainlineTextUsable);
    if (!m_textUsable)
        return;

    const auto catalog = resolveDungeonCatalog(conf::Config::instance(), m_entries, m_params.category,
        AppContext::get().gameSession()->selectedCharacter.level);
    for (const auto& entry : catalog.entries)
    {
        std::string label = entry.groupName;
        if (entry.kind == DungeonEntryKind::Copy)
        {
            const auto chapterName = m_text.findChapter(entry.chapterId);
            if (!chapterName || !m_text.findCopy(entry.copyId))
            {
                m_textUsable = false;
                m_groups.clear();
                AXLOGE("DungeonSelectScreen: dungeon text missing entry name, entry={}", entry.entryId);
                return;
            }
            label = std::string(*chapterName);
        }
        const auto group = std::find_if(m_groups.begin(), m_groups.end(), [&](const ChapterGroup& candidate) {
            return entry.kind == DungeonEntryKind::Copy ? candidate.chapterId == entry.chapterId
                                                       : candidate.label == entry.groupName;
        });
        if (group == m_groups.end())
            m_groups.push_back(ChapterGroup{entry.chapterId, std::move(label), {entry}});
        else
            group->copies.push_back(entry);
    }

    if (!m_groups.empty())
        m_selectedEntryId = m_groups.front().copies.front().entryId;
}

const DungeonCopyEntry* DungeonSelectScreen::selectedEntry() const
{
    if (m_selectedGroup >= m_groups.size())
        return nullptr;
    const auto& copies = m_groups[m_selectedGroup].copies;
    const auto found =
        std::find_if(copies.begin(), copies.end(), [this](const DungeonCopyEntry& entry) {
            return entry.entryId == m_selectedEntryId;
        });
    return found == copies.end() ? nullptr : &*found;
}

void DungeonSelectScreen::rebuildCategoryList()
{
    m_categoryList->removeChildrenToPool();
    m_categoryList->getItemPool()->clear();
    for (const auto& category : kCategories)
    {
        auto* item = m_categoryList->addItemFromPool()->as<GButton>();
        item->getChild("label")->as<GTextField>()->setText(category.title);
        item->getChild("selection")->setVisible(category.category == m_params.category);
        if (category.category == m_params.category)
            m_categoryDescription->setText(category.description);
        bindAction(item, [this, value = category.category]() { selectCategory(value); });
    }
    refreshCategoryPresentation();
}

void DungeonSelectScreen::selectCategory(DungeonEntryCategory category)
{
    if (category == m_params.category)
        return;
    m_params.category = category;
    refreshCategoryPresentation();
    buildGroups();
    rebuildChapterList();
    rebuildCopyList();
    refreshDetail();
    refreshEmptyState();
    refreshPartyActions();
}

void DungeonSelectScreen::refreshCategoryPresentation()
{
    for (size_t index = 0; index < kCategories.size(); ++index)
    {
        const bool selected = kCategories[index].category == m_params.category;
        m_categoryList->getChildAt(static_cast<int>(index))->as<GComponent>()->getChild("selection")->setVisible(selected);
        if (selected)
            m_categoryDescription->setText(kCategories[index].description);
    }
    const bool mainline = m_params.category == DungeonEntryCategory::Stage;
    m_container->getChild("chapterHeading")->as<GTextField>()->setText(mainline ? "章节" : "玩法");
    m_container->getChild("copyHeading")->as<GTextField>()->setText(mainline ? "选择关卡" : "入口与关卡练习");
    m_container->getChild("selectionHint")->as<GTextField>()->setText(mainline
        ? "选择关卡查看详情，确认后开始挑战。"
        : "关卡练习为单人本地 PvE，不包含专属玩法、进度与奖励。正式挑战请查看当前限制说明。");
}

void DungeonSelectScreen::rebuildChapterList()
{
    m_chapterList->removeChildrenToPool();
    m_chapterList->getItemPool()->clear();
    for (size_t index = 0; index < m_groups.size(); ++index)
    {
        auto* item = m_chapterList->addItemFromPool()->as<GButton>();
        // 条目文案走 label 子节点（契约不用 FairyGUI title）。
        item->getChild("label")->as<GTextField>()->setText(m_groups[index].label);
        // 选中态完全由 C++ 驱动 selection 可见性；池化复用的条目同样显式重置。
        item->getChild("selection")->setVisible(index == m_selectedGroup);
        const size_t groupIndex = index;
        bindAction(item, [this, groupIndex]() { selectChapter(groupIndex); });
    }
}

void DungeonSelectScreen::rebuildCopyList()
{
    m_copyList->removeChildrenToPool();
    m_copyList->getItemPool()->clear();
    if (m_groups.empty())
        return;
    const auto& copies = m_groups[m_selectedGroup].copies;
    for (const auto& entry : copies)
    {
        auto* item = m_copyList->addItemFromPool()->as<GButton>();
        item->getChild("label")->as<GTextField>()->setText(entry.kind == DungeonEntryKind::Copy
            ? std::string(*m_text.findCopy(entry.copyId)) : entry.name);
        item->getChild("statusText")->as<GTextField>()->setText(entryStatusText(entry));
        item->getChild("selection")->setVisible(entry.entryId == m_selectedEntryId);
        item->name = entry.entryId;
        // 主线保留数字 copyId 数据约定；特殊入口的身份由 name 与回调捕获。
        item->setData(reinterpret_cast<void*>(static_cast<intptr_t>(entry.copyId)));
        const std::string entryId = entry.entryId;
        // 列表点击只做选择，绝不直接开战。
        bindAction(item, [this, entryId]() { selectCopy(entryId); });
    }
}

void DungeonSelectScreen::selectChapter(size_t groupIndex)
{
    if (groupIndex >= m_groups.size() || !m_textUsable)
        return;
    m_selectedGroup  = groupIndex;
    m_selectedEntryId = m_groups[groupIndex].copies.front().entryId;
    // 全部章节条目的选中态由 C++ 统一刷新。
    for (int i = 0; i < m_chapterList->numChildren(); ++i)
        m_chapterList->getChildAt(i)->as<GComponent>()->getChild("selection")->setVisible(static_cast<size_t>(i) ==
                                                                                            groupIndex);
    rebuildCopyList();
    refreshDetail();
    refreshPartyActions();
}

void DungeonSelectScreen::selectCopy(const std::string& entryId)
{
    if (!m_textUsable)
        return;
    m_selectedEntryId = entryId;
    for (int i = 0; i < m_copyList->numChildren(); ++i)
    {
        auto* item = m_copyList->getChildAt(i)->as<GComponent>();
        item->getChild("selection")->setVisible(item->name == entryId);
    }
    refreshDetail();
    refreshPartyActions();
}

void DungeonSelectScreen::refreshDetail()
{
    const auto* entry = selectedEntry();
    if (!entry)
    {
        m_chapterNameText->setText("");
        m_copyNameText->setText("");
        m_recommendText->setText("");
        m_entryReasonText->setText("");
        return;
    }
    const bool mainline = entry->kind == DungeonEntryKind::Copy;
    m_chapterNameText->setText(mainline ? std::string(*m_text.findChapter(entry->chapterId))
        : entry->kind == DungeonEntryKind::PracticeRoom ? "关卡练习 · 本地 PvE" : "正式玩法");
    m_copyNameText->setText(mainline ? std::string(*m_text.findCopy(entry->copyId)) : entry->name);
    m_recommendText->setText(mainline ? fmt::format("推荐战力 {}", entry->recommendFighting)
        : fmt::format("开放等级 {} 级  ·  {}", entry->openLevel, entryStatusText(*entry)));
    m_entryReasonText->setText(entry->reason);
}

void DungeonSelectScreen::refreshEmptyState()
{
    const bool textUnavailable = !m_textUsable;
    const bool catalogEmpty    = m_textUsable && m_groups.empty();
    m_emptyText->setVisible(textUnavailable || catalogEmpty);
    if (textUnavailable)
        m_emptyText->setText(std::string(kTextUnavailableMessage));
    else if (catalogEmpty)
        m_emptyText->setText(std::string(kEmptyCatalogMessage));
}

bool DungeonSelectScreen::sameSession() const
{
    const auto& model = *AppContext::get().gameSession();
    // 离线本地入口没有联网身份。仍须核对代次，防止旧队伍页在断线后改走本地开战。
    return model.party.identity() == m_identity && model.account.playerID == m_identity.playerId.value &&
           model.selectedCharacterID == m_identity.characterId &&
           model.selectedCharacter.characterID == m_identity.characterId;
}

void DungeonSelectScreen::refreshPartyActions()
{
    const auto& client = *AppContext::get().partyClient();
    const auto& party = client.session();
    const bool current = sameSession();
    const bool showRoster = current && partyActive(party.state());
    if (showRoster != m_partyRosterText->isVisible() || m_rosterSequence != party.changeSequence())
    {
        m_partyRosterText->setVisible(showRoster);
        m_partyRosterText->setText(showRoster ? rosterText(party.state()) : "");
        m_rosterSequence = party.changeSequence();
    }

    const auto* entry = m_textUsable ? selectedEntry() : nullptr;
    const auto actions = dungeonActions(client, current, entry);
    const bool special = m_params.category != DungeonEntryCategory::Stage;
    const std::string startTitle = special ? "正式挑战暂不可用" : actions.title;
    if (m_btnStart->getTitle() != startTitle)
        m_btnStart->setTitle(startTitle);
    const std::string practiceTitle = special ? "关卡练习 · 本地 PvE" : "离线练习";
    if (m_btnPractice->getTitle() != practiceTitle)
        m_btnPractice->setTitle(practiceTitle);
    if (m_partyStatusText->getText() != actions.hint)
        m_partyStatusText->setText(actions.hint);
    m_btnStart->setGrayed(special || !actions.startEnabled);
    m_btnStart->setTouchable(!special && actions.startEnabled);
    m_btnPractice->setGrayed(!actions.practiceEnabled);
    m_btnPractice->setTouchable(actions.practiceEnabled);
}

void DungeonSelectScreen::onBack()
{
    getScreenManager()->popFrom(*this);
}

void DungeonSelectScreen::launchSelected(bool practiceRequested)
{
    const auto* selected = m_textUsable ? selectedEntry() : nullptr;
    if (!selected)
    {
        MessageDialog::show(kNoSelectionMessage);
        return;
    }

    auto& client = *AppContext::get().partyClient();
    const auto actions = dungeonActions(client, sameSession(), selected);
    if (!(practiceRequested ? actions.practiceEnabled : actions.startEnabled))
    {
        refreshPartyActions();
        return;
    }

    auto& config = conf::Config::instance();
    // 唯一启动复核同时验证入口身份、等级与房间链路，界面只使用复核结果。
    const auto entry = findRunnableEntry(config, m_entries, m_params.category, m_selectedEntryId,
        AppContext::get().gameSession()->selectedCharacter.level);
    if (!entry)
    {
        AXLOGE("DungeonSelectScreen: entry {} failed the pre-battle recheck", m_selectedEntryId);
        MessageDialog::show(kCopyUnavailableMessage);
        return;
    }
    const auto& state = client.session().state();
    if (entry->kind == DungeonEntryKind::Copy && !practiceRequested && partyActive(state))
    {
        const std::weak_ptr<const void> lifetime = m_lifetime;
        auto onResult = [this, lifetime, partyId = state.partyId](const PartyOpResult& result) {
            if (lifetime.expired() || getScreenManager()->isLeaving(*this) || !sameSession())
                return;
            refreshPartyActions();
            // 关页只结束提示。结果不明、推送已入场或正在返城都不能再弹开战失败。
            const auto& current = *AppContext::get().partyClient();
            const auto& party = current.session();
            if (result.accepted() || current.dungeonStartState() != PartyDungeonStartState::Idle ||
                party.dungeonParticipation() || party.pendingReturnCount() || !partyActive(party.state()) ||
                party.state().partyId != partyId)
                return;
            AXLOGW("DungeonSelectScreen: startDungeon rejected (code={}, message={})", result.code, result.message);
            MessageDialog::show(partyUserText(result, "无法开始组队副本"));
        };
        client.startDungeon(entry->copyId, entry->roomId, std::move(onResult));
        refreshPartyActions();
        AXLOGI("DungeonSelectScreen: captain requests party dungeon, copy={}", entry->copyId);
        return;
    }

    LocalBattleParams params;
    params.roomId = entry->roomId;
    params.copyId = entry->copyId;
    // 两个单人操作都挑战所选 PvE 副本，沿用会话角色与装配。
    // offlinePractice 是开发对练开关，不能用页面的练习操作赋值。
    params.roleId = 0;
    params.level = 0;
    params.offlinePractice = false;
    params.offlineLaunch = false;
    params.returnSource = m_params.returnSource;
    AXLOGI("DungeonSelectScreen: launch copy={} room={} chapter={} category={} practice={}", params.copyId,
           params.roomId, entry->chapterId, static_cast<int>(m_params.category), practiceRequested);
    getScreenManager()->switchFrom<GameScreen>(*this, params);
}

}  // namespace gameui
