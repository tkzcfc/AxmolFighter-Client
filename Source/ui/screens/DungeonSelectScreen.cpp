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
// 文本不可用时的固定文案（整文件拒绝、缺失或任一条目缺名）。
constexpr std::string_view kTextUnavailableMessage = "副本数据不可用";
// 目录为空时的固定空态文案。
constexpr std::string_view kEmptyCatalogMessage = "暂无可用副本";
// 无选择时的操作提示。
constexpr std::string_view kNoSelectionMessage = "请先选择关卡";
// 复核未通过时的提示。
constexpr std::string_view kCopyUnavailableMessage = "当前关卡不可用";
// 离线练习沿用原调试入口语义：需要无怪物房间。
constexpr std::string_view kPracticeNeedsEmptyRoom = "离线 1v1 练习需要无怪物房间";

// 无怪物房间判定。
bool roomHasMonsters(const conf::RoomConfig& room)
{
    return std::any_of(room.monsterIds.begin(), room.monsterIds.end(), [](const int32_t id) { return id > 0; });
}

GTextField* addPartyText(GComponent& parent, const char* name, const GTextField& style, bool roster)
{
    auto* text = GBasicTextField::create();
    text->name = name;
    text->setTouchable(false);
    text->setAutoSize(AutoSizeType::SHRINK);
    text->setSingleLine(!roster);
    auto& format = *text->getTextFormat();
    format = *style.getTextFormat();
    format.align = roster ? ax::TextHAlignment::RIGHT : ax::TextHAlignment::LEFT;
    text->applyTextFormat();
    parent.addChild(text);
    return text;
}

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
DungeonActions dungeonActions(const PartyClient& client, bool sameSession, bool hasSelection)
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

    if (!hasSelection)
        return {"开始", ""};
    const auto& party = client.session();
    const auto& state = party.state();
    const auto& participation = party.dungeonParticipation();
    if (party.pendingReturnCount() || (participation && participation->leavePending))
        return {"开始", "请先完成当前副本返城"};
    if (participation || state.inDungeon)
        return {"开始", "队伍正在副本中"};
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
    m_chapterList        = m_container->getChild("chapterList")->as<GList>();
    m_copyList           = m_container->getChild("copyList")->as<GList>();
    m_detail             = m_container->getChild("detail")->as<GComponent>();
    m_emptyText          = m_container->getChild("emptyText")->as<GTextField>();
    m_chapterNameText    = m_detail->getChild("chapterName")->as<GTextField>();
    m_copyNameText       = m_detail->getChild("copyName")->as<GTextField>();
    m_recommendText      = m_detail->getChild("recommendText")->as<GTextField>();
    m_btnStart           = m_detail->getChild("btnStart")->as<GButton>();
    m_btnPractice        = m_detail->getChild("btnPractice")->as<GButton>();
    // 放在原有标题右侧和推荐战力下方，跟随同一个容器缩放，不挪动列表和按钮。
    m_partyRosterText = addPartyText(*m_container, "partyRosterText", *m_chapterNameText, true);
    m_partyRosterText->setPosition(392, 16);
    m_partyRosterText->setSize(840, 80);
    m_partyStatusText = addPartyText(*m_detail, "partyStatusText", *m_chapterNameText, false);
    m_partyStatusText->setPosition(m_recommendText->getX(), m_recommendText->getY() + m_recommendText->getHeight());
    m_partyStatusText->setSize(m_recommendText->getWidth(), 36);
    m_emptyText->setVisible(false);
    bindAction(m_btnStart, [this]() { launchSelected(false); });
    bindAction(m_btnPractice, [this]() { launchSelected(true); });
}

void DungeonSelectScreen::loadDungeonText()
{
    // 文件字节由界面读取，Store 只做纯校验；整文件拒绝并清空旧数据。
    const std::string json = ax::FileUtils::getInstance()->getStringFromFile(kDungeonTextPath);
    std::string error;
    m_textUsable = m_text.load(kDungeonTextPath, json, error);
    if (!m_textUsable)
        AXLOGE("DungeonSelectScreen: dungeon text unavailable: {}", error);
}

