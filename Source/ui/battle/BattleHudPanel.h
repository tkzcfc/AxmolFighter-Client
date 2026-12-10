#pragma once
#include <optional>
#include <memory>

#include "ui/battle/BattleTouchInput.h"
#include "ui/battle/HotbarPaging.h"
#include "ui/widgets/common/Panel.h"
#include "ui/widgets/common/VirtualJoystick.h"
#include "mugen/core/ecs/Entity.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace gameui
{

class IBattleMode;
class BattleTextPresentation;

// 战斗内 HUD：玩家状态、技能按钮与冷却、神器活动槽、摇杆、目标/首领血条、Buff 图标和暂停按钮。
// 每帧只读取战斗世界数据，触屏与键盘输入共用战斗模式的采样器。
class BattleHudPanel : public Panel
{
public:
    explicit BattleHudPanel(IBattleMode& battle);
    // 借用的文本节点在本对象的 onDestroy 中先于 UIWidget 释放，析构需在 cpp 中可见完整类型。
    ~BattleHudPanel() override;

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
    // 绑定神器活动槽两格按钮；独立于固定/装配栏按钮，不参与翻页，装配栏为空时仍会执行。
    void bindArtifactButtons();
    void syncWarningTouch();
    void clearTouchOwners();
    void applyCurrentHotbarPage();
    void updatePageFlipLabel();
    void onClickPageFlip(EventContext* context);
    void bindJoystick();
    void onClickPause(EventContext* context);
    // 绑定自动战斗开关按钮；发布包缺节点时警告一次并跳过（与神器槽同族容错）。
    void bindAutoButton();
    // 自动开关不是模拟输入：只挂普通点击回调，绝不进入触屏采样通路。
    void onClickAutoFight(EventContext* context);
    // 逐帧从战斗模式投影自动开关状态；自动可被物理输入悄悄解除，必须轮询而非缓存。
    void updateAutoButton();

    void updatePlayer(mugen::Entity player);
    void updateSkills(mugen::Entity player);
    // 刷新神器活动槽两格的占用、禁用与冷却显示；只投影 HudView 事实，不重算规则。
    void updateArtifacts(mugen::Entity player);
    // 收起并复位两个神器槽，同时取消未结束的神器触屏按下。
    void hideArtifactSlots();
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
    // 自动战斗开关按钮；发布包未提供节点时为空。
    GButton* m_autoButton = nullptr;

    VirtualJoystick m_joystick;
    HotbarPager m_pager;

    std::vector<SkillButtonBinding> m_fixedButtons;
    std::vector<SkillButtonBinding> m_skillButtons;
    // 神器活动槽两格绑定；与固定/装配栏按钮相互独立，entry 恒为空，键固定为 Artifact1/Artifact2。
    std::array<SkillButtonBinding, 2> m_artifactButtons{};
    // 借用 battleText 节点的文本表现；先于 UIWidget 节点/包释放。
    std::unique_ptr<BattleTextPresentation> m_textPresentation;
    // 最近一次排空文本时采用的渲染时代次。
    std::uint64_t m_textEpoch = 0;
    int32_t m_portraitRoleId = 0;
    std::optional<int32_t> m_targetRoleId;
};

}  // namespace gameui
