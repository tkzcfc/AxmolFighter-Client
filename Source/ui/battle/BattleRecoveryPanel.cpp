#include "ui/battle/BattleRecoveryPanel.h"

#include "fmt/format.h"

#include <utility>

namespace gameui
{

BattleRecoveryPanel::BattleRecoveryPanel(int32_t usedRevives, int32_t maxRevives)
    : m_usedRevives(usedRevives), m_maxRevives(maxRevives)
{}

void BattleRecoveryPanel::onCreate()
{
    refreshRevives();
    addClickListener(getChild<GButton>("btnRevive"), [this](EventContext*) { submitAction(Action::Revive); });
    addClickListener(getChild<GButton>("btnReturn"), [this](EventContext*) { onBack(); });
}

void BattleRecoveryPanel::onBack()
{
    if (m_submitted || getState() != UIState::Visible)
        return;
    // 询问期间保留未提交状态，取消后仍可选择复活。
    if (m_leave)
        m_leave();
    else
        submitAction(Action::ReturnToTown);
}

void BattleRecoveryPanel::setRevives(int32_t usedRevives, int32_t maxRevives)
{
    if (m_usedRevives == usedRevives && m_maxRevives == maxRevives)
        return;
    m_usedRevives = usedRevives;
    m_maxRevives  = maxRevives;
    refreshRevives();
}

void BattleRecoveryPanel::refreshRevives()
{
    const bool available = m_usedRevives < m_maxRevives;
    getContent()->getController("revive")->setSelectedPage(available ? "available" : "unavailable");
    auto* reviveButton = getChild<GButton>("btnRevive");
    reviveButton->setVisible(available);
    reviveButton->setTouchable(available && !m_submitted);
    reviveButton->setGrayed(!available || m_submitted);
    auto* returnButton = getChild<GButton>("btnReturn");
    returnButton->setTouchable(!m_submitted);
    returnButton->setGrayed(m_submitted);
    getChild<GTextField>("txtRevives")->setText(fmt::format("{} / {}", m_usedRevives, m_maxRevives));
    if (!m_submitted)
        getChild<GTextField>("txtDescription")->setText(available ? "复活后可继续战斗，也可返回城镇。"
                                                               : "复活次数已用尽，请返回城镇。");
}

std::optional<BattleRecoveryPanel::Action> BattleRecoveryPanel::takeAction()
{
    return std::exchange(m_action, std::nullopt);
}

void BattleRecoveryPanel::submitAction(Action action)
{
    if (m_submitted || getState() != UIState::Visible)
        return;
    if (action == Action::Revive && m_usedRevives >= m_maxRevives)
        return;

    m_submitted = true;
    m_action    = action;
    refreshRevives();
    getChild<GTextField>("txtDescription")->setText(action == Action::Revive ? "正在复活…" : "正在返回城镇…");
}

void BattleRecoveryPanel::onShow()
{
    if (auto* transition = m_content->getTransition("fadeIn"))
        transition->play();
}

void BattleRecoveryPanel::onStopAnimations()
{
    if (m_content)
        if (auto* transition = m_content->getTransition("fadeIn"))
            transition->stop();
}

}  // namespace gameui