void DungeonSelectScreen::buildGroups()
{
    m_groups.clear();
    m_selectedGroup  = 0;
    m_selectedCopyId = 0;

    // 目录是唯一的列表数据源：章节升序、章内按 mainCopys 原始顺序；
    // 目录由可见章节构建，chapterId 恒为正，无章副本（chapterId 0）不会出现。
    const auto catalog = resolveDungeonCatalog(conf::Config::instance(), m_params.category);
    for (const auto& entry : catalog.entries)
    {
        if (m_groups.empty() || m_groups.back().chapterId != entry.chapterId)
            m_groups.push_back(ChapterGroup{entry.chapterId, {}});
        m_groups.back().copies.push_back(entry);
    }

    // 文本完整性：任一章节或副本缺名都按整页不可用处理，禁止 nameId 数字顶替。
    if (m_textUsable)
    {
        for (const auto& group : m_groups)
        {
            if (!m_text.findChapter(group.chapterId))
            {
                m_textUsable = false;
                AXLOGE("DungeonSelectScreen: dungeon text missing chapter name, chapterId={}", group.chapterId);
                return;
            }
            for (const auto& entry : group.copies)
            {
                if (!m_text.findCopy(entry.copyId))
                {
                    m_textUsable = false;
                    AXLOGE("DungeonSelectScreen: dungeon text missing copy name, copyId={}", entry.copyId);
                    return;
                }
            }
        }
    }

    if (!m_groups.empty())
        m_selectedCopyId = m_groups.front().copies.front().copyId;
}

const DungeonCopyEntry* DungeonSelectScreen::selectedEntry() const
{
    if (m_selectedGroup >= m_groups.size())
        return nullptr;
    const auto& copies = m_groups[m_selectedGroup].copies;
    const auto found =
        std::find_if(copies.begin(), copies.end(), [this](const DungeonCopyEntry& entry) {
            return entry.copyId == m_selectedCopyId;
        });
    return found == copies.end() ? nullptr : &*found;
}

void DungeonSelectScreen::rebuildChapterList()
{
    m_chapterList->removeChildrenToPool();
    m_chapterList->getItemPool()->clear();
    for (size_t index = 0; index < m_groups.size(); ++index)
    {
        auto* item = m_chapterList->addItemFromPool()->as<GButton>();
        // 条目文案走 label 子节点（契约不用 FairyGUI title）。
        item->getChild("label")->as<GTextField>()->setText(std::string(*m_text.findChapter(m_groups[index].chapterId)));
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
        item->getChild("label")->as<GTextField>()->setText(std::string(*m_text.findCopy(entry.copyId)));
        item->getChild("selection")->setVisible(entry.copyId == m_selectedCopyId);
        item->setData(reinterpret_cast<void*>(static_cast<intptr_t>(entry.copyId)));
        const int32_t copyId = entry.copyId;
        // 列表点击只做选择，绝不直接开战。
        bindAction(item, [this, copyId]() { selectCopy(copyId); });
    }
}

void DungeonSelectScreen::selectChapter(size_t groupIndex)
{
    if (groupIndex >= m_groups.size() || !m_textUsable)
        return;
    m_selectedGroup  = groupIndex;
    m_selectedCopyId = m_groups[groupIndex].copies.front().copyId;
    // 全部章节条目的选中态由 C++ 统一刷新。
    for (int i = 0; i < m_chapterList->numChildren(); ++i)
        m_chapterList->getChildAt(i)->as<GComponent>()->getChild("selection")->setVisible(static_cast<size_t>(i) ==
                                                                                            groupIndex);
    rebuildCopyList();
    refreshDetail();
}

void DungeonSelectScreen::selectCopy(int32_t copyId)
{
    if (!m_textUsable)
        return;
    m_selectedCopyId = copyId;
    for (int i = 0; i < m_copyList->numChildren(); ++i)
    {
        auto* item = m_copyList->getChildAt(i)->as<GComponent>();
        const auto data = static_cast<int32_t>(reinterpret_cast<intptr_t>(item->getData()));
        item->getChild("selection")->setVisible(data == copyId);
    }
    refreshDetail();
}

