#pragma once
#include <optional>

#include "ui/battle/BattleTouchInput.h"
#include "ui/battle/HotbarPaging.h"
#include "ui/widgets/common/Panel.h"
#include "ui/widgets/common/VirtualJoystick.h"
#include "mugen/core/ecs/Entity.h"

#include <cstdint>
#include <string>
#include <vector>

namespace gameui
{

class IBattleMode;

// 战斗内 HUD：玩家状态、技能按钮与冷却、摇杆、目标/首领血条、Buff 图标和暂停按钮。
// 每帧只读取战斗世界数据，触屏与键盘输入共用战斗模式的采样器。
class BattleHudPanel : public Panel
{
public:
    explicit BattleHudPanel(IBattleMode& battle);

protected:
    std::vector<std::string> getPackages() const override
    {
        return {"UI/Common_Base", "UI/Res_SkillIcons", "UI/Res_BuffIcons", "UI/Screen_Battle"};
    }

    GComponent* onCreatePanelContent() override
    {
        return UIPackage::createObject("Screen_Battle", "BattleHudPanel")->as<GComponent>();
    }

    void onCreate() override;
    void onUpdate(float dt) override;
    void onDestroy() override;

private:
    struct SkillButtonBinding
    {
        GButton* button = nullptr;
        GLoader* cdMask = nullptr;
        GTextField* cdText = nullptr;
        // 绑定的技能条目；空表示该按钮未绑定技能。
        std::optional<mugen::sim::SkillEntryKey> entry;
        // 触屏按下/松开对应的逻辑键。
        mugen::sim::InputKey key = mugen::sim::InputKey::None;
        // 当前手指及取消代次，不随栏位重新绑定沿用。
        BattleTouchInput::ButtonTouch touch;
    };

    void bindSkillButtons();
    void bindFixedButton(size_t buttonIndex);
    void bindSkillButton(size_t skillIndex);
    void syncWarningTouch();
    void clearTouchOwners();
    void applyCurrentHotbarPage();
    void updatePageFlipLabel();
    void onClickPageFlip(EventContext* context);
    void bindJoystick();
    void onClickPause(EventContext* context);

    void updatePlayer(mugen::Entity player);
    void updateSkills(mugen::Entity player);
    void updateSkillSlot(const SkillButtonBinding& binding, mugen::Entity player);
    void updateBuffs(mugen::Entity player);
    void updateTarget(mugen::Entity player);
    void updateCombo(mugen::Entity player);

    IBattleMode& m_battle;
    BattleTouchInput& m_touchInput;

    GComponent* m_playerStatus = nullptr;
    GProgressBar* m_playerHp = nullptr;
    GProgressBar* m_playerMp = nullptr;
    GProgressBar* m_playerEp = nullptr;
    GComponent* m_targetBar = nullptr;
    GComponent* m_bossBar = nullptr;
    GComponent* m_namedTargetBar = nullptr;
    GTextField* m_comboCount = nullptr;
    GTextField* m_comboGrade = nullptr;
    GTextField* m_comboExperience = nullptr;
    GList* m_buffList = nullptr;
    GButton* m_pageFlipButton = nullptr;

    VirtualJoystick m_joystick;
    HotbarPager m_pager;

    std::vector<SkillButtonBinding> m_fixedButtons;
    std::vector<SkillButtonBinding> m_skillButtons;
    int32_t m_portraitRoleId = 0;
    std::optional<int32_t> m_targetRoleId;
};

}  // namespace gameui
