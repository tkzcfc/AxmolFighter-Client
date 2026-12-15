#include "ProfessionPanel.h"

#include "AppContext.h"
#include "model/GameSessionModel.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/SkillTables.h"
#include "ui/widgets/skill/SkillPresentation.h"
#include "ui/widgets/skill/SkillLocalState.h"

#include "fairygui/GButton.h"
#include "fairygui/GLoader.h"
#include "fairygui/GTextField.h"
#include "fairygui/UIPackage.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace gameui
{

namespace
{
constexpr auto kPage = skill_presentation::Page::Profession;
constexpr float kContainerWidth = 1120.0f;
constexpr float kContainerHeight = 640.0f;
constexpr float kMaximumScale = 1.35f;
}  // namespace

GComponent* ProfessionPanel::onCreatePanelContent()
{
    return UIPackage::createObject("Panel_Profession", "ProfessionPanel")->as<GComponent>();
}

void ProfessionPanel::onCreate()
{
    m_container = getChild<GComponent>("container");
    m_currentText = m_container->getChild("currentText")->as<GTextField>();
    m_feedbackText = m_container->getChild("feedbackText")->as<GTextField>();
    m_confirmButton = m_container->getChild("confirmButton")->as<GButton>();

    bindCard(0, "choiceLeft");
    bindCard(1, "choiceRight");
    addClickListener(m_confirmButton, AX_CALLBACK_1(ProfessionPanel::onClickConfirm, this));
    addClickListener(m_container->getChild("closeButton"), [this](EventContext*) { onBack(); });
    refreshProfessionChoices();
    layoutForScreen();
}

void ProfessionPanel::onBack()
{
    if (skill_presentation::ownsConflict(kPage))
    {
        skill_presentation::confirmDraft(kPage, m_saveObserver, false, [this] { close(); });
        return;
    }
    close();
}

void ProfessionPanel::onHide()
{
    m_saveObserver.reset();
}

void ProfessionPanel::onShow()
{
    m_saveObserver = SkillLocalState::instance().observe([this] { refreshProfessionChoices(); });
    refreshProfessionChoices();
    layoutForScreen();
}

void ProfessionPanel::onUpdate(float)
{
    layoutForScreen();
}

void ProfessionPanel::onDestroy()
{
    m_container = nullptr;
    m_choiceButtons.fill(nullptr);
    m_currentText = nullptr;
    m_feedbackText = nullptr;
    m_confirmButton = nullptr;
    m_professionIds.fill(0);
}

void ProfessionPanel::bindCard(size_t index, const char* objectName)
{
    m_choiceButtons[index] = m_container->getChild(objectName)->as<GButton>();
    m_choiceButtons[index]->setChangeStateOnClick(false);
    addClickListener(m_choiceButtons[index], [this, index](EventContext*) { onClickCard(index); });
}

int32_t ProfessionPanel::currentProfessionId() const
{
    auto* session = AppContext::get().gameSession();
    if (session && session->selectedCharacter.professionId > 0)
        return session->selectedCharacter.professionId;
    return SkillLocalState::instance().professionId();
}

void ProfessionPanel::refreshCurrentProfession()
{
    auto* session = AppContext::get().gameSession();
    if (!session)
    {
        m_currentText->setText("当前职业信息暂不可用");
        return;
    }

    int32_t id = currentProfessionId();
    if (id <= 0)
    {
        const auto classId = mugen::character_class::fromId(session->selectedCharacter.classID);
        if (classId)
            id = static_cast<int32_t>(mugen::profession::baseProfession(*classId).id);
    }
    const auto* profession = mugen::conf::Config::instance().find<mugen::conf::ProfessionConfig>(id);
    if (!profession)
    {
        m_currentText->setText("当前职业信息暂不可用");
        return;
    }
    m_currentText->setText("当前职业：" + profession->name);
}

void ProfessionPanel::refreshProfessionChoices()
{
    m_professionIds.fill(0);
    refreshCurrentProfession();

    auto* session = AppContext::get().gameSession();
    std::optional<mugen::CharacterClass> classId;
    if (session)
        classId = mugen::character_class::fromId(session->selectedCharacter.classID);
    if (!classId)
    {
        m_selectedProfessionId = 0;
        m_feedbackText->setText("暂时无法读取角色职业信息。");
        m_confirmButton->setTouchable(false);
        m_confirmButton->setGrayed(true);
        for (auto* button : m_choiceButtons)
            button->setVisible(false);
        return;
    }

    const auto& base = mugen::profession::baseProfession(*classId);
    const auto& rows = mugen::conf::Config::instance().table<mugen::conf::ProfessionConfig>();
    size_t candidateCount = 0;
    for (const auto& row : rows)
    {
        if (row.baseClassId != *classId || row.parentProfessionId != base.id)
            continue;
        if (candidateCount == m_professionIds.size())
            break;
        m_professionIds[candidateCount++] = static_cast<int32_t>(row.id);
    }

    for (size_t index = 0; index < m_choiceButtons.size(); ++index)
    {
        const bool available = m_professionIds[index] > 0;
        m_choiceButtons[index]->setVisible(available);
        if (available)
            refreshCard(index);
    }

    const auto& state = SkillLocalState::instance();
    const auto action = state.conflictAction();
    const bool professionConflict = action && action->kind == SkillSave::Kind::Profession;
    const bool retryProfession = professionConflict && state.retryAction() == action;
    if (candidateCount == 0)
    {
        m_selectedProfessionId = 0;
        m_feedbackText->setText("当前没有可选择的进阶方向。");
    }
    else
    {
        const bool selectionAvailable =
            m_selectedProfessionId > 0 &&
            std::find(m_professionIds.begin(), m_professionIds.end(), m_selectedProfessionId) != m_professionIds.end();
        if (professionConflict)
            m_selectedProfessionId = action->target;
        else if (!selectionAvailable)
            m_selectedProfessionId = m_professionIds[0];
        for (size_t index = 0; index < m_choiceButtons.size(); ++index)
            m_choiceButtons[index]->setSelected(m_professionIds[index] == m_selectedProfessionId);
        m_feedbackText->setText("选择一个进阶方向，确认后即可转职。");
    }

    const auto feedback = skill_presentation::saveFeedback(kPage);
    if (!feedback.empty())
        m_feedbackText->setText(feedback);
    m_confirmButton->setTitle(retryProfession ? "重试转职" : "确认转职");
    const bool canConfirm = candidateCount > 0 && !state.saving() && !state.resultUnknown() &&
                            (!state.hasConflict() || retryProfession);
    m_confirmButton->setTouchable(canConfirm);
    m_confirmButton->setGrayed(!canConfirm);
}

void ProfessionPanel::refreshCard(size_t index)
{
    const int32_t id = m_professionIds[index];
    auto* card = m_choiceButtons[index];
    const auto* profession = mugen::conf::Config::instance().find<mugen::conf::ProfessionConfig>(id);
    card->getChild("nameText")->setText(profession->name);
    card->getChild("descriptionText")->setText(profession->description);
    card->getChild("currentBadge")->setVisible(id == currentProfessionId());

    auto* previewHint = card->getChild("previewHint")->as<GTextField>();
    const auto* tree = mugen::profession::findSkillTree(static_cast<mugen::conf::ProfessionId>(id),
                                                        mugen::conf::EnumTreeCategory::FirstProfession);
    size_t visibleIcons = 0;
    if (tree)
    {
        for (const auto leafId : tree->leafIds)
        {
            if (leafId == mugen::conf::SkillLeafId::None)
                continue;
            const auto* leaf = mugen::conf::Config::instance().find<mugen::conf::SkillLeafConfig>(
                static_cast<int32_t>(leafId));
            if (!leaf || leaf->icon.empty())
                continue;
            auto* icon = card->getChild("skillIcon" + std::to_string(visibleIcons))->as<GLoader>();
            icon->setURL(leaf->icon);
            icon->setVisible(true);
            if (++visibleIcons == 3)
                break;
        }
    }

    for (size_t iconIndex = visibleIcons; iconIndex < 3; ++iconIndex)
    {
        auto* icon = card->getChild("skillIcon" + std::to_string(iconIndex))->as<GLoader>();
        icon->setURL("");
        icon->setVisible(false);
    }
    previewHint->setText(visibleIcons > 0 ? "该方向的\n代表技能" : "暂无技能\n预览");
}

void ProfessionPanel::layoutForScreen()
{
    if (!m_container || !getContent())
        return;
    const float screenWidth = getContent()->getWidth();
    const float screenHeight = getContent()->getHeight();
    if (screenWidth == m_layoutWidth && screenHeight == m_layoutHeight)
        return;

    const float scale = std::min({screenWidth / kContainerWidth, screenHeight / kContainerHeight, kMaximumScale});
    m_container->setScale(scale, scale);
    m_container->setPosition((screenWidth - kContainerWidth * scale) * 0.5f,
                             (screenHeight - kContainerHeight * scale) * 0.5f);
    m_layoutWidth = screenWidth;
    m_layoutHeight = screenHeight;
}

void ProfessionPanel::onClickCard(size_t index)
{
    if (m_professionIds[index] <= 0)
        return;
    const auto& state = SkillLocalState::instance();
    if (state.saving() || state.resultUnknown() || state.hasConflict())
    {
        refreshProfessionChoices();
        return;
    }
    m_selectedProfessionId = m_professionIds[index];
    for (size_t cardIndex = 0; cardIndex < m_choiceButtons.size(); ++cardIndex)
        m_choiceButtons[cardIndex]->setSelected(m_professionIds[cardIndex] == m_selectedProfessionId);

    const auto* profession = mugen::conf::Config::instance().find<mugen::conf::ProfessionConfig>(m_selectedProfessionId);
    m_feedbackText->setText("已选择：" + profession->name + "。确认后即可生效。");
}

void ProfessionPanel::onClickConfirm(EventContext*)
{
    auto& state = SkillLocalState::instance();
    if (state.saving() || state.resultUnknown() || m_selectedProfessionId <= 0)
        return;
    if (state.hasConflict())
    {
        const auto action = state.retryAction();
        if (action && action->kind == SkillSave::Kind::Profession && action->target == m_selectedProfessionId)
            skill_presentation::confirmDraft(kPage, m_saveObserver, true);
        else
            refreshProfessionChoices();
        return;
    }
    const std::weak_ptr<void> subscription = m_saveObserver;
    state.changeProfession(m_selectedProfessionId, [this, subscription](bool success, std::string_view reason) {
        if (subscription.expired())
            return;
        refreshProfessionChoices();
        const auto& current = SkillLocalState::instance();
        if (!current.resultUnknown() && !current.hasConflict())
            m_feedbackText->setText(success ? std::string("转职成功。") : std::string(reason));
    });
}

}  // namespace gameui