void DungeonSelectScreen::refreshDetail()
{
    const auto* entry = selectedEntry();
    if (!entry)
    {
        m_chapterNameText->setText("");
        m_copyNameText->setText("");
        m_recommendText->setText("");
        return;
    }
    // 副本信息与队伍提示独立刷新，页面不呈现关卡名。
    m_chapterNameText->setText(std::string(*m_text.findChapter(entry->chapterId)));
    m_copyNameText->setText(std::string(*m_text.findCopy(entry->copyId)));
    m_recommendText->setText(fmt::format("推荐战力 {}", entry->recommendFighting));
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

    const auto actions = dungeonActions(client, current, m_textUsable && m_selectedCopyId > 0);
    if (m_btnStart->getTitle() != actions.title)
        m_btnStart->setTitle(actions.title);
    if (m_partyStatusText->getText() != actions.hint)
        m_partyStatusText->setText(actions.hint);
    m_btnStart->setGrayed(!actions.startEnabled);
    m_btnStart->setTouchable(actions.startEnabled);
    m_btnPractice->setGrayed(!actions.practiceEnabled);
    m_btnPractice->setTouchable(actions.practiceEnabled);
}

void DungeonSelectScreen::onBack()
{
    getScreenManager()->popFrom(*this);
}

void DungeonSelectScreen::launchSelected(bool offlinePractice)
{
    if (m_selectedCopyId <= 0)
    {
        MessageDialog::show(kNoSelectionMessage);
        return;
    }

    auto& client = *AppContext::get().partyClient();
    const auto actions = dungeonActions(client, sameSession(), m_textUsable);
    if (!(offlinePractice ? actions.practiceEnabled : actions.startEnabled))
    {
        refreshPartyActions();
        return;
    }

    auto& config = conf::Config::instance();
    // 开战复核只有 findRunnableCopy 一个入口：不在本次入口类别目录中的副本一律拒绝。
    const auto entry = findRunnableCopy(config, m_params.category, m_selectedCopyId);
    // 复核通过后的参数装配：房间号沿 Copy→Stage→Room 读取，规则判定不再重推。
    const auto* copy  = entry ? config.find<conf::CopyConfig>(m_selectedCopyId) : nullptr;
    const auto* stage = copy ? config.find<conf::StageConfig>(copy->stageId) : nullptr;
    const auto* room  = stage ? config.find<conf::RoomConfig>(stage->roomId) : nullptr;
    if (!entry || !copy || !stage || stage->roomId <= 0 || !room)
    {
        AXLOGE("DungeonSelectScreen: copy {} failed the pre-battle recheck", m_selectedCopyId);
        MessageDialog::show(kCopyUnavailableMessage);
        return;
    }
    if (offlinePractice && roomHasMonsters(*room))
    {
        MessageDialog::show(kPracticeNeedsEmptyRoom);
        return;
    }

    const auto& state = client.session().state();
    if (partyActive(state))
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
        client.startDungeon(m_selectedCopyId, stage->roomId, std::move(onResult));
        refreshPartyActions();
        AXLOGI("DungeonSelectScreen: captain requests party dungeon, copy={}", m_selectedCopyId);
        return;
    }

    LocalBattleParams params;
    params.roomId = stage->roomId;
    params.copyId = m_selectedCopyId;
    // 普通开局保持会话装配路径：offlinePractice=false、level=0，
    // 等级/技能/点击跑动/神器槽都由 resolveSessionPlayerSetup 决定，页面不干预。
    params.offlinePractice = offlinePractice;
    // 离线练习沿用会话角色：roleId=0 走会话装配，对手回退为本机角色，对手等级保持参数默认 1。
    params.returnSource = m_params.returnSource;
    AXLOGI("DungeonSelectScreen: launch copy={} room={} chapter={} category={} practice={}", params.copyId,
           params.roomId, entry->chapterId, static_cast<int>(m_params.category), offlinePractice);
    getScreenManager()->switchFrom<GameScreen>(*this, params);
}

}  // namespace gameui
