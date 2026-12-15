#pragma once

#include "ui/battle/BattleMode.h"
#include "ui/battle/BattlePresentation.h"
#include "ui/battle/BattleBootParams.h"
#include "mugen/sim/World.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/input/FrameInput.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/replay/Replay.h"
#include "mugen/sim/view/WorldView.h"
#include "mugen/sim/view/HudView.h"
#include "ui/battle/BattleDebugPanel.h"
#include "ui/battle/BattleTouchInput.h"
#include "ui/battle/LocalPresentationBatch.h"
#include "ui/battle/LocalAutoFightController.h"

#include <cstdint>
#include <functional>
#include <optional>

namespace gameui
{

class LocalBattleMode : public IBattleMode
{
public:
    LocalBattleMode();
    explicit LocalBattleMode(int32_t roomId);
    explicit LocalBattleMode(LocalBattleParams params);
    ~LocalBattleMode() override;

    bool init(ax::Node& screenRoot) override;
    void onUpdate(float delta) override;
    bool presentationReady() const override;
    PresentationAck lastPresentationAck() const override { return m_hud.lastAck(); }
    bool hasPublishedPresentation() const override { return m_hud.published(); }
    BattleDelivery delivery() const override { return m_presentation.delivery(); }
    bool retryPresentation(uint64_t candidate) override;
    void acknowledgeReveal(uint64_t batch) override;
    void setControlsBlocked(bool blocked) override;
    bool gameplayControlsFrozen() const override;
    const mugen::sim::World& hudWorld() const override;
    mugen::Entity hudLocalPlayer() const override;
    void setKey(mugen::sim::InputKey key, bool down, mugen::sim::InputSource source,
                uint32_t physicalId) override;
    void setDirectionKey(mugen::sim::DirectionKey key, bool down, mugen::sim::InputSource source,
                         uint32_t physicalId) override;
    mugen::sim::InputSampler& sampler() override { return m_sampler; }
    BattleTouchInput& touchInput() override { return m_touchInput; }
    void onExit() override;
    std::uint64_t textEpoch() const noexcept override;
    std::vector<mugen::sim::PresentationEvent> takeTextBatch() override;
    bool textPresentationRevealed() const noexcept override { return !m_presentation.frozen(); }
    void onLoadingRevealed() override { acknowledgeReveal(delivery().batch); }
    void renderDebugPanel(const std::function<void()>& onLeave);
    // 切换碰撞框调试绘制，只影响表现层。
    void toggleCollisionDebug();

    void setReplayPath(std::string path) { m_replayPath = std::move(path); }
    const mugen::sim::World& world() const override { return m_world; }
    // 当前槽位 0 的完整代际句柄；入口身份以当前 World 为准，而非引导缓存。
    mugen::Entity localPlayer() const override { return mugen::sim::view::playerEntity(m_world, 0); }

