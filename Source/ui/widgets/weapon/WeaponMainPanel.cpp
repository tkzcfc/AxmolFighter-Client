#include "WeaponMainPanel.h"

#include "WeaponLocalState.h"
#include "WeaponSkillPreviewDialog.h"
#include "WeaponFormPreviewDialog.h"

#include "AppContext.h"
#include "ui/input/ArtifactLoadoutData.h"
#include "ui/input/ArtifactLoadoutStore.h"
#include "ui/progress/FeatureProgressSync.h"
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
}  // namespace

GComponent* WeaponMainPanel::container() const
{
    return getChild<GLoader>("container")->getComponent();
}

void WeaponMainPanel::onCreate()
{
    addClickListener(getChild<GButton>("btnBack"), AX_CALLBACK_1(WeaponMainPanel::onClickBack, this));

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
}

void WeaponMainPanel::onShow()
{
    WeaponLocalState::instance().ensureUnlockedForOccupation(occupation());
    // 重新显示时退出指派模式，列表恢复本职业过滤。
    m_assignSlot = -1;
    rebuildList();
    hydrateArtifactDraft();
    refreshArtifactSlots();
    refreshDetail();
    refreshSpinePreview();
}

// 每次显示前回填草稿，权威顺序：在途同步请求（服务端下一次将确认的装配）
// → 本地存储（已确认）。面板关闭即销毁，若只读存储，ack 写库前重开的面板
// 会用过期装配做整槽替换，丢失在途确认的槽位。城镇只读不写；ack 后的写库仍归 FPS。
// — AMENDMENT 2
void WeaponMainPanel::hydrateArtifactDraft()
{
    m_artifactDraft = {};
    auto* session = AppContext::get().gameSession();
    if (!session || session->selectedCharacter.characterID <= 0)
        return;

    const auto pending = FeatureProgressSync::instance().pendingArtifactSlots();
    if (pending)
    {
        // 与存储路径同构：size1 → {v[0], 空}；size2 → {v[0], v[1]}；空 → 全零。
        if (!pending->empty())
            m_artifactDraft[0] = (*pending)[0];
        if (pending->size() > 1)
            m_artifactDraft[1] = (*pending)[1];
        return;
    }

    const auto stored = loadArtifactSlotsForCharacter(session->selectedCharacter.characterID);
    if (!stored)
    {
        // 存储文本损坏：保持全零草稿，不改写存储。
        AXLOGW("WeaponMainPanel: invalid local artifact slot storage for character {}; using empty slots",
               session->selectedCharacter.characterID);
        return;
    }
    if (!stored->empty())
        m_artifactDraft[0] = (*stored)[0];
    if (stored->size() > 1)
        m_artifactDraft[1] = (*stored)[1];
}

void WeaponMainPanel::onDestroy()
{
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
    m_previewSpineId  = 0;
}

void WeaponMainPanel::onClickBack(EventContext*)
{
    // 指派模式中先退出指派并恢复本职业列表，再次点击才关闭面板。
    if (m_assignSlot >= 0)
    {
        m_assignSlot = -1;
        rebuildList();
        return;
    }
    close();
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

    const bool isAppearance = (WeaponLocalState::instance().appearanceId() == armamentId);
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
                fmt::format("神器槽位 {} / Assign artifact ({} items)", m_assignSlot + 1, m_listIds.size()));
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
    const auto* inst = state.find(m_selectedId);
    const auto* cfg  = findConfig(m_selectedId);

    if (!inst || !cfg)
    {
        m_detailText->setText("No selection");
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
        artifactRow ? fmt::format("artifact skillId={} star={}", artifactRow->skillId, artifactRow->star)
                    : "artifact skillId: (no authored row)";

    m_detailText->setText(fmt::format(
        "ID: {}  nameId: {}  quality: {}  occupation: {}\n"
        "level: {}/{}  star: {}/{}  grade: {}/{}\n"
        "skillId: {} (combo={})  appearance: {}\n"
        "spineId: {}  anim: {}  videoId: {}\n"
        "video: {}\n"
        "{}",
        cfg->id, cfg->nameId, cfg->quality, cfg->occupation, inst->level, WeaponLocalState::kMaxLevel, inst->star,
        WeaponLocalState::kMaxStar, inst->grade, WeaponLocalState::kMaxGrade, inst->skillId, cfg->comboSkill,
        state.appearanceId() == inst->configId ? "YES" : "no", cfg->spineId, cfg->spineAnim, cfg->video,
        cfg->videoPath.empty() ? "(none)" : cfg->videoPath, artifactLine));
}

