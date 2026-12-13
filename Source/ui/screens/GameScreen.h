#pragma once

#include "ui/core/Screen.h"
#include "ui/battle/BattleBootParams.h"
#include "ui/battle/BattleMode.h"
#include "ui/input/KeyBindings.h"

#include <map>
#include <memory>
#include <optional>

namespace gameui
{

class LocalBattleMode;
class NetBattleMode;
class BattleRecoveryPanel;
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
    virtual void onImGUIRender() override;
    bool isReadyToReveal() const override;

    void onKeyPressed(ax::EventKeyboard::KeyCode code, ax::Event* event);
    void onKeyReleased(ax::EventKeyboard::KeyCode code, ax::Event* event);

private:
    void onLoadingRevealed() override;
    void onPrepareLoad() override;
    bool initInput();
    std::unique_ptr<IBattleMode> createBattleMode();
    void setInputFromKey(ax::EventKeyboard::KeyCode code, bool pressed);
    // 进入战斗（本地副本）时通知 game 服离开城镇场景。
    void leaveTownScene();
    // 终点房胜利或失败后暂停，并打开结算界面。
    void openDungeonResult(LocalBattleMode& local);
    // 复活等待只读取本地房间事实，选择由屏幕更新提交。
    void updateBattleRecovery(LocalBattleMode& local);
    // 组队副本全员复活等待：成员共享已用/上限复活次数，提交后等待权威帧改变房间事实。
    void updateNetRecovery(NetBattleMode& net);
    void closeBattleRecovery();
    // 初次 Failed 保留遮盖；本地与决斗确认后切城，组队确认后走既有 requestLeave 等 1424。转场 Failed 保留已发布房间，弹窗一次。
    void presentEntryFailure();
    void presentNetEnding(NetBattleMode& net);

private:
    std::optional<LocalBattleParams> m_local;
    std::optional<NetBattleParams> m_net;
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
    // 权威返城参数取走后只排队切屏一次，旧屏幕不再推进战斗或打开面板。
    bool m_netTownReturnQueued                     = false;
    bool m_entryFailureShown                       = false;
    bool m_finalPoseVisible                        = false;
    std::weak_ptr<BattleRecoveryPanel> m_recoveryPanel;
};

}  // namespace gameui
