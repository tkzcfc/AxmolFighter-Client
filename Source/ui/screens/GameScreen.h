#pragma once

#include "net/NetAgent.h"
#include "ui/core/Navigation.h"
#include "ui/core/Screen.h"
#include "ui/battle/BattleBootParams.h"
#include "ui/battle/BattleMode.h"
#include "ui/input/KeyBindings.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace gameui
{

class LocalBattleMode;
class NetBattleMode;
class BattleRecoveryPanel;
class BattleHudPanel;
class UIWidget;
class BattleResultPanel;
class MessageDialog;
class StoryController;

class GameScreen : public Screen
{
public:
    typedef Screen Super;

public:
    GameScreen();
    explicit GameScreen(LocalBattleParams local);
    explicit GameScreen(NetBattleParams net);
    ~GameScreen() override;

    virtual void onEnter() override;
    virtual void onExit() override;
    void onUpdate(float delta) override;
    void onBack() override;
    virtual void onImGUIRender() override;
    bool isReadyToReveal() const override;
    bool isPartyBattle(std::uint32_t battleId) const;
    // 断线时页面可能还在预加载，不能等到创建模式或切屏才停用旧入口。
    void invalidateBattleSession();
#if _AX_TESTS
    const LocalBattleParams* localParamsForTest() const { return m_local ? &*m_local : nullptr; }
#endif

    void onKeyPressed(ax::EventKeyboard::KeyCode code, ax::Event* event);
    void onKeyReleased(ax::EventKeyboard::KeyCode code, ax::Event* event);

protected:
    void onDeactivate() override;

private:
#if _AX_TESTS
    friend class GameScreenFailureFixture;
#endif
    enum class Failure { None, Widget, Return, AwaitingConfirmation, AwaitingPartyReturn, AwaitingDuelEnd };
    void returnToTown();
    std::function<void()> leaveHandler();
    void dismissChoice();
    void closeLoadingBack();
    bool currentFailure(const BattleDelivery& delivery) const;
    const char* leaveQuestion() const;
    void presentFailure();
    void presentRecoveryFailure();
    std::function<void()> recoveryConfirmation();
    bool dialogAvailable() const;
    void recoverNavigation();
    void onLoadingRevealed() override;
    void onPrepareLoad() override;
    bool initInput();
    void removeKeyboardListener();
    std::unique_ptr<IBattleMode> createBattleMode();
    void setInputFromKey(ax::EventKeyboard::KeyCode code, bool pressed);
    // 进入战斗（本地副本）时通知 game 服离开城镇场景。
    void leaveTownScene();
    // 终点房胜利或失败后暂停，并打开结算界面。
    void openDungeonResult(LocalBattleMode& local, const DungeonBattleResult& result);
    // 复活等待只读取本地房间事实，选择由屏幕更新提交。
    void updateBattleRecovery(LocalBattleMode& local);
    // 组队副本全员复活等待：成员共享已用/上限复活次数，提交后等待权威帧改变房间事实。
    void updateNetRecovery(NetBattleMode& net);
    void closeBattleRecovery();
    // 失败弹窗绑定当前候选，纠错和终局会撤销旧选择。
    void presentEntryFailure();
    void presentNetEnding(NetBattleMode& net);

private:
    struct CallbackLifetime {};
    // 页面只进入一次。失效后不再签发回调，也不能由迟到的加载完成重新激活。
    std::shared_ptr<CallbackLifetime> m_callbacks = std::make_shared<CallbackLifetime>();
    std::optional<LocalBattleParams> m_local;
    std::optional<NetBattleParams> m_net;
    // NetBattleMode 持有代理引用，必须先于代理析构。
    net::NetAgent m_network;
    std::unique_ptr<IBattleMode> m_battleMode;
    // 本地剧情门控与播放边界；联网与离线练习不创建。
    std::unique_ptr<StoryController> m_story;
    // 物理键 → 逻辑输入。
    KeyBindings m_keyBindings;
    ax::EventListenerKeyboard* m_keyboardListener = nullptr;
    // 战斗模式完成初始化。
    bool m_battleInitialized                    = false;
    bool m_hudOpened                              = false;
    bool m_resultShown                            = false;
    bool m_entryFailureShown                       = false;
    bool m_finalPoseVisible                        = false;
    NavigationTicket m_navigation;
    Failure m_failure = Failure::None;
    bool m_leaveAfterLoad = false;
    bool m_recoveringLeave = false;
    bool m_hudFailed = false;
    bool m_offerLeave = false;
    bool m_resumeAfterChoice = false;
    std::optional<BattleDelivery> m_failedDelivery;
    std::weak_ptr<UIWidget> m_loadingBack;
    std::weak_ptr<BattleHudPanel> m_hud;
    std::weak_ptr<MessageDialog> m_choice;
    float m_dialogDelay = 0;
    std::weak_ptr<MessageDialog> m_recoveryFailureDialog;
    std::weak_ptr<BattleResultPanel> m_resultPanel;
    std::optional<DungeonBattleResult> m_retryResult;
    std::weak_ptr<BattleRecoveryPanel> m_recoveryPanel;
};

}  // namespace gameui
