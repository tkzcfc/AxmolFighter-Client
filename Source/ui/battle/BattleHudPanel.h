#pragma once
#include <optional>
#include <memory>

#include "ui/battle/BattleTouchInput.h"
#include "ui/battle/HotbarPaging.h"
#include "ui/battle/NetBattleMode.h"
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
class MessageDialog;
class NetBattleMode;

// 队友 HUD 一行的绑定句柄；血量与倒下状态逐帧从战斗世界投影。
struct PartyHudRow
{
    std::uint32_t slot = 0;
    std::int64_t playerId = 0;
    GComponent* item = nullptr;
    GTextField* nameText = nullptr;
    GProgressBar* hpBar = nullptr;
    GTextField* leaderMark = nullptr;
    GController* stateController = nullptr;
};

// 战斗内 HUD：玩家状态、技能按钮与冷却、神器活动槽、摇杆、目标/首领血条、Buff 图标和暂停按钮。
// 每帧只读取战斗世界数据，触屏与键盘输入共用战斗模式的采样器。
class BattleHudPanel : public Panel
{
public:
    explicit BattleHudPanel(IBattleMode& battle);
    void setLeaveHandler(std::function<void()> handler);
    void markRevealed() { m_revealed = true; }
    void dismissPause();
    // 借用的文本节点在本对象的 onDestroy 中先于 UIWidget 释放，析构需在 cpp 中可见完整类型。
    ~BattleHudPanel() override;

protected:
    std::vector<std::string> getPackages() const override
    {
        return {"UI/Common_Base", "UI/Res_SkillIcons", "UI/Res_BuffIcons", "UI/Screen_Battle"};
    }

    const ComponentExport* requiredComponent() const override { return &kComponent; }

    GComponent* onCreatePanelContent() override
    {
        return UIPackage::createObject(kComponent.packageName, kComponent.itemName)->as<GComponent>();
    }

    void onCreate() override;
    void onBack() override;
    void onUpdate(float dt) override;
    void onDestroy() override;

private:
    static constexpr ComponentExport kComponent{"Screen_Battle", "BattleHudPanel"};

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
    // 控件以安全区域底边定位，较小安全区等比缩放，保留摇杆、武装和技能区之间的空隙。
    void layoutTouchControls();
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
    void refreshHud(float dt);
    void showTransition(bool visible);
    void updateSkills(mugen::Entity player);
    // 组队副本队友栏：只在 PartyDungeon 战斗显示，逐帧投影血量/倒下/队长标记。
    void bindPartyHud();
    void updatePartyHud();
    void rebuildPartyRows(const std::vector<NetBattleRosterPlayer>& roster, std::uint32_t localSlot);
    // 刷新神器活动槽两格的占用、禁用与冷却显示；只投影 HudView 事实，不重算规则。
    void updateArtifacts(mugen::Entity player);
    // 收起并复位两个神器槽，同时取消未结束的神器触屏按下。
    void hideArtifactSlots();
    void updateSkillSlot(const SkillButtonBinding& binding, mugen::Entity player);
    void updateBuffs(mugen::Entity player);
    void updateTarget(mugen::Entity player);
    void updateCombo(mugen::Entity player);

    IBattleMode& m_battle;
    std::function<void()> m_leave;
    std::weak_ptr<MessageDialog> m_pause;
    bool m_paused = false;
    GComponent* m_transition = nullptr;
    bool m_revealed = false;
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
    // 队友 HUD；发布包未提供节点时为空。
    GComponent* m_partyHud = nullptr;
    GList* m_partyHudList = nullptr;
    std::vector<PartyHudRow> m_partyRows;
    // 最近一次重建队友栏所用的名单；名单变化时整行重建。
    std::vector<NetBattleRosterPlayer> m_partyRoster;

    VirtualJoystick m_joystick;
    HotbarPager m_pager;

    std::vector<SkillButtonBinding> m_fixedButtons;
    std::vector<SkillButtonBinding> m_skillButtons;
    // 神器活动槽两格绑定；与固定/装配栏按钮相互独立，entry 恒为空，键固定为 Artifact1/Artifact2。
    std::array<SkillButtonBinding, 2> m_artifactButtons{};
    // 上次应用的安全区边界；尺寸不变时保留按钮自身的按下缩放效果。
    std::optional<std::array<float, 4>> m_touchLayoutBounds;
    // 借用 battleText 节点的文本表现；先于 UIWidget 节点/包释放。
    std::unique_ptr<BattleTextPresentation> m_textPresentation;
    // 最近一次排空文本时采用的渲染时代次。
    std::uint64_t m_textEpoch = 0;
    int32_t m_portraitRoleId = 0;
    std::optional<int32_t> m_targetRoleId;
};

}  // namespace gameui
