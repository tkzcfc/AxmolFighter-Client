#include "SkillMainPanel.h"

#include "SkillLocalState.h"
#include "SkillConfigPanel.h"
#include "SkillPresentation.h"

#include "AppContext.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/SkillTables.h"
#include "fairygui/UIPackage.h"

#include <algorithm>
#include <fmt/format.h>

namespace gameui
{

namespace
{
constexpr auto kPage = skill_presentation::Page::Main;
const char* kItemUrl = "ui://Panel_Skill/SkillItem";

void setItemSelectedVisual(GComponent* item, bool selected)
{
    if (auto* btn = dynamic_cast<GButton*>(item))
        btn->setSelected(selected);
    if (auto* glow = item->getChild("loaderSelectGlow"))
        glow->setVisible(selected);
}

std::string skillName(int32_t leafId)
{
    return skill_presentation::name(leafId);
}

void bindDescriptionSummary(GTextField* field, const std::string& description)
{
    std::string summary;
    bool pendingSpace = false;
    for (const char byte : description)
    {
        if (byte == '\r' || byte == '\n' || byte == '\t' || byte == ' ')
        {
            pendingSpace = !summary.empty();
            continue;
        }
        if (pendingSpace)
            summary += ' ';
        pendingSpace = false;
        summary += byte;
    }

    const auto isContinuation = [](char byte) { return (static_cast<unsigned char>(byte) & 0xc0) == 0x80; };
    size_t end = 0;
    for (size_t count = 0; end < summary.size() && count < 36; ++count)
    {
        ++end;
        while (end < summary.size() && isContinuation(summary[end]))
            ++end;
    }
    const bool truncated = end < summary.size();
    summary.resize(end);

    const float width = field->getWidth();
    const float height = field->getHeight();
    field->setSingleLine(false);
    field->setAutoSize(AutoSizeType::HEIGHT);
    field->setText(summary + (truncated ? "…" : ""));
    // 使用实际字体测量，摘要只占卡片原有的两行区域，不缩小字号。
    while (field->getHeight() > height && !summary.empty())
    {
        end = summary.size() - 1;
        while (end > 0 && isContinuation(summary[end]))
            --end;
        summary.resize(end);
        while (!summary.empty() && summary.back() == ' ')
            summary.pop_back();
        field->setText(summary + "…");
    }
    field->setAutoSize(AutoSizeType::NONE);
    field->setSize(width, height);
}
}  // namespace

GComponent* SkillMainPanel::container() const
{
    return getChild<GLoader>("container")->getComponent();
}

void SkillMainPanel::onCreate()
{
    addClickListener(getChild<GButton>("btnBack"), [this](EventContext*) { onBack(); });

    auto* root     = container();
    m_itemList     = root->getChild("itemList")->as<GList>();
    m_titleText    = root->getChild("titleText")->as<GTextField>();
    m_detailText   = root->getChild("detailText")->as<GTextField>();
    m_feedbackText = root->getChild("feedbackText")->as<GTextField>();
    m_btnConfig    = root->getChild("btnConfigSlots")->as<GButton>();

    // 复用公共包的原生滚动文本，保留详情区的位置、宽度和文字样式。
    m_detailScroll = UIPackage::createObject("Common_Base", "ScrollText")->as<GComponent>();
    m_detailScroll->name = "detailScroll";
    m_detailScroll->setPosition(m_detailText->getX(), m_detailText->getY());
    m_detailScroll->setSize(m_detailText->getWidth(), m_detailText->getHeight());
    m_detailScroll->setOpaque(true);
    m_detailScroll->setTooltips("上下拖动或使用滚轮阅读全文");
    m_detailScroll->getScrollPane()->setTouchEffect(true);
    m_detailScroll->getScrollPane()->setMouseWheelEnabled(true);
    root->addChild(m_detailScroll);
    auto* scrollText = m_detailScroll->getChild("title")->as<GTextField>();
    scrollText->name = "detailText";
    *scrollText->getTextFormat() = *m_detailText->getTextFormat();
    scrollText->applyTextFormat();
    scrollText->setPivot(0, 0, false);
    scrollText->setPosition(0, 0);
    scrollText->setWidth(m_detailScroll->getViewWidth());
    scrollText->setSingleLine(false);
    scrollText->setAutoSize(AutoSizeType::HEIGHT);
    root->removeChild(m_detailText);
    m_detailText = scrollText;

    m_titleText->setText("技能");
    m_btnConfig->setTitle("技能配置");
    addClickListener(m_btnConfig, AX_CALLBACK_1(SkillMainPanel::onClickConfigSlots, this));
    m_itemList->setDefaultItem(kItemUrl);
}

void SkillMainPanel::onShow()
{
    ++m_showGeneration;
    auto* session = AppContext::get().gameSession();
    if (!session || session->selectedCharacter.professionId <= 0)
        AXLOGE("SkillMainPanel: selected profession unset");
    else
        SkillLocalState::instance().ensureUnlockedForProfession(session->selectedCharacter.professionId);
    m_saveObserver = SkillLocalState::instance().observe([this] { refreshSaveState(); });
    refreshSaveState();
}

void SkillMainPanel::refreshSaveState()
{
    rebuildList();
    refreshDetail();
    const auto action = SkillLocalState::instance().retryAction();
    m_btnConfig->setTitle(!action || action->kind == SkillSave::Kind::Profession ? "技能配置" :
                          action->kind == SkillSave::Kind::Upgrade ? "核对升级" : "核对装配");
    m_feedbackText->setText(skill_presentation::saveFeedback(kPage));
}

void SkillMainPanel::onHide()
{
    m_saveObserver.reset();
    ++m_showGeneration;
}

void SkillMainPanel::onDestroy()
{
    m_itemList   = nullptr;
    m_titleText  = nullptr;
    m_detailText = nullptr;
    m_detailScroll = nullptr;
    m_feedbackText = nullptr;
    m_btnConfig  = nullptr;
}

void SkillMainPanel::onBack()
{
    if (skill_presentation::ownsConflict(kPage))
    {
        skill_presentation::confirmDraft(kPage, m_saveObserver, false, [this] { close(); });
        return;
    }
    close();
}

void SkillMainPanel::onClickConfigSlots(EventContext*)
{
    if (skill_presentation::ownsRetry(kPage))
    {
        skill_presentation::confirmDraft(kPage, m_saveObserver, true);
        return;
    }
    getUIManager()->open<SkillConfigPanel>();
}

std::string SkillMainPanel::iconUrlForLeaf(int32_t leafId) const
{
    const auto* leaf = mugen::conf::Config::instance().find<mugen::conf::SkillLeafConfig>(leafId);
    if (!leaf)
        return {};
    return leaf->icon;
}

void SkillMainPanel::bindItem(GComponent* item, int32_t leafId, bool selected)
{
    const auto& state = SkillLocalState::instance();
    const auto upgradeState = state.upgradeState(leafId);
    const auto* leafState = state.findLeaf(leafId);
    auto* icon       = item->getChild("icon")->as<GLoader>();
    icon->setURL(iconUrlForLeaf(leafId));
    icon->setDraggable(false);
    item->getChild("title")->setText(skillName(leafId));
    item->getChild("levelText")->setText(fmt::format("等级 {} / {}", upgradeState.level, upgradeState.maxLevel));
    bindDescriptionSummary(item->getChild("descriptionText")->as<GTextField>(), skill_presentation::description(leafId));
    item->getChild("statusText")->setText(upgradeState.pending ? "升级处理中…" :
        (upgradeState.reason.empty() ? "免费升级\n每次 +1 级" : upgradeState.reason));
    std::string equipped = leafState && !leafState->equippable ? "不可装配" : "未装备";
    for (const auto& binding : SkillLocalState::instance().slotBindings())
        if (binding.leafId == leafId)
            equipped = fmt::format("已装备 {}", binding.label);
    item->getChild("equippedText")->setText(equipped);
    auto* upgrade = item->getChild("btnUpgrade")->as<GButton>();
    upgrade->setVisible(true);
    upgrade->setTitle(upgradeState.pending ? "处理中…" :
        (upgradeState.level >= upgradeState.maxLevel ? "已满级" : "升级"));
    const bool canUpgrade = upgradeState.canUpgrade && !upgradeState.pending && !state.hasConflict();
    upgrade->setGrayed(!canUpgrade);
    upgrade->setTouchable(canUpgrade);
    upgrade->addClickListener(
        [this, leafId](EventContext* context) { onClickUpgrade(leafId, context); }, EventTag(this));
    upgrade->addEventListener(UIEventType::TouchBegin,
        [](EventContext* context) { context->stopPropagation(); }, EventTag(this));
    item->as<GButton>()->setChangeStateOnClick(false);
    setItemSelectedVisual(item, selected);
    item->setData(reinterpret_cast<void*>(static_cast<intptr_t>(leafId)));
}

void SkillMainPanel::rebuildList()
{
    const auto list = SkillLocalState::instance().allLeaves();
    m_listIds.clear();
    m_listIds.reserve(list.size());
    for (const auto& st : list)
        m_listIds.push_back(st.leafId);

    if (std::find(m_listIds.begin(), m_listIds.end(), m_selectedLeafId) == m_listIds.end() && !m_listIds.empty())
        m_selectedLeafId = m_listIds.front();
    if (m_listIds.empty())
        m_selectedLeafId = 0;

    bool sameLeaves = m_itemList->numChildren() == static_cast<int>(m_listIds.size());
    for (size_t i = 0; sameLeaves && i < m_listIds.size(); ++i)
        sameLeaves = static_cast<int32_t>(reinterpret_cast<intptr_t>(m_itemList->getChildAt(i)->getData())) ==
                     m_listIds[i];
    if (!sameLeaves)
        m_itemList->removeChildrenToPool();
    size_t index = 0;
    for (int32_t leafId : m_listIds)
    {
        auto* item = (sameLeaves ? m_itemList->getChildAt(index) : m_itemList->addItemFromPool())->as<GComponent>();
        bindItem(item, leafId, leafId == m_selectedLeafId);
        item->addClickListener([this, leafId](EventContext*) { onClickItem(leafId); }, EventTag(this));
        ++index;
    }
    refreshSelectionHighlights();
}

void SkillMainPanel::refreshSelectionHighlights()
{
    const int n = m_itemList->numChildren();
    for (int i = 0; i < n; ++i)
    {
        auto* item   = m_itemList->getChildAt(i)->as<GComponent>();
        const auto id = static_cast<int32_t>(reinterpret_cast<intptr_t>(item->getData()));
        setItemSelectedVisual(item, id == m_selectedLeafId);
    }
}

void SkillMainPanel::refreshDetail()
{
    if (m_selectedLeafId <= 0)
    {
        setDetailText("当前职业暂无可展示技能。");
        return;
    }
    const auto* leaf = mugen::conf::Config::instance().find<mugen::conf::SkillLeafConfig>(m_selectedLeafId);
    if (!leaf)
    {
        setDetailText("技能资料暂不可用，请重新打开技能界面。");
        return;
    }

    std::string slotHint = "尚未装备。可在技能配置中拖入技能槽。";
    for (const auto& b : SkillLocalState::instance().slotBindings())
    {
        if (b.leafId == m_selectedLeafId)
        {
            slotHint = fmt::format("已装备到技能槽 {}。", b.label);
            break;
        }
    }

    const auto upgrade = SkillLocalState::instance().upgradeState(m_selectedLeafId);
    const auto* state = SkillLocalState::instance().findLeaf(m_selectedLeafId);
    if (state && !state->equippable)
        slotHint = "此技能无需装入实战技能槽。";
    const std::string status = upgrade.pending ? "升级处理中，请稍候。" :
        (upgrade.reason.empty() ? "可以升级。" : upgrade.reason);
    setDetailText(fmt::format("{}\n等级 {} / {}\n\n{}\n\n{}\n\n免费升级，每次 +1 级。\n{}",
                                     skillName(m_selectedLeafId), upgrade.level, upgrade.maxLevel,
                                     skill_presentation::description(m_selectedLeafId), slotHint, status));
}

void SkillMainPanel::setDetailText(const std::string& text)
{
    m_detailText->setText(text);
    m_detailScroll->ensureBoundsCorrect();
    auto* pane = m_detailScroll->getScrollPane();
    pane->scrollTop();
    container()->getChild("detailHeading")->setText(
        pane->getContentSize().height > pane->getViewSize().height ? "技能详情 · 上下滑动查看" : "技能详情");
}

void SkillMainPanel::onClickUpgrade(int32_t leafId, EventContext* context)
{
    context->stopPropagation();
    m_selectedLeafId = leafId;
    refreshSelectionHighlights();
    refreshDetail();
    auto& state = SkillLocalState::instance();
    if (state.hasConflict())
    {
        m_feedbackText->setText(skill_presentation::saveFeedback(kPage));
        return;
    }
    const auto upgrade = state.upgradeState(leafId);
    if (!upgrade.canUpgrade || upgrade.pending)
    {
        m_feedbackText->setText(upgrade.pending ? "技能升级处理中，请稍候。" : upgrade.reason);
        return;
    }
    m_feedbackText->setText("正在升级，等待服务端确认…");
    const auto weakSelf = weak_from_this();
    const auto generation = m_showGeneration;
    state.upgradeLeaf(leafId, [weakSelf, generation](bool success, const std::string& reason) {
        const auto widget = weakSelf.lock();
        if (!widget)
            return;
        const auto panel = std::static_pointer_cast<SkillMainPanel>(widget);
        if (panel->m_showGeneration != generation || panel->getState() != UIState::Visible)
            return;
        panel->rebuildList();
        panel->refreshDetail();
        if (SkillLocalState::instance().resultUnknown() || SkillLocalState::instance().hasConflict())
            panel->m_feedbackText->setText(skill_presentation::saveFeedback(kPage));
        else
            panel->m_feedbackText->setText(success ? "技能升级成功，等级已更新。" : reason);
    });
    rebuildList();
    refreshDetail();
}

void SkillMainPanel::onClickItem(int32_t leafId)
{
    m_selectedLeafId = leafId;
    refreshSelectionHighlights();
    refreshDetail();
}

}  // namespace gameui
