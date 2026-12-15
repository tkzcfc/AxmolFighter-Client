#pragma once

#include "ui/widgets/common/Panel.h"

#include <cstdint>
#include <optional>

namespace gameui
{

// 本地副本倒下后的选择；不持有战斗模式或屏幕，命令由屏幕下一次更新提交。
class BattleRecoveryPanel : public Panel
{
public:
    enum class Action
    {
        Revive,
        ReturnToTown,
    };

    BattleRecoveryPanel(int32_t usedRevives, int32_t maxRevives);

    void setRevives(int32_t usedRevives, int32_t maxRevives);
    void setLeaveHandler(std::function<void()> handler) { m_leave = std::move(handler); }
    // 一次选择只交付一次；等待房间状态变化期间不允许重复提交。
    std::optional<Action> takeAction();

protected:
    std::vector<std::string> getPackages() const override { return {"UI/Common_Base", "UI/Screen_Battle"}; }

    GComponent* onCreatePanelContent() override
    {
        return UIPackage::createObject("Screen_Battle", "BattleRecoveryPanel")->as<GComponent>();
    }

    void onCreate() override;
    void onBack() override;
    void onShow() override;
    void onStopAnimations() override;

private:
    void refreshRevives();
    void submitAction(Action action);

    int32_t m_usedRevives;
    int32_t m_maxRevives;
    bool m_submitted = false;
    std::function<void()> m_leave;
    std::optional<Action> m_action;
};

}  // namespace gameui