void WeaponMainPanel::refreshArtifactSlots()
{
    // 发布包缺槽位节点时无从显示（绑定阶段已英文告警过一次）。
    if (!m_artifactSlots[0] || !m_artifactSlots[1])
        return;

    // 双空槽同样可见可点（AMENDMENT 1）：城镇是指派入口，空槽沿用与占用槽旁
    // 空格一致的显示规则；战斗 HUD 的双空隐藏规则不适用于此处。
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
        button->setTouchable(!m_artifactSyncInFlight);
    }
}

void WeaponMainPanel::onClickArtifactSlot(int32_t slotIndex)
{
    if (!m_artifactSlots[0] || m_artifactSyncInFlight)
        return;

    // 指派模式下再次点击同一占用槽 = 清空该槽并请求保存。
    if (m_artifactDraft[slotIndex].armamentId != 0 && m_assignSlot == slotIndex)
    {
        m_artifactDraft[slotIndex] = {};
        m_assignSlot               = -1;
        rebuildList();
        refreshArtifactSlots();
        requestSave();
        return;
    }

    // 进入指派模式：候选列表换成全职业 1..4 的武装行。
    m_assignSlot = slotIndex;
    rebuildList();
}

// 指派列表点击：按该行自身职业校验作者星级行、技能元数据与两槽职业唯一性，
// 通过后写入草稿并请求保存；任一拒绝仅英文告警，草稿保持不变、停留在指派模式。
void WeaponMainPanel::tryAssignFromRow(int32_t armamentId, int32_t rowOccupation)
{
    if (m_assignSlot < 0 || m_artifactSyncInFlight)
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
        return;
    }
    if (!starRow->skillIdPresent || starRow->skillId <= 0)
    {
        AXLOGW("WeaponMainPanel: artifact star row armament={} occupation={} star={} has no positive item-artifact-skill id",
               armamentId, rowOccupation, starRow->star);
        return;
    }
    if (!starRow->skill.metadataFound)
    {
        AXLOGW("WeaponMainPanel: artifact star row armament={} occupation={} star={} skill metadata row is missing",
               armamentId, rowOccupation, starRow->star);
        return;
    }
    // 两个占用槽不得同职业；不清空另一槽、不自动切职业。
    const int32_t other = 1 - m_assignSlot;
    if (m_artifactDraft[other].armamentId != 0 && m_artifactDraft[other].occupation == rowOccupation)
    {
        AXLOGW("WeaponMainPanel: artifact slot {} already equips occupation {}", other + 1, rowOccupation);
        return;
    }

    auto draft        = m_artifactDraft;
    draft[m_assignSlot] = {armamentId, rowOccupation, starRow->star};
    std::string encodeError;
    if (!encodeArtifactSlots(buildArtifactSlotVector(draft), encodeError))
    {
        AXLOGW("WeaponMainPanel: artifact slots rejected before save: {}", encodeError);
        return;
    }

    m_artifactDraft = draft;
    m_assignSlot     = -1;
    rebuildList();
    refreshArtifactSlots();
    requestSave();
}

// 仅在同步确认后落地：请求期间禁用两格槽位按钮，草稿向量按 0/1/2 元素编码发送。
void WeaponMainPanel::requestSave()
{
    if (m_artifactSyncInFlight || !m_artifactSlots[0])
        return;

    m_artifactSyncInFlight = true;
    for (auto* button : m_artifactSlots)
        button->setTouchable(false);

    const auto slots = buildArtifactSlotVector(m_artifactDraft);
    const std::weak_ptr<WeaponMainPanel> weakPanel =
        std::static_pointer_cast<WeaponMainPanel>(shared_from_this());
    FeatureProgressSync::instance().syncArtifactSlots(
        slots, [weakPanel, slots](bool success, std::string_view error) {
            if (auto panel = weakPanel.lock())
                panel->onArtifactSyncCompleted(success, error, slots);
        });
}

void WeaponMainPanel::onArtifactSyncCompleted(bool success, std::string_view error,
                                             const std::vector<mugen::sim::ArtifactSlotSetup>& confirmed)
{
    m_artifactSyncInFlight = false;
    if (success)
    {
        // 成功时发送向量即服务器确认后的形状，按其回写本地工作集并刷新显示。
        m_artifactDraft[0] = confirmed.size() > 0 ? confirmed[0] : mugen::sim::ArtifactSlotSetup{};
        m_artifactDraft[1] = confirmed.size() > 1 ? confirmed[1] : mugen::sim::ArtifactSlotSetup{};
        refreshArtifactSlots();
        return;
    }
    // 失败：服务器未写库，草稿保持用户本地的形状，仅英文记录并恢复按钮可用性。
    AXLOGW("WeaponMainPanel: artifact slot sync failed: {}", error);
    refreshArtifactSlots();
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
