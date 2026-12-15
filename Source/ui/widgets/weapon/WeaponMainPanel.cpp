#include "WeaponMainPanel.h"

#include "WeaponLocalState.h"
#include "WeaponSkillPreviewDialog.h"
#include "WeaponFormPreviewDialog.h"

#include "AppContext.h"
#include "ui/input/ArtifactLoadoutData.h"
#include "ui/progress/ArtifactSave.h"
#include "ui/widgets/common/MessageDialog.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/GameDef.h"
#include "mugen/render/spine/MgSkeletonAnimation.h"
#include "fairygui/UIPackage.h"

#include <algorithm>
#include <fmt/format.h>

namespace gameui
{

namespace
{
const char* kItemUrl = "ui://Panel_Weapon/WeaponItem";

// 神器活动槽的固定数量（槽位 1、2）。
constexpr size_t kArtifactSlotCount = 2;
// 指派候选的职业范围；0 表示全职业行，不进入指派列表。
constexpr int32_t kAssignOccupationMin = 1;
constexpr int32_t kAssignOccupationMax = 4;

void setItemSelectedVisual(GComponent* item, bool selected)
{
    if (auto* btn = dynamic_cast<GButton*>(item))
        btn->setSelected(selected);
    if (auto* glow = item->getChild("loaderSelectGlow"))
        glow->setVisible(selected);
}

// 把两格草稿编码为 0..2 元素的同步向量，下标 0 = 槽位 1。
// 仅剩槽位 2 占用时保留前置空槽，保证存储/RPC 的下标映射成立。
std::vector<mugen::sim::ArtifactSlotSetup> buildArtifactSlotVector(
    const std::array<mugen::sim::ArtifactSlotSetup, kArtifactSlotCount>& draft)
{
    std::vector<mugen::sim::ArtifactSlotSetup> slots;
    if (draft[1].armamentId != 0)
        slots = {draft[0], draft[1]};
    else if (draft[0].armamentId != 0)
        slots = {draft[0]};
    return slots;
}

using SaveState = ArtifactSave::State;

bool canResolveWeapon(const WeaponLocalState& state)
{
    // 未发送和明确拒绝也会保留草稿，只有就绪时没有状态消息。
    return !state.saving() && !state.resultUnknown() && (state.hasConflict() || !state.saveMessage().empty());
}

GButton* addAction(GComponent* root, float x, float y, const char* title)
{
    auto* button = UIPackage::createObject("Common_Base", "ButtonYes")->as<GButton>();
    button->setPosition(x, y);
    button->setTitle(title);
    button->setVisible(false);
    root->addChild(button);
    return button;
}

bool canRetry(SaveState state)
{
    return state == SaveState::NotSent || state == SaveState::Rejected || state == SaveState::Conflict;
}

std::string describeSlots(const ArtifactSave::Slots& slots)
{
    auto describe = [&](size_t index) -> std::string {
        if (index >= slots.size() || !slots[index].armamentId)
            return "空";
        const auto& slot = slots[index];
        return fmt::format("#{} 职业{} {}星", slot.armamentId, slot.occupation, slot.star);
    };
    return fmt::format("槽1 {}　槽2 {}", describe(0), describe(1));
}
}  // namespace

GComponent* WeaponMainPanel::container() const
{
    return getChild<GLoader>("container")->getComponent();
}

void WeaponMainPanel::onCreate()
{
    addClickListener(getChild<GButton>("btnBack"), [this](EventContext*) { onBack(); });

    auto* root          = container();
    m_itemList          = root->getChild("itemList")->as<GList>();
    m_titleText         = root->getChild("titleText")->as<GTextField>();
    m_detailText        = root->getChild("detailText")->as<GTextField>();
    m_previewSpine      = root->getChild("previewSpine")->as<GLoader3D>();
    m_btnAppearance     = root->getChild("btnAppearance")->as<GButton>();
    m_btnSkill          = root->getChild("btnSkill")->as<GButton>();
    m_btnLevel          = root->getChild("btnLevel")->as<GButton>();
    m_btnStar           = root->getChild("btnStar")->as<GButton>();
    m_btnGrade          = root->getChild("btnGrade")->as<GButton>();
    m_btnSkillPreview   = root->getChild("btnSkillPreview")->as<GButton>();
    m_btnFormPreview    = root->getChild("btnFormPreview")->as<GButton>();

    m_btnAppearance->setTitle("设为外观");
    m_btnSkill->setTitle("技能+");
    m_btnLevel->setTitle("升级");
    m_btnStar->setTitle("升星");
    m_btnGrade->setTitle("进阶");
    m_btnSkillPreview->setTitle("技能预览");
    m_btnFormPreview->setTitle("形态预览");

    addClickListener(m_btnAppearance, AX_CALLBACK_1(WeaponMainPanel::onClickAppearance, this));
    addClickListener(m_btnSkill, AX_CALLBACK_1(WeaponMainPanel::onClickSkill, this));
    addClickListener(m_btnLevel, AX_CALLBACK_1(WeaponMainPanel::onClickLevelUp, this));
    addClickListener(m_btnStar, AX_CALLBACK_1(WeaponMainPanel::onClickStarUp, this));
    addClickListener(m_btnGrade, AX_CALLBACK_1(WeaponMainPanel::onClickGradeUp, this));
    addClickListener(m_btnSkillPreview, AX_CALLBACK_1(WeaponMainPanel::onClickSkillPreview, this));
    addClickListener(m_btnFormPreview, AX_CALLBACK_1(WeaponMainPanel::onClickFormPreview, this));

    m_itemList->setDefaultItem(kItemUrl);

    m_detailText->setAutoSize(AutoSizeType::SHRINK);
    m_retryWeapon = addAction(root, 40, 588, "重新提交武装");
    m_discardWeapon = addAction(root, 220, 588, "放弃武装草稿");
    addClickListener(m_retryWeapon, [](EventContext*) {
        auto& state = WeaponLocalState::instance();
        if (canResolveWeapon(state))
            state.retryDraft();
    });
    addClickListener(m_discardWeapon, [this](EventContext*) { confirmDraftAction(DraftAction::DiscardWeapon); });
    bindArtifactSlots();
}

// 绑定两格神器活动槽按钮及其模板 icon loader（下标 0 = 槽位 1）。
// 发布包尚未包含槽位节点时整体跳过：仅英文告警一次，两个指针保持为空，不阻塞其余功能。
void WeaponMainPanel::bindArtifactSlots()
{
    auto* root = container();
    const std::array<GObject*, kArtifactSlotCount> slotObjects = {
        root->getChild("artifactSlot1"), root->getChild("artifactSlot2")};
    // getChild 是组件方法，先转 GButton 再取模板 icon 子节点。
    const std::array<GButton*, kArtifactSlotCount> buttons = {
        slotObjects[0] ? slotObjects[0]->as<GButton>() : nullptr,
        slotObjects[1] ? slotObjects[1]->as<GButton>() : nullptr};
    const std::array<GObject*, kArtifactSlotCount> icons = {
        buttons[0] ? buttons[0]->getChild("icon") : nullptr, buttons[1] ? buttons[1]->getChild("icon") : nullptr};
    if (!buttons[0] || !buttons[1] || !icons[0] || !icons[1])
    {
        static bool s_warnedMissingArtifactSlots = false;
        if (!s_warnedMissingArtifactSlots)
        {
            s_warnedMissingArtifactSlots = true;
            AXLOGW("WeaponMainPanel: artifact slot children are missing in published Panel_Weapon.fui; skipping artifact slots");
        }
        return;
    }

    for (size_t i = 0; i < kArtifactSlotCount; ++i)
    {
        auto* button        = buttons[i];
        m_artifactSlots[i] = button;
        m_artifactIcons[i] = icons[i]->as<GLoader>();
        // 初始隐藏，等 refreshArtifactSlots 按草稿决定可见性。
        button->setVisible(false);
        button->setTouchable(false);
        const int32_t slotIndex = static_cast<int32_t>(i);
        addClickListener(button, [this, slotIndex](EventContext*) { onClickArtifactSlot(slotIndex); });
    }

    // 详情和预览之间放状态，恢复操作沿用列表下方的空行。
    m_detailText->setSize(m_detailText->getWidth(), 132);
    auto* status = GBasicTextField::create();
    status->setTouchable(false);
    status->setAutoSize(AutoSizeType::SHRINK);
    status->setSingleLine(false);
    *status->getTextFormat() = *m_detailText->getTextFormat();
    status->applyTextFormat();
    status->setPosition(640, 178);
    status->setSize(614, 98);
    root->addChild(status);
    m_artifactStatus = status;

    m_retryArtifact = addAction(root, 40, 652, "重试神器保存");
    m_discardArtifact = addAction(root, 220, 652, "放弃神器草稿");
    m_retryCache = addAction(root, 400, 652, "重试本地保存");
    addClickListener(m_retryArtifact, [](EventContext*) {
        auto& save = *AppContext::get().artifactSave();
        if (canRetry(save.state()))
            save.submit(save.draft());
    });
    addClickListener(m_discardArtifact, [this](EventContext*) { confirmDraftAction(DraftAction::DiscardArtifact); });
    addClickListener(m_retryCache, [](EventContext*) {
        auto& save = *AppContext::get().artifactSave();
        if (save.cacheDirty() && !save.retryCache())
            MessageDialog::show("本地保存仍未成功，请检查存储空间。服务器已保存的神器不会丢失。");
    });
}

void WeaponMainPanel::onShow()
{
    WeaponLocalState::instance().ensureUnlockedForOccupation(occupation());
    // 重新显示时退出指派模式，列表恢复本职业过滤。
    m_assignSlot = -1;
    rebuildList();
    const std::weak_ptr<WeaponMainPanel> weakPanel = std::static_pointer_cast<WeaponMainPanel>(shared_from_this());
    m_weaponObserver = WeaponLocalState::instance().observe([weakPanel] {
        if (auto panel = weakPanel.lock(); panel && panel->getState() == UIState::Visible)
        {
            ++panel->m_weaponRevision;
            panel->refreshSelectionHighlights();
            panel->refreshDetail();
        }
    });
    m_artifactObserver = AppContext::get().artifactSave()->observe([weakPanel] {
        if (auto panel = weakPanel.lock(); panel && panel->getState() == UIState::Visible)
            panel->refreshArtifactSlots();
    });
    refreshArtifactSlots();
    refreshDetail();
    refreshSpinePreview();
}

void WeaponMainPanel::onHide()
{
    m_weaponObserver.reset();
    m_artifactObserver.reset();
}

void WeaponMainPanel::onDestroy()
{
    m_weaponObserver.reset();
    m_retryWeapon = nullptr;
    m_discardWeapon = nullptr;
    m_artifactObserver.reset();
    if (m_previewSpine)
        m_previewSpine->setContent(nullptr);
    m_itemList        = nullptr;
    m_titleText       = nullptr;
    m_detailText      = nullptr;
    m_previewSpine    = nullptr;
    m_btnAppearance   = nullptr;
    m_btnSkill        = nullptr;
    m_btnLevel        = nullptr;
    m_btnStar         = nullptr;
    m_btnGrade        = nullptr;
    m_btnSkillPreview = nullptr;
    m_btnFormPreview  = nullptr;
    m_artifactSlots.fill(nullptr);
    m_artifactIcons.fill(nullptr);
    m_artifactStatus = nullptr;
    m_retryArtifact = nullptr;
    m_discardArtifact = nullptr;
    m_retryCache = nullptr;
    m_previewSpineId  = 0;
}

void WeaponMainPanel::onBack()
{
    // 指派模式中先退出指派并恢复本职业列表，再次点击才关闭面板。
    if (m_assignSlot >= 0)
    {
        m_assignSlot = -1;
        rebuildList();
        return;
    }
    confirmDraftAction(DraftAction::Leave);
}

void WeaponMainPanel::confirmDraftAction(DraftAction action)
{
    const auto& weapon = WeaponLocalState::instance();
    const auto artifact = AppContext::get().artifactSave()->state();
    const bool leave = action == DraftAction::Leave;
    const bool discardWeapon = action != DraftAction::DiscardArtifact && canResolveWeapon(weapon);
    const bool discardArtifact = action != DraftAction::DiscardWeapon && canRetry(artifact);
    std::string message;
    if (leave && (weapon.resultUnknown() || artifact == SaveState::Unknown))
    {
        const auto pending = weapon.resultUnknown() ? (artifact == SaveState::Unknown ? "武装和神器" : "武装") : "神器";
        message = fmt::format("{}保存结果待确认。请重登选角核对，重登会清除未提交的草稿。\n", pending);
    }
    if (discardWeapon || discardArtifact)
    {
        const auto drafts = discardWeapon ? (discardArtifact ? "武装和神器" : "武装") : "神器";
        message += fmt::format("放弃{}草稿{}吗？取消可继续编辑。", drafts, leave ? "并离开" : "并恢复已确认的设置");
    }
    else if (!message.empty())
        message += "现在离开吗？";
    else
    {
        if (leave)
            close();
        return;
    }

    const std::weak_ptr<WeaponMainPanel> weakPanel = std::static_pointer_cast<WeaponMainPanel>(shared_from_this());
    const std::weak_ptr<void> visit = m_weaponObserver;
    MessageDialog::show(message, [weakPanel, visit, leave, discardWeapon, discardArtifact,
                                  weaponRevision = m_weaponRevision, artifactRevision = m_artifactRevision] {
        auto panel = weakPanel.lock();
        if (!panel || visit.expired() || panel->getState() != UIState::Visible)
            return;
        // 单独放弃时，另一路保存的回执不应取消本次选择。
        if ((leave || discardWeapon) && panel->m_weaponRevision != weaponRevision)
            return;
        if ((leave || discardArtifact) && panel->m_artifactRevision != artifactRevision)
            return;
        if (discardWeapon)
            WeaponLocalState::instance().discardDraft();
        if (discardArtifact)
            AppContext::get().artifactSave()->discardDraft();
        if (leave)
            panel->close();
    }, [] {}, MessageDialog::BackPolicy::Cancel);
}

int32_t WeaponMainPanel::occupation() const
{
    auto* session = AppContext::get().gameSession();
    if (!session)
    {
        AXLOGE("WeaponMainPanel: no game session");
        return 0;
    }

    if (const auto cls = mugen::character_class::fromId(session->selectedCharacter.classID))
        return static_cast<int32_t>(*cls);
    if (const auto cls = mugen::character_class::fromRoleId(session->selectedCharacter.classID))
        return static_cast<int32_t>(*cls);
    {
        AXLOGE("WeaponMainPanel: invalid selected class or role {}", session->selectedCharacter.classID);
        return 0;
    }
}

const mugen::conf::ArmamentConfig* WeaponMainPanel::findConfig(int32_t armamentId) const
{
    const auto* cfg = findConfigFor(armamentId, occupation());
    if (!cfg)
        AXLOGW("WeaponMainPanel: no armament row id={} occupation={}", armamentId, occupation());
    return cfg;
}

// 按参数职业查武装行：主键查找加线性扫描兜底，职业严格匹配、绝不回退到其他职业的行。
// 指派列表与槽位图标必须用行自身职业调用，而非面板当前职业。
const mugen::conf::ArmamentConfig* WeaponMainPanel::findConfigFor(int32_t armamentId, int32_t occ) const
{
    const auto* cfg =
        mugen::conf::Config::instance().find<mugen::conf::ArmamentConfig>({armamentId, occ});
    if (cfg && cfg->occupation == occ)
        return cfg;

    // Linear scan fallback if archive sort/lookup ever mismatches.
    for (const auto& row : mugen::conf::Config::instance().table<mugen::conf::ArmamentConfig>())
    {
        if (row.id == armamentId && row.occupation == occ)
            return &row;
    }
    return nullptr;
}

// 按（武装、职业、星级）联合查找作者星级行，扫描方式与世界校验同源。
const mugen::conf::ArtifactConfig* WeaponMainPanel::findArtifactStarRow(int32_t armamentId, int32_t occ,
                                                                        int32_t star) const
{
    for (const auto& candidate : mugen::conf::Config::instance().table<mugen::conf::ArtifactConfig>())
    {
        if (candidate.armamentId == armamentId && candidate.occupation == occ && candidate.star == star)
            return &candidate;
    }
    return nullptr;
}

void WeaponMainPanel::bindItem(GComponent* item, int32_t armamentId, bool selected, int32_t occ)
{
    auto* icon       = item->getChild("icon")->as<GLoader>();
    const auto* cfg  = findConfigFor(armamentId, occ);
    const auto* inst = WeaponLocalState::instance().find(armamentId);
    std::string url;
    if (cfg)
        url = !cfg->iconList.empty() ? cfg->iconList : cfg->icon;
    icon->setURL(url);

    const bool isAppearance = (WeaponLocalState::instance().draftAppearanceId() == armamentId);
    if (auto* title = item->getChild("title"))
    {
        title->setText(fmt::format("#{} L{}★{}{}", armamentId, inst ? inst->level : 1, inst ? inst->star : 0,
                                   isAppearance ? "外观" : ""));
    }
    setItemSelectedVisual(item, selected);
    item->setData(reinterpret_cast<void*>(static_cast<intptr_t>(armamentId)));
}

void WeaponMainPanel::rebuildList()
{
    auto& state     = WeaponLocalState::instance();
    m_listIds.clear();
    m_listOccupations.clear();
    m_itemList->removeChildrenToPool();
    m_itemList->getItemPool()->clear();
    m_itemList->setNumItems(0);

    // 指派模式：候选来自全部职业 1..4 的武装行（0 为全职业行，不参与指派）。
    if (m_assignSlot >= 0)
    {
        const auto& table = mugen::conf::Config::instance().table<mugen::conf::ArmamentConfig>();
        for (const auto& row : table)
        {
            if (row.occupation < kAssignOccupationMin || row.occupation > kAssignOccupationMax)
                continue;
            m_listIds.push_back(row.id);
            m_listOccupations.push_back(row.occupation);
            auto* item = m_itemList->addItemFromPool(kItemUrl)->as<GButton>();
            bindItem(item, row.id, false, row.occupation);
            const int32_t id  = row.id;
            const int32_t occ = row.occupation;
            addClickListener(item, [this, id, occ](EventContext*) { tryAssignFromRow(id, occ); });
        }

        if (m_titleText)
            m_titleText->setText(
                fmt::format("神器槽位 {} · 选武装或再点槽位卸下", m_assignSlot + 1));
        AXLOGI("WeaponMainPanel: listed {} assign candidates (slot={})", m_listIds.size(), m_assignSlot + 1);
        return;
    }

    const auto list = state.listForOccupation(occupation());
    for (const auto& inst : list)
    {
        m_listIds.push_back(inst.configId);
        m_listOccupations.push_back(occupation());
        auto* item          = m_itemList->addItemFromPool(kItemUrl)->as<GButton>();
        const bool selected = (m_selectedId == inst.configId);
        bindItem(item, inst.configId, selected, occupation());
        const int32_t id = inst.configId;
        addClickListener(item, [this, id](EventContext*) { onClickItem(id); });
    }

    if (m_selectedId == 0 && !m_listIds.empty())
        m_selectedId = m_listIds.front();

    if (m_titleText)
        m_titleText->setText(fmt::format("武装 / Armament ({} items)", m_listIds.size()));

    AXLOGI("WeaponMainPanel: listed {} armaments (occupation={})", m_listIds.size(), occupation());
}

void WeaponMainPanel::refreshSelectionHighlights()
{
    for (int i = 0; i < m_itemList->numChildren(); ++i)
    {
        auto* item = m_itemList->getChildAt(i)->as<GComponent>();
        const auto id = static_cast<int32_t>(reinterpret_cast<intptr_t>(item->getData()));
        bindItem(item, id, id == m_selectedId, m_listOccupations[i]);
    }
}

void WeaponMainPanel::onClickItem(int32_t armamentId)
{
    m_selectedId = armamentId;
    refreshSelectionHighlights();
    refreshDetail();
    refreshSpinePreview();
}

void WeaponMainPanel::refreshDetail()
{
    auto& state      = WeaponLocalState::instance();
    const bool resolve = canResolveWeapon(state);
    m_retryWeapon->setVisible(resolve);
    m_discardWeapon->setVisible(resolve);
    m_itemList->setHeight(resolve ? 496 : 560);
    auto status = state.saveMessage();
    if (status.empty())
        status = state.appearanceId() ? fmt::format("已确认外观：#{}", state.appearanceId()) : "已确认外观：无";
    if (state.resultUnknown())
        status += "\n可继续编辑或离开。";
    if (!state.hasConflict() && state.appearanceId() != state.draftAppearanceId())
    {
        auto appearance = [](int32_t id) { return id ? fmt::format("#{}", id) : std::string("无"); };
        status += fmt::format("\n外观 · 已确认：{}　草稿：{}", appearance(state.appearanceId()),
                              appearance(state.draftAppearanceId()));
    }
    const auto* inst = state.find(m_selectedId);
    const auto* cfg  = findConfig(m_selectedId);

    if (!inst || !cfg)
    {
        m_detailText->setText("请选择武装\n" + status);
        return;
    }

    // 作者神器技能 id：同一武装+当前职业的星级行扫描，仅显示作者数据，不参与本地循环。
    const mugen::conf::ArtifactConfig* artifactRow = nullptr;
    for (const auto& candidate : mugen::conf::Config::instance().table<mugen::conf::ArtifactConfig>())
    {
        if (candidate.armamentId == cfg->id && candidate.occupation == cfg->occupation &&
            candidate.skillIdPresent && candidate.skillId > 0)
        {
            artifactRow = &candidate;
            break;
        }
    }
    const std::string artifactLine =
        artifactRow ? fmt::format("神器技能 #{}（{}星）", artifactRow->skillId, artifactRow->star)
                    : "暂无神器技能";

    m_detailText->setText(fmt::format(
        "武装 #{}　品质 {}　职业 {}　{}\n等级 {}/{}　星级 {}/{}　进阶 {}/{}\n技能 #{}　{}\n{}",
        cfg->id, cfg->quality, cfg->occupation, state.draftAppearanceId() == inst->configId ? "已选外观" : "",
        inst->level, WeaponLocalState::kMaxLevel, inst->star, WeaponLocalState::kMaxStar, inst->grade,
        WeaponLocalState::kMaxGrade, inst->skillId, artifactLine, status));
}

void WeaponMainPanel::refreshArtifactSlots()
{
    // 发布包缺槽位节点时无从显示（绑定阶段已英文告警过一次）。
    if (!m_artifactSlots[0] || !m_artifactSlots[1])
        return;

    const auto& save = *AppContext::get().artifactSave();
    const auto draft = save.draft();
    const auto confirmed = save.confirmed();
    const auto state = save.state();
    ++m_artifactRevision;
    if (!save.saving())
        m_replacedEdit = false;
    m_artifactDraft = {};
    std::copy_n(draft.begin(), std::min(draft.size(), kArtifactSlotCount), m_artifactDraft.begin());

    std::string status;
    switch (state)
    {
    case SaveState::Ready:
        status = "神器 · 点击右侧槽位更换武装";
        break;
    case SaveState::Saving:
        status = m_replacedEdit ? "神器保存中，之前待发的修改已被最新编辑替换。"
                                : "神器保存中，可继续编辑或离开。";
        break;
    case SaveState::NotSent:
        status = "神器未发送，请检查连接和装配后重试。";
        break;
    case SaveState::Rejected:
        status = "服务器拒绝了神器装配，已保留草稿。可修改后重试。";
        break;
    case SaveState::Unknown:
        status = "神器保存结果待确认，可继续编辑或离开。\n请重新登录选角核对，重登将清除未提交的草稿。";
        break;
    case SaveState::Conflict:
        status = "神器装配与服务器不同，请核对后选择重新提交或放弃草稿。";
        break;
    }
    if (canRetry(state) || state == SaveState::Saving)
        status += fmt::format("\n已确认：{}\n草　稿：{}", confirmed ? describeSlots(*confirmed) : "暂无记录",
                              describeSlots(draft));
    if (save.cacheDirty())
        status += "\n已确认的神器装配尚未保存到本地。";
    m_artifactStatus->setText(status);
    m_retryArtifact->setTitle(state == SaveState::Conflict ? "重新提交神器" : "重试神器保存");
    m_retryArtifact->setVisible(canRetry(state));
    m_discardArtifact->setVisible(canRetry(state));
    m_retryCache->setVisible(save.cacheDirty());
    m_retryCache->setX(canRetry(state) ? 400 : 40);

    for (size_t i = 0; i < kArtifactSlotCount; ++i)
    {
        auto* button        = m_artifactSlots[i];
        auto* icon          = m_artifactIcons[i];
        const auto& slot    = m_artifactDraft[i];
        button->setVisible(true);
        if (slot.armamentId == 0)
        {
            // 空槽：图标留白、灰显、可点进入指派。
            icon->setURL("");
            button->setGrayed(true);
        }
        else
        {
            // 占用槽：图标取该（武装、职业）行的 icon 字段，职业严格匹配、不跨职业回退。
            const auto* cfg = findConfigFor(slot.armamentId, slot.occupation);
            if (cfg)
            {
                icon->setURL(cfg->icon);
            }
            else
            {
                icon->setURL("");
                AXLOGW("WeaponMainPanel: no armament icon row for artifact slot armament={} occupation={}",
                       slot.armamentId, slot.occupation);
            }
            button->setGrayed(false);
        }
        button->setTouchable(true);
    }
}

void WeaponMainPanel::onClickArtifactSlot(int32_t slotIndex)
{
    // 指派模式下再次点击同一占用槽 = 清空该槽并请求保存。
    if (m_artifactDraft[slotIndex].armamentId != 0 && m_assignSlot == slotIndex)
    {
        m_artifactDraft[slotIndex] = {};
        m_assignSlot               = -1;
        rebuildList();
        requestSave();
        return;
    }

    // 进入指派模式：候选列表换成全职业 1..4 的武装行。
    m_assignSlot = slotIndex;
    rebuildList();
}

// 指派列表点击：按该行自身职业校验作者星级行、技能元数据与两槽职业唯一性，
// 校验未通过时保留当前草稿与指派模式。
void WeaponMainPanel::tryAssignFromRow(int32_t armamentId, int32_t rowOccupation)
{
    if (m_assignSlot < 0)
        return;

    // 星级优先用本地实例星级（须存在同星级的作者行），否则退回 1 星作者行；
    // 两者皆缺即无作者星级行，拒绝；实例星级绝不作为无作者行时的存储星级。
    const auto* inst    = WeaponLocalState::instance().find(armamentId);
    const mugen::conf::ArtifactConfig* starRow = nullptr;
    if (inst && inst->star >= 1 && inst->star <= WeaponLocalState::kMaxStar)
        starRow = findArtifactStarRow(armamentId, rowOccupation, inst->star);
    if (!starRow)
        starRow = findArtifactStarRow(armamentId, rowOccupation, 1);
    if (!starRow)
    {
        AXLOGW("WeaponMainPanel: no authored artifact star row for armament={} occupation={}", armamentId,
               rowOccupation);
        MessageDialog::show("该武装没有可用的神器星级，请选择其他武装。");
        return;
    }
    if (!starRow->skillIdPresent || starRow->skillId <= 0)
    {
        AXLOGW("WeaponMainPanel: artifact star row armament={} occupation={} star={} has no positive item-artifact-skill id",
               armamentId, rowOccupation, starRow->star);
        MessageDialog::show("该武装没有神器技能，请选择其他武装。");
        return;
    }
    if (!starRow->skill.metadataFound)
    {
        AXLOGW("WeaponMainPanel: artifact star row armament={} occupation={} star={} skill metadata row is missing",
               armamentId, rowOccupation, starRow->star);
        MessageDialog::show("神器技能资料不完整，请选择其他武装。");
        return;
    }
    // 两个占用槽不得同职业；不清空另一槽、不自动切职业。
    const int32_t other = 1 - m_assignSlot;
    if (m_artifactDraft[other].armamentId != 0 && m_artifactDraft[other].occupation == rowOccupation)
    {
        AXLOGW("WeaponMainPanel: artifact slot {} already equips occupation {}", other + 1, rowOccupation);
        MessageDialog::show(fmt::format("槽位 {} 已装配同职业武装，请选择其他职业。", other + 1));
        return;
    }

    auto draft        = m_artifactDraft;
    draft[m_assignSlot] = {armamentId, rowOccupation, starRow->star};
    std::string encodeError;
    if (!encodeArtifactSlots(buildArtifactSlotVector(draft), encodeError))
    {
        AXLOGW("WeaponMainPanel: artifact slots rejected before save: {}", encodeError);
        MessageDialog::show("神器槽位数据无效，请重新选择武装。");
        return;
    }

    m_artifactDraft = draft;
    m_assignSlot     = -1;
    rebuildList();
    requestSave();
}

// 保存对象统一处理排队与待确认期间的草稿，面板不从单次请求的回执还原预览。
void WeaponMainPanel::requestSave()
{
    auto& save = *AppContext::get().artifactSave();
    const auto slots = buildArtifactSlotVector(m_artifactDraft);
    const std::weak_ptr<WeaponMainPanel> weakPanel = std::static_pointer_cast<WeaponMainPanel>(shared_from_this());
    const std::weak_ptr<void> visit = m_artifactObserver;
    if (save.state() == SaveState::Conflict)
    {
        // 玩家核对新方案前，仍展示保存对象中保留的草稿。
        refreshArtifactSlots();
        MessageDialog::show(fmt::format("用以下装配覆盖服务器记录吗？\n{}", describeSlots(slots)),
                            [weakPanel, visit, slots, revision = m_artifactRevision] {
                                auto panel = weakPanel.lock();
                                if (panel && !visit.expired() && panel->getState() == UIState::Visible &&
                                    panel->m_artifactRevision == revision)
                                    AppContext::get().artifactSave()->submit(slots);
                            }, [] {}, MessageDialog::BackPolicy::Cancel);
        return;
    }
    save.submit(slots, [weakPanel, visit](bool success, std::string_view error) {
        if (success || visit.expired())
            return;
        auto panel = weakPanel.lock();
        if (!panel || panel->getState() != UIState::Visible)
            return;
        if (error == "superseded by a newer artifact slot request")
            panel->m_replacedEdit = true;
        else if (error == "no selected character")
        {
            panel->refreshArtifactSlots();
            MessageDialog::show("请重新选择角色后再保存神器。");
        }
    });
}

void WeaponMainPanel::refreshSpinePreview()
{
    if (!m_previewSpine)
        return;

    const auto* cfg = findConfig(m_selectedId);
    if (!cfg || cfg->spineId <= 0)
    {
        m_previewSpine->setContent(nullptr);
        m_previewSpineId = 0;
        return;
    }

    if (m_previewSpineId == cfg->spineId && m_previewSpine->getContent() != nullptr)
        return;

    m_previewSpineId = cfg->spineId;
    m_previewSpine->setContent(nullptr);

    const int32_t spineId   = cfg->spineId;
    const std::string anim  = cfg->spineAnim.empty() ? "stand" : cfg->spineAnim;
    const int32_t selected  = m_selectedId;
    auto weakThis           = weak_from_this();

    mugen::MgSkeletonAnimation::createFromCacheAsync(
        spineId, [weakThis, this, spineId, anim, selected](mugen::MgSkeletonAnimation* skel) {
            if (!skel)
            {
                AXLOGW("WeaponMainPanel: spine load failed id={}", spineId);
                return;
            }
            if (weakThis.expired())
                return;
            if (m_selectedId != selected || m_previewSpineId != spineId || !m_previewSpine)
                return;

            skel->setPosition(ax::Vec2(m_previewSpine->getWidth() * 0.5f, 40.0f));
            skel->setScale(0.8f);
            skel->setAnimation(0, anim, true);
            m_previewSpine->setContent(skel);
            AXLOGI("WeaponMainPanel: preview spineId={} anim={}", spineId, anim);
        });
}

void WeaponMainPanel::onClickAppearance(EventContext*)
{
    if (m_selectedId <= 0)
        return;
    WeaponLocalState::instance().setAppearance(m_selectedId);
    if (const auto* cfg = findConfig(m_selectedId))
    {
        if (cfg->skin != 0)
            WeaponLocalState::instance().setSkin(m_selectedId, cfg->skin);
    }
    refreshSelectionHighlights();
    refreshDetail();
}

// 技能按钮不再驱动本地组合技能循环，仅刷新详情（详情会附上作者神器技能 id）。
void WeaponMainPanel::onClickSkill(EventContext*)
{
    refreshDetail();
}

void WeaponMainPanel::onClickLevelUp(EventContext*)
{
    if (m_selectedId <= 0)
        return;
    WeaponLocalState::instance().addLevel(m_selectedId);
    refreshSelectionHighlights();
    refreshDetail();
}

void WeaponMainPanel::onClickStarUp(EventContext*)
{
    if (m_selectedId <= 0)
        return;
    WeaponLocalState::instance().addStar(m_selectedId);
    refreshSelectionHighlights();
    refreshDetail();
}

void WeaponMainPanel::onClickGradeUp(EventContext*)
{
    if (m_selectedId <= 0)
        return;
    WeaponLocalState::instance().addGrade(m_selectedId);
    refreshSelectionHighlights();
    refreshDetail();
}

void WeaponMainPanel::onClickSkillPreview(EventContext*)
{
    const auto* cfg = findConfig(m_selectedId);
    if (!cfg)
        return;
    // Guaranteed same occupation as the listed icon / form preview selection.
    AXLOGI("WeaponMainPanel: skill preview id={} occupation={} video={} path={}", cfg->id, cfg->occupation,
           cfg->video, cfg->videoPath.empty() ? "(none)" : cfg->videoPath);
    getUIManager()->open<WeaponSkillPreviewDialog>(cfg->videoPath);
}

void WeaponMainPanel::onClickFormPreview(EventContext*)
{
    const auto* cfg = findConfig(m_selectedId);
    if (!cfg || cfg->spineId <= 0)
    {
        AXLOGW("WeaponMainPanel: form preview missing spine for id={}", m_selectedId);
        return;
    }
    getUIManager()->open<WeaponFormPreviewDialog>(cfg->spineId, cfg->spineAnim);
}

}  // namespace gameui