    int32_t roomId() const { return m_roomId; }
    int32_t autotestFrames() const { return m_autotestFrames; }
    // 按钮只提交下一帧系统命令。
    void requestRevive()
    {
        if (!gameplayControlsFrozen())
            m_systemCommands.push_back(mugen::sim::ReviveCommand{});
    }
    void requestReturnToTown() { m_systemCommands.push_back(mugen::sim::ReturnToTownCommand{}); }
    // 客户端请求房间导演进入 StoryDoing；剧情身份由调用方保留并与观察结果比对。
    void requestStoryBegin(std::int64_t storyId);
    // 播放完成或取消后请求继续挂起的房间转场。
    void requestStoryResume();
    // 当前本地玩家角色对应的创角职业（1/2/4）；非创角角色返回 0。
    int32_t storyRoleClassId() const;
    // HUD 暂停按钮复用调试暂停开关，只停止本地推进。
    void setPaused(bool paused) override { m_debugPaused = paused; }
    // 练习模式只有对手使用独立的自动控制器，玩家始终手动操作。
    bool isAutoFightSupported() const override { return !m_offlinePractice; }
    // 开启重新武装本地自动战斗；关闭立即交还控制权。
    void setAutoFightEnabled(bool enabled) override
    {
        if (enabled && isAutoFightSupported() && !gameplayControlsFrozen())
            m_autoFight.reset();
        else
            m_autoFight.stop();
    }
    // HUD 逐帧查询自动战斗开关，临时手动接管期间仍显示开启。
    bool isAutoFightEnabled() const override { return m_autoFight.isActive(); }
    // 最近一次受到伤害数字事件的非英雄角色，供 HUD 目标血条使用。
    mugen::Entity lastHurtTarget() const override { return m_hud.lastHurtTarget(); }
    bool returnToTownRequested() const
    {
        return mugen::sim::view::readBattleRoom(m_world, m_localPlayer).returnToTown;
    }
    // 失败，或终点房胜利后才有值，且须等该终局世界已被 Presented。普通房清完只开门，不产生结算。
    const DungeonBattleResult* result() const
    {
        return (m_result && m_resultPresented) ? &*m_result : nullptr;
    }
    // 终局已写入但尚未对表现确认；剧情不得据此取消并排队续播。
    bool hasLatchedResult() const { return m_result.has_value(); }

private:
#ifdef _AX_TESTS
    friend class LocalBattleFrameTestAccess;
#endif
    bool updateFrame(float delta);
    void syncControlFreeze(bool wasFrozen);

    int32_t m_roomId         = 0;
    int32_t m_copyId         = 0;
    int32_t m_roleId         = 0;
    int32_t m_petId          = 0;
    int32_t m_autotestFrames = 0;
    bool m_offlinePractice = false;
    int32_t m_level = 0;
    int32_t m_opponentRoleId = 0;
    int32_t m_opponentLevel = 1;
    OfflineOpponentPolicy m_opponentPolicy = OfflineOpponentPolicy::ChaseAndTap;
    mugen::sim::World m_world;
    // 本地按键采样器。
    mugen::sim::InputSampler m_sampler;
    // 本地客户端自动战斗；物理输入出现后立即交还控制权。
    LocalAutoFightController m_autoFight;
    mugen::sim::InputSampler m_opponentSampler;
    LocalAutoFightController m_opponentAutoFight;
    // 触屏取消代次归生产者所有，即使 HUD 尚未创建也在采样前更新。
    BattleTouchInput m_touchInput{m_sampler};
    mugen::sim::Replay m_replay;
    std::string m_replayPath;
    BattlePresentation m_presentation;
    bool m_controlsBlocked = false;
    // 上次确认以来所有 tick 的完整表现事件。
    LocalPresentationBatch m_presentationBatch;
    float m_accumulator    = 0.0f;
    bool m_initialized     = false;
    bool m_debugPaused     = false;
    bool m_debugSingleStep = false;
    BattleDebugPanel m_debugPanel;
    // 待提交输入及最近的房间表现消息。
    std::vector<mugen::sim::SystemCommand> m_systemCommands;
    std::string m_roomMessage;
    // 本场结算，只写入一次。
    std::optional<DungeonBattleResult> m_result;
    // 终局世界完成 Presented 后才对 HUD / 结算面板公开。
    bool m_resultPresented = false;
    BattleHudPublication m_hud;
    BattleInputBoundary m_inputBoundary;
    void subscribeAppearanceEvents();
    // 记录一次结算。重复的胜负事件不再覆盖。
    void latchResult(bool win);
    void applyPresentationAck(PresentationAck ack);
    void refreshLocalAppearance();
    int32_t resolveFollowPetId() const;
    void refreshFollowPet();

    class WorldPresenterHolder;
    std::unique_ptr<WorldPresenterHolder> m_presenter;
    mugen::Entity m_localPlayer{};
    mugen::Entity m_opponentPlayer{};
};

}  // namespace gameui
