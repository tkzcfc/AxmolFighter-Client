#include "SkillConfigPanel.h"

#include "SkillLocalState.h"
#include "SkillPresentation.h"

#include "AppContext.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/SkillTables.h"

#include <algorithm>
#include <fmt/format.h>

namespace gameui
{
namespace
{
constexpr auto kPage = skill_presentation::Page::Slots;
constexpr auto kSkillItemUrl = "ui://Panel_Skill/SkillItem";
constexpr auto kDragHint = "将左侧技能图标拖到右侧技能槽，即可装备；再次拖动可移动或覆盖。";

bool canEditSlots()
{
    const auto& state = SkillLocalState::instance();
    return !state.hasConflict() && (!state.saving() || state.slotSaveState().pending);
}

void setItemSelectedVisual(GComponent* item, bool selected)
{
    item->as<GButton>()->setSelected(selected);
    item->getChild("loaderSelectGlow")->setVisible(selected);
}

std::string skillName(int32_t leafId)
{
    return skill_presentation::name(leafId);
}
}  // namespace

GComponent* SkillConfigPanel::container() const
{
    return getChild<GLoader>("container")->getComponent();
}

void SkillConfigPanel::onCreate()
{
    addClickListener(getChild<GButton>("btnBack"), [this](EventContext*) { onBack(); });

    auto* root      = container();
    m_skillPad      = root->getChild("skillPad")->as<GComponent>();
    // 保留场景中的预览位置和 480 高度；父节点统一缩放，让槽位命中与拖放高亮使用同一变换。
    const float skillPadScale = 480.0f / m_skillPad->getHeight();
    m_skillPad->setScale(skillPadScale, skillPadScale);
    m_skillList     = root->getChild("skillList")->as<GList>();
    m_titleText     = root->getChild("titleText")->as<GTextField>();
    m_hintText      = root->getChild("hintText")->as<GTextField>();
    m_selectionText = root->getChild("selectionText")->as<GTextField>();
    m_btnClear      = root->getChild("btnClearSlot")->as<GButton>();
    m_btnReset      = root->getChild("btnReset")->as<GButton>();

    m_dropHighlight = GGraph::create();
    m_dropHighlight->name = "dropHighlight";
    m_dropHighlight->setTouchable(false);
    m_dropHighlight->setVisible(false);
    m_skillPad->addChild(m_dropHighlight);

    m_hintText->setText(kDragHint);
    addClickListener(m_btnClear, AX_CALLBACK_1(SkillConfigPanel::onClickClearSlot, this));
    addClickListener(m_btnReset, AX_CALLBACK_1(SkillConfigPanel::onClickReset, this));
    m_skillList->setDefaultItem(kSkillItemUrl);

    // 固定动作只保留实战位置作为参照，不注册 Drop。
    for (const auto* name : {"attack", "jump", "dodge", "crazy", "pageFlip", "awaken"})
    {
        auto* button = m_skillPad->getChild(name)->as<GButton>();
        button->getChild("cdMask")->setVisible(false);
        button->getChild("cd")->setText("");
        button->setTouchable(false);
        button->setAlpha(0.55f);
    }
    m_skillPad->getChild("jump")->setText("冲刺");
    m_skillPad->getChild("crazy")->setText("爆气");
    m_skillPad->getChild("pageFlip")->setVisible(false);
    m_skillPad->getChild("awaken")->setVisible(false);
}

void SkillConfigPanel::onShow()
{
    auto* session = AppContext::get().gameSession();
    if (!session || session->selectedCharacter.professionId <= 0)
        AXLOGE("SkillConfigPanel: selected profession unset");
    else
        SkillLocalState::instance().ensureUnlockedForProfession(session->selectedCharacter.professionId);
    m_selectedSlot = mugen::conf::HotbarSlotId::None;
    m_hasSlotSaveSnapshot = false;
    m_saveObserver = SkillLocalState::instance().observe([this] { refreshSlotSaveState(true); });
    refreshSlotSaveState(true);
    DragDropManager::getInstance()->getAgent()->removeEventListener(UIEventType::DragEnd, EventTag(this));
    DragDropManager::getInstance()->getAgent()->addEventListener(
        UIEventType::DragEnd, [this](EventContext*) { finishSkillDrag(); }, EventTag(this));
}

void SkillConfigPanel::onUpdate(float)
{
    if (getState() == UIState::Visible && getRoot()->isVisible())
        refreshSlotSaveState();
}

void SkillConfigPanel::refreshSlotSaveState(bool force)
{
    const auto& state = SkillLocalState::instance();
    const auto& save = state.slotSaveState();
    const bool contextChanged = !m_hasSlotSaveSnapshot || m_observedCharacterId != state.characterId() ||
                                m_observedProfessionId != state.professionId();
    if (!force && !contextChanged && m_observedSlotRevision == save.revision)
        return;
    // 拖拽源卡片不能在触摸结束前回池；结束时强制读取最新状态，包括保存失败回滚。
    if (m_draggedLeafId > 0)
    {
        if (contextChanged)
        {
            m_dragContextValid = false;
            m_dropHighlight->setVisible(false);
        }
        return;
    }
    if (contextChanged)
    {
        m_selectedSlot = mugen::conf::HotbarSlotId::None;
        m_selectedLeafId = 0;
    }
    m_hasSlotSaveSnapshot = true;
    m_observedCharacterId = state.characterId();
    m_observedProfessionId = state.professionId();
    m_observedSlotRevision = save.revision;
    rebuildSlots();
    rebuildSkills();
    refreshSelectionText();
    const auto feedback = skill_presentation::saveFeedback(kPage);
    const bool retrySlots = skill_presentation::ownsRetry(kPage);
    m_btnReset->setTitle(retrySlots ? "重试装配" : "恢复默认");
    const bool blocked = !retrySlots && !canEditSlots();
    m_btnReset->setTouchable(!blocked);
    m_btnReset->setGrayed(blocked);
    if (!feedback.empty())
        m_hintText->setText(feedback);
    else if (save.pending)
        m_hintText->setText("技能装配保存中，等待服务端确认…");
    else if (!save.saved)
        m_hintText->setText(fmt::format("技能装配保存失败：{}", save.reason));
    else
        m_hintText->setText(save.revision == 0 ? kDragHint : "技能装配已保存。");
}

void SkillConfigPanel::onHide()
{
    m_saveObserver.reset();
    cancelSkillDrag();
    DragDropManager::getInstance()->getAgent()->removeEventListener(UIEventType::DragEnd, EventTag(this));
}

void SkillConfigPanel::onDestroy()
{
    cancelSkillDrag();
    DragDropManager::getInstance()->getAgent()->removeEventListener(UIEventType::DragEnd, EventTag(this));
    m_slots.clear();
    m_skillPad      = nullptr;
    m_dropHighlight = nullptr;
    m_skillList     = nullptr;
    m_titleText     = nullptr;
    m_hintText      = nullptr;
    m_selectionText = nullptr;
    m_btnClear      = nullptr;
    m_btnReset      = nullptr;
}

void SkillConfigPanel::onBack()
{
    cancelSkillDrag();
    if (skill_presentation::ownsConflict(kPage))
    {
        skill_presentation::confirmDraft(kPage, m_saveObserver, false, [this] { close(); });
        return;
    }
    close();
}

void SkillConfigPanel::onClickClearSlot(EventContext*)
{
    cancelSkillDrag();
    refreshSlotSaveState();
    if (skill_presentation::ownsConflict(kPage))
    {
        skill_presentation::confirmDraft(kPage, m_saveObserver, false);
        return;
    }
    if (!canEditSlots() || m_selectedSlot == mugen::conf::HotbarSlotId::None)
        return;
    SkillLocalState::instance().clearSlot(m_selectedSlot);
    refreshSlotSaveState(true);
}

void SkillConfigPanel::onClickReset(EventContext*)
{
    cancelSkillDrag();
    if (skill_presentation::ownsRetry(kPage))
    {
        skill_presentation::confirmDraft(kPage, m_saveObserver, true);
        return;
    }
    if (!canEditSlots())
        return;
    SkillLocalState::instance().resetSlotsToDefault();
    refreshSlotSaveState(true);
}

std::string SkillConfigPanel::iconUrlForLeaf(int32_t leafId) const
{
    const auto* leaf = mugen::conf::Config::instance().find<mugen::conf::SkillLeafConfig>(leafId);
    return leaf ? leaf->icon : std::string();
}

void SkillConfigPanel::bindSlotItem(GButton* item, mugen::conf::HotbarSlotId slot, const std::string& label,
                                   int32_t leafId, bool selected)
{
    item->getChild("cdMask")->setVisible(false);
    item->getChild("cd")->setText("");
    item->setIcon(leafId > 0 ? iconUrlForLeaf(leafId) : std::string());
    auto* title = item->getChild("title")->as<GTextField>();
    item->setTitleFontSize(14);
    title->setPosition(4, leafId > 0 ? 4 : 27);
    title->setSize(80, leafId > 0 ? 22 : 46);
    title->setText(leafId > 0 ? label : fmt::format("{}\n拖入技能", label));
    item->getChild("bg")->as<GImage>()->setColor(selected ? ax::Color3B(231, 201, 129) : ax::Color3B::WHITE);
    item->setData(reinterpret_cast<void*>(static_cast<intptr_t>(slot)));
    item->setTooltips(leafId > 0 ? fmt::format("{} · {}", label, skillName(leafId)) : fmt::format("{} · 空槽，可直接拖入", label));
    item->setChangeStateOnClick(false);
    item->addClickListener([this, slot](EventContext*) { onClickSlot(slot); }, EventTag(this));
    item->addEventListener(UIEventType::Drop,
                           [this, slot](EventContext* context) { onDropSlot(slot, context); }, EventTag(this));
    item->addEventListener(UIEventType::RollOver, [this, item](EventContext*) {
        if (m_draggedLeafId > 0 && m_dragContextValid)
        {
            m_dropHighlight->setPosition(item->getX() - 3, item->getY() - 3);
            m_dropHighlight->drawRect(item->getWidth() + 6, item->getHeight() + 6, 3,
                ax::Color4F(1.0f, 0.85f, 0.4f, 1.0f), ax::Color4F(1.0f, 0.85f, 0.4f, 0.10f));
            m_dropHighlight->setVisible(true);
        }
    }, EventTag(this));
    item->addEventListener(UIEventType::RollOut,
                           [this](EventContext*) { m_dropHighlight->setVisible(false); }, EventTag(this));
}

void SkillConfigPanel::bindSkillItem(GComponent* item, int32_t leafId, bool selected)
{
    const auto* state = SkillLocalState::instance().findLeaf(leafId);
    const bool equippable = state && state->equippable;
    auto* icon = item->getChild("icon")->as<GLoader>();
    icon->setURL(iconUrlForLeaf(leafId));
    icon->setAlpha(1);
    icon->setDraggable(equippable);
    icon->removeEventListener(UIEventType::DragStart, EventTag(this));
    if (equippable)
        icon->addEventListener(UIEventType::DragStart,
            [this, leafId, icon](EventContext* context) { beginSkillDrag(leafId, icon, context); }, EventTag(this));
    icon->setTooltips(equippable ? "拖动技能图标到右侧槽位" : "此技能不可装入实战技能槽");
    item->getChild("title")->setText(skillName(leafId));
    item->getChild("levelText")->setText(fmt::format("等级 {}", state ? state->level : 0));
    item->getChild("descriptionText")->setText(equippable ?
        "拖动左侧图标到右侧技能槽，安排实战技能。" : "此技能无需装入实战技能槽。");
    item->getChild("btnUpgrade")->setVisible(false);
    item->getChild("statusText")->setText(equippable ? "拖动图标\n装备技能" : "不可装配");
    std::string equipped = equippable ? "未装备" : "不可装配";
    for (const auto& binding : SkillLocalState::instance().slotBindings())
        if (binding.leafId == leafId)
            equipped = fmt::format("已装备 {}", binding.label);
    item->getChild("equippedText")->setText(equipped);
    item->setData(reinterpret_cast<void*>(static_cast<intptr_t>(leafId)));
    item->as<GButton>()->setChangeStateOnClick(false);
    setItemSelectedVisual(item, selected);
    item->addClickListener([this, leafId](EventContext*) { onClickSkill(leafId); }, EventTag(this));
}

void SkillConfigPanel::rebuildSlots()
{
    m_slots.clear();
    for (int i = 0; i < mugen::conf::kHotbarPageNodeCount; ++i)
    {
        auto* button = m_skillPad->getChild(fmt::format("skill{}", i))->as<GButton>();
        button->removeEventListener(UIEventType::Drop, EventTag(this));
        button->removeEventListener(UIEventType::Click, EventTag(this));
        button->setVisible(false);
    }
    const auto bindings = SkillLocalState::instance().slotBindings();
    if (bindings.empty())
        return;
    const int32_t page = bindings.front().page;
    const auto count = std::count_if(bindings.begin(), bindings.end(),
                                    [page](const auto& binding) { return binding.page == page; });
    if (count > mugen::conf::kHotbarPageNodeCount)
    {
        AXLOGE("SkillConfigPanel: page {} exceeds the skill pad node count", page);
        m_hintText->setText("技能槽布局不可用，请检查页面配置。");
        return;
    }
    container()->getChild("layoutHeading")->setText(fmt::format("实战布局 · 第 {} 页", page));
    for (const auto& binding : bindings)
    {
        if (binding.page != page)
            continue;
        auto* button = m_skillPad->getChild(fmt::format("skill{}", m_slots.size()))->as<GButton>();
        button->setVisible(true);
        bindSlotItem(button, binding.slot, binding.label, binding.leafId, binding.slot == m_selectedSlot);
        m_slots.emplace_back(binding.slot, button);
    }
}

void SkillConfigPanel::rebuildSkills()
{
    const auto list = SkillLocalState::instance().allLeaves();
    bool sameLeaves = m_skillList->numChildren() == static_cast<int>(list.size());
    for (size_t i = 0; sameLeaves && i < list.size(); ++i)
        sameLeaves = static_cast<int32_t>(reinterpret_cast<intptr_t>(m_skillList->getChildAt(i)->getData())) ==
                     list[i].leafId;
    // 装备状态及保存结果只更新原卡片，保留滚动惯性、视口与触摸源。
    if (!sameLeaves)
        m_skillList->removeChildrenToPool();
    for (size_t i = 0; i < list.size(); ++i)
    {
        auto* item = (sameLeaves ? m_skillList->getChildAt(i) : m_skillList->addItemFromPool())->as<GComponent>();
        bindSkillItem(item, list[i].leafId, list[i].leafId == m_selectedLeafId);
    }
}

void SkillConfigPanel::refreshSlotHighlights()
{
    for (const auto& [slot, button] : m_slots)
        button->getChild("bg")->as<GImage>()->setColor(
            slot == m_selectedSlot ? ax::Color3B(231, 201, 129) : ax::Color3B::WHITE);
}

void SkillConfigPanel::refreshSkillHighlights()
{
    for (int i = 0; i < m_skillList->numChildren(); ++i)
    {
        auto* item = m_skillList->getChildAt(i)->as<GComponent>();
        const auto leafId = static_cast<int32_t>(reinterpret_cast<intptr_t>(item->getData()));
        setItemSelectedVisual(item, leafId == m_selectedLeafId);
    }
}

void SkillConfigPanel::refreshSelectionText()
{
    const auto& state = SkillLocalState::instance();
    const bool slotConflict = skill_presentation::ownsConflict(kPage);
    m_btnClear->setTitle(slotConflict ? "放弃修改" : "清空槽位");
    const bool canClear = slotConflict || (canEditSlots() && m_selectedSlot != mugen::conf::HotbarSlotId::None &&
                                         state.leafInSlot(m_selectedSlot) > 0);
    m_btnClear->setGrayed(!canClear);
    m_btnClear->setTouchable(canClear);
    for (const auto& binding : state.slotBindings())
        if (binding.slot == m_selectedSlot)
        {
            m_selectionText->setText(fmt::format("已选槽 {} · {}\n拖入新技能可覆盖，原技能会从旧槽移出。",
                binding.label, binding.leafId > 0 ? skillName(binding.leafId) : "空槽"));
            return;
        }
    m_selectionText->setText("拖动图标装备；点击槽位后可清空。固定动作不可装配。");
}

void SkillConfigPanel::onClickSlot(mugen::conf::HotbarSlotId slot)
{
    m_selectedSlot   = slot;
    m_selectedLeafId = SkillLocalState::instance().leafInSlot(slot);
    refreshSlotHighlights();
    refreshSkillHighlights();
    refreshSelectionText();
}

void SkillConfigPanel::onClickSkill(int32_t leafId)
{
    if (m_draggedLeafId > 0)
        return;
    m_selectedLeafId = leafId;
    refreshSkillHighlights();
    const auto* state = SkillLocalState::instance().findLeaf(leafId);
    m_selectionText->setText(fmt::format("{}\n{}", skillName(leafId), state && state->equippable ?
        "拖动技能图标到右侧槽位即可装备。" : "此技能不可装配，可返回技能界面查看或升级。"));
}

void SkillConfigPanel::beginSkillDrag(int32_t leafId, GLoader* icon, EventContext* context)
{
    context->preventDefault();
    context->stopPropagation();
    auto* dragManager = DragDropManager::getInstance();
    auto* agent = dragManager->getAgent();
    const auto& state = SkillLocalState::instance();
    if (!canEditSlots() ||
        m_draggedLeafId > 0 || agent->getParent() != nullptr ||
        m_observedCharacterId != state.characterId() || m_observedProfessionId != state.professionId())
        return;
    const int touchId = context->getInput()->getTouchId();
    context->getInput()->getProcessor()->cancelClick(touchId);
    m_skillList->getScrollPane()->cancelDragging();
    m_selectedLeafId = leafId;
    m_draggedLeafId  = leafId;
    m_dropAccepted   = false;
    m_dragContextValid = true;
    icon->setAlpha(0.45f);
    refreshSkillHighlights();
    m_hintText->setText("松开即可装备到高亮槽位；拖到槽位外松开取消。");
    // 代理属于全局管理器，结束或关闭面板时必须还原修改过的样式。
    m_dragAgentSize = agent->getSize();
    m_dragAgentFill = agent->getFill();
    m_dragAgentAlpha = agent->getAlpha();
    m_dragAgentAutoSize = agent->getAutoSize();
    const auto dragBounds = icon->transformRect(ax::Rect(0, 0, 52, 52), icon->getRoot());
    agent->setAutoSize(false);
    agent->setFill(LoaderFillType::SCALE);
    agent->setSize(dragBounds.size.width, dragBounds.size.height);
    agent->setAlpha(0.72f);
    dragManager->startDrag(icon->getURL(), ax::Value(leafId), touchId);
}

void SkillConfigPanel::onDropSlot(mugen::conf::HotbarSlotId slot, EventContext* context)
{
    context->stopPropagation();
    if (context->getDataValue().getType() != ax::Value::Type::INTEGER || m_draggedLeafId <= 0 || !m_dragContextValid)
        return;
    const int32_t leafId = context->getDataValue().asInt();
    if (leafId != m_draggedLeafId)
        return;
    auto& state = SkillLocalState::instance();
    if (!canEditSlots() || m_observedCharacterId != state.characterId() || m_observedProfessionId != state.professionId())
        return;
    state.assignSlot(slot, leafId);
    m_dropAccepted = state.leafInSlot(slot) == leafId;
    m_selectedSlot = slot;
    // Drop 由拖拽代理的 DragEnd 分发，列表在 finishSkillDrag 中统一刷新。
}

void SkillConfigPanel::finishSkillDrag()
{
    if (m_draggedLeafId <= 0)
        return;
    auto* agent = DragDropManager::getInstance()->getAgent();
    agent->setFill(m_dragAgentFill);
    agent->setAutoSize(m_dragAgentAutoSize);
    agent->setSize(m_dragAgentSize.width, m_dragAgentSize.height);
    agent->setAlpha(m_dragAgentAlpha);
    m_dropHighlight->setVisible(false);
    m_draggedLeafId = 0;
    m_dragContextValid = false;
    refreshSlotSaveState(true);
    const auto& save = SkillLocalState::instance().slotSaveState();
    if (!m_dropAccepted && save.saved && skill_presentation::saveFeedback(kPage).empty())
        m_hintText->setText("已取消拖动，继续拖动图标即可装备。");
}

void SkillConfigPanel::cancelSkillDrag()
{
    if (m_draggedLeafId <= 0)
        return;
    DragDropManager::getInstance()->cancel();
    finishSkillDrag();
}

}  // namespace gameui
