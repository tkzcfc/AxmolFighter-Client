#include "GameScreen.h"

#include "AppContext.h"
#include "TownScreen.h"
#include "mugen/conf/ReflectedConfig.h"
#include "resource/builtin/MapResource.h"
#include "resource/builtin/RoleEffectHelper.h"
#include "ui/battle/BattleHudPanel.h"
#include "ui/battle/BattleRecoveryPanel.h"
#include "ui/battle/BattleResultPanel.h"
#include "ui/battle/LocalBattleMode.h"
#include "ui/battle/LocalLoadout.h"
#include "ui/battle/LocalRoleUtils.h"
#include "ui/battle/NetBattleMode.h"
#include "ui/battle/StoryController.h"
#include "ui/core/ScreenManager.h"
#include "ui/input/InputFocus.h"
#include "ui/widgets/common/MessageDialog.h"

#include <net/client_game.pb.h>

#include "imgui.h"

namespace gameui
{

namespace
{
std::weak_ptr<MessageDialog> showLeaveChoice(std::string_view message, bool surrender,
                                             std::function<void()> confirm, std::function<void()> cancel)
{
    auto dialog = MessageDialog::show(message, std::move(confirm), std::move(cancel),
                                      MessageDialog::BackPolicy::Cancel).lock();
    if (dialog)
    {
        dialog->getRoot()->setOpaque(true);
        dialog->getChild<GButton>("confirmButton")->setTitle(surrender ? "确认投降" : "确认离场");
        dialog->getChild<GButton>("cancelButton")->setTitle("取消");
    }
    return dialog;
}

// 资源预载期间 Screen 尚未激活，由独立控件统一接收触控和 Esc。
class BattleLoadingBack final : public UIWidget
{
public:
    explicit BattleLoadingBack(std::function<void()> leave) : m_leave(std::move(leave)) {}

private:
    void onCreate() override
    {
        auto* button = UIPackage::createObject("Common_Base", "ButtonBack")->as<GButton>();
        button->name = "loadingBack";
        button->setPosition(24, 22);
        getRoot()->addChild(button);
        addClickListener(button, [this](EventContext*) {
            if (getUIManager()->getTopRenderedWidget() == this)
                getUIManager()->requestBack();
        });
    }
    void onBack() override { m_leave(); }
    std::function<void()> m_leave;
};

// 命令行启动没有上一级城镇或登录会话。重新进入时复用原参数，不重建常驻资源。
class OfflineEntry final : public Screen
{
public:
    explicit OfflineEntry(LocalBattleParams params) : m_params(std::move(params)) {}
    void onUpdate(float) override
    {
        if (m_navigation || !m_dialog.expired())
            return;
        m_dialog = MessageDialog::show("离线战斗已结束。是否重新进入？", [this] {
            m_navigation = getScreenManager()->switchFrom<GameScreen>(*this, m_params);
        }, [] { ax::Director::getInstance()->end(); });
        if (auto dialog = m_dialog.lock())
        {
            dialog->getChild<GButton>("confirmButton")->setTitle("重新进入");
            dialog->getChild<GButton>("cancelButton")->setTitle("退出游戏");
        }
    }

private:
    LocalBattleParams m_params;
    NavigationTicket m_navigation;
    std::weak_ptr<MessageDialog> m_dialog;
};

// 把可选返城来源回填到既有 TownBootParams 整型字段；缺省才表示真正无来源（保持默认返城）。
TownBootParams townBootFromReturn(const std::optional<TownReturnSource>& source)
{
    if (!source)
        return {};
    TownBootParams boot;
    boot.townId = source->townId;
    // Fixed → int 是 TownBootParams 形状不变下唯一的有损边界：半值向上取整。
    boot.spawnX = static_cast<int32_t>(source->x.roundHalfUp().toInt());
    boot.spawnZ = static_cast<int32_t>(source->z.roundHalfUp().toInt());
    boot.facing = source->facing;
    return boot;
}
}  // namespace

GameScreen::GameScreen() = default;

GameScreen::GameScreen(LocalBattleParams local) : m_local(std::move(local)) {}

GameScreen::GameScreen(NetBattleParams net) : m_net(std::move(net)) {}

GameScreen::~GameScreen() = default;

bool GameScreen::isPartyBattle(std::uint32_t battleId) const
{
    // 加载期间模式还没创建，场次由已挂接的入场参数确定。
    return m_callbacks && m_net && m_net->kind == NetBattleKind::PartyDungeon && m_net->battleId == battleId;
}

void GameScreen::invalidateBattleSession()
{
    if (!m_net || !m_callbacks)
        return;

    // 先撤销已取出的确认回调。此时旧页仍可能是栈顶，不能只依赖 isLeaving。
    m_callbacks.reset();
    m_navigation.cancel();
    m_battleInitialized = false;
    removeKeyboardListener();
    if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()))
    {
        net->invalidateSession();
        if (InputFocus::sampler() == &net->sampler())
            InputFocus::setSampler(nullptr);
    }
    else if (m_battleMode)
    {
        m_battleMode->touchInput().cancel();
        if (InputFocus::sampler() == &m_battleMode->sampler())
        {
            InputFocus::releaseHeld();
            InputFocus::setSampler(nullptr);
        }
    }
    m_network.detach();
    // 隐藏旧页弹窗，避免从当前确认回调内同步销毁控件；切页提交时由管理器正常销毁。
    getScreenManager()->getUIManager()->setVisibleByOwner(this, false);
}

void GameScreen::onPrepareLoad()
{
    const int32_t roomId = m_local ? m_local->roomId : (m_net ? m_net->roomId : 0);
    if (roomId <= 0)
        return;
    m_loadingBack = getScreenManager()->getUIManager()->open<BattleLoadingBack>(leaveHandler());
    const auto* room = mugen::conf::Config::instance().find<mugen::conf::RoomConfig>(roomId);
    if (!room || room->mapKey.empty())
        return;
    std::string layer = room->mapKey;
    if (!layer.ends_with(".layer"))
        layer = "/mugen/map/" + layer + ".layer";
    auto& loader = getResourceLoader();
    loader.add<gameres::MapResource>(layer);

    const int32_t difficulty = room->monsterAiDifficulty;
    if (m_net)
    {
        // 联网战斗：按参战者实际装配预加载技能特效。
        for (const auto& player : m_net->players)
            gameres::addPlayerEffects(loader, player);
        // 决斗房间没有怪物；组队副本继续走下面的怪物预热。
        if (m_net->kind == NetBattleKind::Duel)
            return;
    }
    else
    {
        if (!m_local)
            return;

        if (m_local->roleId > 0)
        {
            if (const auto setup = makeExplicitOfflinePlayerSetup(m_local->roleId))
                gameres::addPlayerEffects(loader, *setup);
            else
                AXLOGE("GameScreen: cannot preload explicit role {}", m_local->roleId);
        }
        else if (const auto setup = resolveSessionPlayerSetup())
        {
            gameres::addPlayerEffects(loader, *setup);
        }
        else
        {
            AXLOGE("GameScreen: cannot preload session player loadout");
        }
        if (m_local->offlinePractice)
        {
            const int32_t opponentRoleId =
                m_local->opponentRoleId > 0
                    ? m_local->opponentRoleId
                    : (m_local->roleId > 0 ? m_local->roleId : resolveLocalPlayerRoleId().value_or(0));
            if (opponentRoleId > 0)
            {
                if (const auto setup = makeExplicitOfflinePlayerSetup(opponentRoleId))
                    gameres::addPlayerEffects(loader, *setup);
                else
                    AXLOGE("GameScreen: cannot preload offline opponent role {}", opponentRoleId);
            }
        }
    }
    for (const int32_t monsterId : room->monsterIds)
        if (monsterId > 0)
            gameres::addRoleEffects(loader, monsterId, difficulty);
}

void GameScreen::onEnter()
{
    if (!m_callbacks)
        return;
    Super::onEnter();
    if (initInput())
        m_battleMode = createBattleMode();
    if (!m_battleMode || !m_battleMode->init(*getContent()->displayObject()))
    {
        AXLOGE("GameScreen: battle mode init failed");
        m_battleMode = nullptr;
        removeKeyboardListener();
        closeLoadingBack();
        dismissChoice();
        if (m_net)
            presentRecoveryFailure();
        else
        {
            m_failure = Failure::Widget;
            presentFailure();
        }
        return;
    }
    if (!m_callbacks)
        return;
    m_battleInitialized = true;
    // 联网战斗由 game 服在创建时已让参战者离开城镇，这里不要再发 LeaveSceneReq。
    if (!m_net && !(m_local && m_local->offlineLaunch))
        leaveTownScene();
    // 只有本地 PvE 读取剧情事实；离线练习与联网决斗保持原流程。
    if (m_local && !m_local->offlinePractice)
        m_story = std::make_unique<StoryController>();
    InputFocus::setSampler(&m_battleMode->sampler());
    if (m_leaveAfterLoad || !m_choice.expired())
        m_battleMode->setControlsBlocked(true);
    m_keyBindings.load();
    if (m_net && m_net->rejoinIdentity)
        setLoadingMessage("正在恢复战斗进度…");
    else if (m_net)
        setLoadingMessage(m_net->kind == NetBattleKind::PartyDungeon ? "等待队员准备就绪…" : "等待双方准备就绪…");
    else
        setLoadingMessage("正在准备战斗场景…");
    AXLOGI("GameScreen: entered (localRoom={}, netBattle={})", m_local.has_value() ? m_local->roomId : 0,
           m_net.has_value() ? m_net->battleId : 0);
}

void GameScreen::onDeactivate()
{
    m_network.detach();
}

void GameScreen::onExit()
{
    m_callbacks.reset();
    m_battleInitialized = false;
    closeBattleRecovery();
    if (m_battleMode)
    {
        m_battleMode->touchInput().cancel();
        if (InputFocus::sampler() == &m_battleMode->sampler())
        {
            InputFocus::releaseHeld();
            InputFocus::setSampler(nullptr);
        }
    }
    // 强制退出不写已看集合；网络确认由控制器析构取消。
    if (m_story)
    {
        m_story->cancel();
        m_story.reset();
    }
    removeKeyboardListener();

    if (m_battleMode)
    {
        m_battleMode->onExit();
        m_battleMode = nullptr;
    }

    Super::onExit();
}

void GameScreen::onUpdate(float delta)
{
    if (!m_callbacks || getScreenManager()->isLeaving(*this) || m_navigation)
        return;
    if (m_navigation.status() != NavigationStatus::Empty)
    {
        recoverNavigation();
        return;
    }
    if (m_dialogDelay > 0)
        m_dialogDelay -= delta;
    if (auto choice = m_choice.lock(); choice && choice->getState() == UIState::None)
        m_choice.reset();
    if (m_resumeAfterChoice && m_choice.expired())
    {
        m_resumeAfterChoice = false;
        if (m_battleMode)
            m_battleMode->setControlsBlocked(false);
    }

    if (m_net && !m_battleMode)
    {
        presentRecoveryFailure();
        return;
    }
    if (m_leaveAfterLoad)
    {
        m_leaveAfterLoad = false;
        auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get());
        if (!net || !net->hasEnded())
        {
            returnToTown();
            return;
        }
    }
    if (m_battleMode)
        m_battleMode->onUpdate(delta);
    if (!m_callbacks)
        return;

    // 复活选择由面板暂存到下一次更新。转场冻结时连同旧面板一起丢弃，避免解冻后补交。
    const bool recoveryFrozen = m_battleMode && m_battleMode->gameplayControlsFrozen();
    if (recoveryFrozen && (m_choice.expired() || m_battleMode->lastPresentationAck() != PresentationAck::Presented))
        closeBattleRecovery();

    if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()))
    {
        if (net->hasEnded())
        {
            if (auto hud = m_hud.lock())
                hud->dismissPause();
            closeBattleRecovery();
            closeLoadingBack();
            dismissChoice();
            // 终局可能在恢复提示开合期间到达。只撤销这次询问，不代替玩家确认。
            if (auto dialog = m_recoveryFailureDialog.lock())
                dialog->dismiss();
            m_recoveryFailureDialog.reset();
        }
        else if (net->recoveryFailed())
        {
            if (auto hud = m_hud.lock())
                hud->dismissPause();
            dismissChoice();
            closeLoadingBack();
            presentRecoveryFailure();
            return;
        }
        else if (net->leaveUnknown())
        {
            // AppContext 在页面更新后检查网关状态，沿用已有的重连预算与身份恢复。
            if (!m_recoveringLeave)
            {
                m_recoveringLeave = true;
                net->setControlsBlocked(true);
                AppContext::get().netClient()->disconnect();
            }
            return;
        }
        else if (net->leavePending())
        {
            setLoadingMessage(net->kind() == NetBattleKind::PartyDungeon ? "正在等待返城…" : "正在等待战斗结束…");
            return;
        }
        if (net->ending().aborted())
            setLoadingMessage("战斗未能开始");
        else if (net->ending().stage() == BattleEndingFlow::Stage::Immediate)
            setLoadingMessage("战斗已结束");
        else if (net->ending().stage() == BattleEndingFlow::Stage::Failed)
            setLoadingMessage("战斗已结束，无法展示终局画面");
        else if (net->hasEnded())
            setLoadingMessage("正在准备终局画面…");
        else if (!net->hasPublishedPresentation() && net->lastPresentationAck() != PresentationAck::Failed)
        {
            if (net->isAwaitingSnapshot() || (!net->hasReceivedStart() && net->params().rejoinIdentity))
                setLoadingMessage("正在恢复战斗进度…");
            else if (!net->hasReceivedStart())
                setLoadingMessage(net->kind() == NetBattleKind::PartyDungeon ? "等待队员准备就绪…" : "等待双方准备就绪…");
            else
                setLoadingMessage("正在准备战斗场景…");
        }
    }

    if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()); net && net->hasEnded() &&
        m_failure != Failure::Return && !m_resultShown)
    {
        // 投降请求可能与 KO、超时交错。只有即时结束可以沿用已确认的离场意图。
        if (m_failure == Failure::AwaitingDuelEnd && net->ending().stage() == BattleEndingFlow::Stage::Immediate)
        {
            returnToTown();
            return;
        }
        m_failure = Failure::None;
        if (net->ending().stage() != BattleEndingFlow::Stage::Presented || m_hudFailed)
        {
            presentNetEnding(*net);
            return;
        }
    }
    if (m_failure == Failure::AwaitingDuelEnd)
        return;
    if (m_failure == Failure::AwaitingPartyReturn)
    {
        auto& net = static_cast<NetBattleMode&>(*m_battleMode);
        if (net.hasEnded())
            presentNetEnding(net);
        else if (net.partyLeaveRejected())
            presentFailure();
        return;
    }
    if (m_failure != Failure::None)
    {
        presentFailure();
        return;
    }
    if (m_hudFailed || !m_battleMode)
        return;
    if (m_failedDelivery && !currentFailure(*m_failedDelivery))
    {
        dismissChoice();
        m_battleMode->setControlsBlocked(false);
    }
    if (m_battleMode->hasPublishedPresentation() && m_battleMode->presentationReady() && !m_hudOpened)
    {
        closeLoadingBack();
        m_hud = getScreenManager()->getUIManager()->open<BattleHudPanel>(*m_battleMode);
        m_hudOpened = !m_hud.expired();
        if (!m_hudOpened)
        {
            m_hudFailed = true;
            dismissChoice();
            if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()); net && net->hasEnded())
            {
                presentNetEnding(*net);
                return;
            }
            m_failure = Failure::Widget;
            presentFailure();
            return;
        }
        m_hud.lock()->setLeaveHandler(leaveHandler());
        if (!isLoadingCovered())
            onLoadingRevealed();
    }
    if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()); net && net->hasEnded())
    {
        presentNetEnding(*net);
        return;
    }
    if (auto* local = dynamic_cast<LocalBattleMode*>(m_battleMode.get()); local && local->result() && !m_resultShown)
    {
        dismissChoice();
        openDungeonResult(*local, *local->result());
        return;
    }
    presentEntryFailure();
    if (!m_choice.expired() || m_entryFailureShown)
        return;

    if (auto* local = dynamic_cast<LocalBattleMode*>(m_battleMode.get()))
    {
        if (m_story)
        {
            if (local->hasLatchedResult() && !local->result())
            {
                // 终局已锁存、尚未 Presented：不得 cancel 排队 StoryResume。
            }
            else if (local->result() || local->returnToTownRequested())
                m_story->cancel();
            else
                m_story->update(*local);
        }
        if (local->returnToTownRequested())
        {
            if (m_story)
                m_story->cancel();
            closeBattleRecovery();
            returnToTown();
        }
        else if (!m_resultShown && m_hudOpened && !recoveryFrozen)
            updateBattleRecovery(*local);
    }
    if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()))
    {
        // 组队副本的复活等待面板与结算互斥：战斗结束/结算出现即收起复活面板。
        if (m_resultShown)
            closeBattleRecovery();
        else if (m_hudOpened && !recoveryFrozen && net->kind() == NetBattleKind::PartyDungeon)
            updateNetRecovery(*net);
    }
}

void GameScreen::returnToTown()
{
    if (!m_callbacks || getScreenManager()->isLeaving(*this) || m_navigation)
        return;
    if (isLoading())
    {
        m_leaveAfterLoad = true;
        closeLoadingBack();
        setLoadingMessage("正在准备离场…");
        return;
    }
    closeLoadingBack();
    if (m_battleMode)
        m_battleMode->setControlsBlocked(true);
    auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get());
    if (net && (!net->currentParticipation() || (!net->hasEnded() && net->recoveryFailed())))
        return;
    if (net && (net->kind() == NetBattleKind::PartyDungeon || !net->hasEnded()))
    {
        // 确认时重验终局。组队返城始终由 PartyClient 投递，决斗投降等本人结束推送。
        m_failure = net->kind() == NetBattleKind::PartyDungeon ? Failure::AwaitingPartyReturn : Failure::AwaitingDuelEnd;
        net->touchInput().cancel();
        InputFocus::releaseHeld();
        if (!net->hasEnded())
            net->requestLeave();
        return;
    }
    if (m_local && m_local->offlineLaunch)
    {
        m_navigation = getScreenManager()->switchFrom<OfflineEntry>(*this, *m_local);
        return;
    }
    m_navigation = getScreenManager()->switchFrom<TownScreen>(*this,
        townBootFromReturn(m_local ? m_local->returnSource : std::nullopt));
}

void GameScreen::recoverNavigation()
{
    // Pending/Committed 不再更新旧页。其余非空终态均保留了原页。
    m_navigation = {};
    if (auto panel = m_resultPanel.lock())
        panel->close();
    m_resultPanel.reset();
    if (m_retryResult)
    {
        // 结算按钮是一次性的，重新挂接才能再次选择。挂接失败不能遗留暂停。
        m_resultShown = false;
        auto& local = static_cast<LocalBattleMode&>(*m_battleMode);
        openDungeonResult(local, *m_retryResult);
        if (!m_resultShown)
            local.setPaused(false);
        m_retryResult.reset();
        return;
    }
    // 自动返城事实会持续为真，必须等用户确认才能再次提交。
    m_failure = Failure::Return;
}

bool GameScreen::dialogAvailable() const
{
    return m_dialogDelay <= 0 && !dynamic_cast<MessageDialog*>(getScreenManager()->getUIManager()->getTopRenderedWidget());
}

void GameScreen::closeLoadingBack()
{
    if (auto back = m_loadingBack.lock())
        back->close();
    m_loadingBack.reset();
}

std::function<void()> GameScreen::leaveHandler()
{
    return [this, life = std::weak_ptr(m_callbacks)] {
        if (!life.expired())
            onBack();
    };
}

const char* GameScreen::leaveQuestion() const
{
    if (m_net)
        return m_net->kind == NetBattleKind::PartyDungeon ? "退出队伍并返回城镇？本次副本将无法重返。"
                                                          : "投降将判负，确认投降并返回城镇？";
    return m_local && m_local->offlineLaunch ? "结束本次离线战斗，返回启动入口？"
                                            : "结束本次战斗并返回城镇？当前进度将丢失。";
}

void GameScreen::onBack()
{
    if (!m_callbacks || m_resultShown || m_failure != Failure::None || m_leaveAfterLoad || m_navigation ||
        !m_choice.expired() || getScreenManager()->isLeaving(*this) || !dialogAvailable())
        return;
    if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()); net &&
        (net->hasEnded() || net->recoveryFailed() || net->leavePending() || net->leaveUnknown() || !net->currentParticipation()))
        return;
    const std::weak_ptr life = m_callbacks;
    m_choice = showLeaveChoice(leaveQuestion(), m_net && m_net->kind == NetBattleKind::Duel, [this, life] {
        if (life.expired() || getScreenManager()->isLeaving(*this))
            return;
        if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()); net && net->hasEnded())
            return;
        if (m_failedDelivery && !currentFailure(*m_failedDelivery))
            return;
        returnToTown();
    }, [this, life] {
        if (life.expired())
            return;
        m_offerLeave = false;
        m_resumeAfterChoice = !m_failedDelivery && !m_hudFailed;
    });
    if (!m_choice.expired() && m_battleMode)
        m_battleMode->setControlsBlocked(true);
}

void GameScreen::dismissChoice()
{
    if (auto dialog = m_choice.lock())
        dialog->dismiss();
    m_choice.reset();
    m_failedDelivery.reset();
    m_entryFailureShown = false;
    m_offerLeave = false;
    m_resumeAfterChoice = false;
}

bool GameScreen::currentFailure(const BattleDelivery& delivery) const
{
    const auto current = m_battleMode->delivery();
    return m_battleMode->lastPresentationAck() == PresentationAck::Failed && current.scene == delivery.scene &&
           current.branch == delivery.branch && current.candidate == delivery.candidate;
}

void GameScreen::presentRecoveryFailure()
{
    if (!m_callbacks)
        return;
    const bool recovering = m_battleMode || m_net->rejoinIdentity;
    setLoadingMessage(recovering ? "战斗恢复失败" : "战斗初始化失败");
    if (auto current = m_recoveryFailureDialog.lock(); current && current->getState() != UIState::None)
        return;
    if (!dialogAvailable())
        return;

    // 保留加载遮盖，确认框在独立的上层。重新登录后由选角响应决定去向。
    const char* message = recovering ? "战斗恢复失败，请重新登录。" : "战斗初始化失败，请重新登录。";
    auto dialog = MessageDialog::show(message, recoveryConfirmation()).lock();
    if (!dialog)
    {
        m_dialogDelay = 1.0f;
        return;
    }
    m_recoveryFailureDialog = dialog;
    dialog->getRoot()->setOpaque(true);
    dialog->getChild<GButton>("confirmButtonCenter")->setTitle("返回登录");
}

std::function<void()> GameScreen::recoveryConfirmation()
{
    return [this, life = std::weak_ptr(m_callbacks)] {
        if (life.expired() || getScreenManager()->isLeaving(*this))
            return;
        // 推送可能先于下一次页面更新，已取出的确认回调也要重验终局。
        if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get());
            net && (net->hasEnded() || !net->recoveryFailed() || !net->currentParticipation()))
            return;
        AppContext::get().returnToLogin();
    };
}

void GameScreen::presentFailure()
{
    if (m_failure == Failure::AwaitingConfirmation || !dialogAvailable())
        return;
    if (m_battleMode)
        m_battleMode->setControlsBlocked(true);
    const std::weak_ptr life = m_callbacks;
    if (m_failure == Failure::Return)
    {
        if (MessageDialog::show("返回失败，请重试。", [this, life] {
                if (!life.expired())
                    returnToTown();
            }).expired())
            m_dialogDelay = 1.0f;
        return;
    }
    const bool rejected = m_failure == Failure::AwaitingPartyReturn;
    const std::string message = rejected ? "退出队伍被拒绝。确认后重新申请退出队伍并返回城镇。"
                                         : std::string("战斗界面加载失败。") + leaveQuestion();
    m_choice = showLeaveChoice(message, m_net && m_net->kind == NetBattleKind::Duel, [this, life] {
        if (life.expired() || getScreenManager()->isLeaving(*this))
            return;
        if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()); net && net->hasEnded() &&
            net->ending().stage() != BattleEndingFlow::Stage::Immediate)
            return;
        returnToTown();
    }, [this, life, rejected] {
        if (life.expired() || getScreenManager()->isLeaving(*this))
            return;
        m_failure = Failure::None;
        // 无法创建 HUD 时仍保留可点击的离场入口，不能在下一帧自动重开询问。
        if (!m_hudOpened && m_loadingBack.expired())
        {
            setLoadingMessage("战斗界面加载失败，请点击返回离场。");
            m_loadingBack = getScreenManager()->getUIManager()->open<BattleLoadingBack>(leaveHandler());
        }
        m_resumeAfterChoice = rejected && !m_hudFailed && !m_failedDelivery;
    });
    if (m_choice.expired())
        m_dialogDelay = 1.0f;
    else
        m_failure = Failure::AwaitingConfirmation;
}

void GameScreen::presentNetEnding(NetBattleMode& net)
{
    const auto& ending = net.ending();
    if (m_resultShown || !net.currentParticipation() || ending.dialog().empty())
        return;
    if (ending.stage() == BattleEndingFlow::Stage::Presented && !m_hudFailed)
    {
        // 留出一次未遮盖的渲染，让 HUD 和终局姿态先于结果对话框出现。
        if (!m_hudOpened || isLoadingCovered() || !net.presentationReady())
            return;
        if (!m_finalPoseVisible)
        {
            m_finalPoseVisible = true;
            return;
        }
    }
    if (!dialogAvailable())
        return;
    std::string message(ending.dialog());
    if (ending.stage() == BattleEndingFlow::Stage::Presented && m_hudFailed)
        message = "战斗界面加载失败，无法展示终局画面。" + message;
    if (net.kind() == NetBattleKind::PartyDungeon)
    {
        // 个人离场提示只负责确认，PartyClient 独立投递 1424。
        m_resultShown = !MessageDialog::show(message + "\n请等待返城。").expired();
    }
    else
        m_resultShown = !MessageDialog::show(message, [this, life = std::weak_ptr(m_callbacks)]() {
            if (!life.expired())
                returnToTown();
        }).expired();
    if (!m_resultShown)
        m_dialogDelay = 1.0f;
}

bool GameScreen::isReadyToReveal() const
{
    return m_battleInitialized && m_hudOpened && m_battleMode && m_battleMode->hasPublishedPresentation() &&
           m_battleMode->presentationReady();
}

void GameScreen::presentEntryFailure()
{
    if (!m_battleMode || m_battleMode->lastPresentationAck() != PresentationAck::Failed)
        return;
    if (!m_battleMode->hasPublishedPresentation())
        setLoadingMessage("场景准备失败");
    if (!m_choice.expired() || !dialogAvailable())
        return;
    if (m_offerLeave)
    {
        onBack();
        return;
    }
    const auto delivery = m_battleMode->delivery();
    if (m_entryFailureShown && !delivery.retryable)
        return;
    m_failedDelivery = delivery;
    m_battleMode->setControlsBlocked(true);
    const std::weak_ptr life = m_callbacks;
    const auto valid = [this, life, delivery] {
        if (life.expired() || getScreenManager()->isLeaving(*this) || !currentFailure(delivery))
            return false;
        auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get());
        return !net || (net->currentParticipation() && !net->hasEnded() && !net->recoveryFailed());
    };
    std::string message = delivery.mapFailure ? "地图资源加载失败。" : "战斗场景准备失败。";
    if (delivery.retryable)
    {
        m_choice = MessageDialog::show(message + "可以尝试重建一次场景。", [this, valid, delivery] {
            if (!valid())
                return;
            // 重建本身也可能同步失败，下一轮要能展示最终离场选择。
            m_entryFailureShown = false;
            if (m_battleMode->retryPresentation(delivery.candidate))
            {
                m_failedDelivery.reset();
                setLoadingMessage("正在重新准备战斗场景…");
                m_resumeAfterChoice = true;
            }
        }, [this, valid] {
            if (valid())
                m_offerLeave = true;
        }, MessageDialog::BackPolicy::Cancel);
        if (auto dialog = m_choice.lock())
        {
            dialog->getChild<GButton>("confirmButton")->setTitle("重建场景");
            dialog->getChild<GButton>("cancelButton")->setTitle("离场");
        }
    }
    else
        m_choice = showLeaveChoice(message + leaveQuestion(), m_net && m_net->kind == NetBattleKind::Duel, [this, valid] {
            if (valid())
                returnToTown();
        }, [this, valid] {
            if (valid() && !m_hudOpened && m_loadingBack.expired())
                m_loadingBack = getScreenManager()->getUIManager()->open<BattleLoadingBack>(leaveHandler());
        });
    m_entryFailureShown = !m_choice.expired();
    if (!m_entryFailureShown)
        m_dialogDelay = 1.0f;
}

void GameScreen::onLoadingRevealed()
{
    if (!m_callbacks)
        return;
    // 联网模式在揭盖时统一清除键盘、触屏和旧采样边沿。
    if (!m_net)
        InputFocus::releaseHeld();
    if (auto hud = m_hud.lock())
        hud->markRevealed();
    if (m_battleMode)
        m_battleMode->onLoadingRevealed();
}

void GameScreen::onKeyPressed(ax::EventKeyboard::KeyCode code, ax::Event* /*event*/)
{
    if (!m_callbacks || isLoadingCovered() || (m_battleMode && m_battleMode->gameplayControlsFrozen()) ||
        getScreenManager()->isLeaving(*this))
        return;

    if (code == ax::EventKeyboard::KeyCode::KEY_F8)
    {
        if (auto* local = dynamic_cast<LocalBattleMode*>(m_battleMode.get()))
            local->toggleCollisionDebug();
        return;
    }
    setInputFromKey(code, true);
}

void GameScreen::onKeyReleased(ax::EventKeyboard::KeyCode code, ax::Event* /*event*/)
{
    if (!m_callbacks || isLoadingCovered() || getScreenManager()->isLeaving(*this))
        return;
    setInputFromKey(code, false);
}

void GameScreen::setInputFromKey(ax::EventKeyboard::KeyCode code, bool pressed)
{
    if (!m_battleMode)
        return;
    if (pressed && !m_recoveryPanel.expired())
        return;

    const auto bound = m_keyBindings.find(code);
    if (!bound)
        return;
    const auto physicalId = static_cast<uint32_t>(code);
    if (bound->isDirection)
        m_battleMode->setDirectionKey(bound->direction, pressed, mugen::sim::InputSource::Keyboard, physicalId);
    else
        m_battleMode->setKey(bound->key, pressed, mugen::sim::InputSource::Keyboard, physicalId);
}

bool GameScreen::initInput()
{
    auto* currentScene = ax::Director::getInstance()->getRunningScene();
    if (!currentScene)
    {
        AXLOGE("GameScreen: running scene is null");
        return false;
    }

    m_keyboardListener = ax::EventListenerKeyboard::create();
    const std::weak_ptr life = m_callbacks;
    m_keyboardListener->onKeyPressed = [this, life](ax::EventKeyboard::KeyCode code, ax::Event* event) {
        if (!life.expired())
            onKeyPressed(code, event);
    };
    m_keyboardListener->onKeyReleased = [this, life](ax::EventKeyboard::KeyCode code, ax::Event* event) {
        if (!life.expired())
            onKeyReleased(code, event);
    };
    ax::Director::getInstance()->getEventDispatcher()->addEventListenerWithSceneGraphPriority(m_keyboardListener,
                                                                                              currentScene);
    return true;
}

void GameScreen::removeKeyboardListener()
{
    if (!m_keyboardListener)
        return;
    ax::Director::getInstance()->getEventDispatcher()->removeEventListener(m_keyboardListener);
    m_keyboardListener = nullptr;
}

std::unique_ptr<IBattleMode> GameScreen::createBattleMode()
{
    if (m_local)
        return std::make_unique<LocalBattleMode>(*m_local);
    if (m_net)
        return std::make_unique<NetBattleMode>(*m_net, m_network);
    return std::make_unique<LocalBattleMode>();
}

void GameScreen::openDungeonResult(LocalBattleMode& local, const DungeonBattleResult& result)
{
    closeBattleRecovery();
    if (m_story)
        m_story->cancel();
    const std::weak_ptr life = m_callbacks;
    m_resultPanel = getScreenManager()->getUIManager()->open<BattleResultPanel>(result, [life, &local]() {
        if (life.expired())
            return;
        local.setPaused(false);
        local.requestReturnToTown();
    }, [this, life, result]() {
        if (life.expired())
            return;
        m_retryResult = result;
        m_navigation = m_local ? getScreenManager()->switchFrom<GameScreen>(*this, *m_local)
                               : getScreenManager()->switchFrom<GameScreen>(*this);
    });
    if (m_resultPanel.expired())
    {
        m_hudFailed = true;
        m_failure = Failure::Widget;
        presentFailure();
        return;
    }
    m_resultShown = true;
    local.setPaused(true);
}

void GameScreen::updateBattleRecovery(LocalBattleMode& local)
{
    const auto room = mugen::sim::view::readBattleRoom(local.hudWorld(), local.hudLocalPlayer());
    if (!room.reviving || room.failure || room.victory || room.returnToTown)
    {
        closeBattleRecovery();
        return;
    }

    auto panel = m_recoveryPanel.lock();
    if (!panel)
    {
        local.touchInput().cancel();
        InputFocus::releaseHeld();
        m_recoveryPanel = getScreenManager()->getUIManager()->open<BattleRecoveryPanel>(room.usedRevives, room.maxRevives);
        if (auto opened = m_recoveryPanel.lock())
            opened->setLeaveHandler(leaveHandler());
        return;
    }

    panel->setRevives(room.usedRevives, room.maxRevives);
    if (const auto action = panel->takeAction())
    {
        switch (*action)
        {
        case BattleRecoveryPanel::Action::Revive:
            local.requestRevive();
            break;
        case BattleRecoveryPanel::Action::ReturnToTown:
            onBack();
            break;
        }
    }
}

void GameScreen::closeBattleRecovery()
{
    if (auto panel = m_recoveryPanel.lock())
        panel->close();
    m_recoveryPanel.reset();
}

// 组队副本全员复活等待：房间事实（含共享的已用/上限复活次数）来自权威帧投影，
// 成员只是提交意愿；复活生效与否由服务端 ReviveCommand 改写房间事实后自然收起面板。
void GameScreen::updateNetRecovery(NetBattleMode& net)
{
    const auto room = mugen::sim::view::readBattleRoom(net.hudWorld(), net.hudLocalPlayer());
    if (!room.reviving || room.failure || room.victory || room.returnToTown)
    {
        closeBattleRecovery();
        return;
    }

    auto panel = m_recoveryPanel.lock();
    if (!panel)
    {
        net.touchInput().cancel();
        InputFocus::releaseHeld();
        m_recoveryPanel = getScreenManager()->getUIManager()->open<BattleRecoveryPanel>(room.usedRevives, room.maxRevives);
        if (auto opened = m_recoveryPanel.lock())
            opened->setLeaveHandler(leaveHandler());
        return;
    }

    panel->setRevives(room.usedRevives, room.maxRevives);
    if (const auto action = panel->takeAction())
    {
        switch (*action)
        {
        case BattleRecoveryPanel::Action::Revive:
            // 提交后等待权威变化；服务端对重复提交已合并，面板状态由房间事实驱动。
            net.requestRevive();
            break;
        case BattleRecoveryPanel::Action::ReturnToTown:
            onBack();
            break;
        }
    }
}

void GameScreen::leaveTownScene()
{
    PB::Game::LeaveSceneReq req;
    m_network.call(req, [](const PB::Game::LeaveSceneResp* resp, std::string_view err) {
        if (!resp)
        {
            AXLOGW("GameScreen: leave town scene request failed: {}", err);
            return;
        }
        if (resp->code() != 0)
            AXLOGW("GameScreen: leave town scene failed: {}", resp->message());
    });
}

void GameScreen::onImGUIRender()
{
    if (!m_callbacks)
        return;
    if (auto* localBattle = dynamic_cast<LocalBattleMode*>(m_battleMode.get()))
        localBattle->renderDebugPanel(leaveHandler());
    if (auto* netBattle = dynamic_cast<NetBattleMode*>(m_battleMode.get()); netBattle && !netBattle->recoveryFailed())
        netBattle->renderDebugPanel(leaveHandler());
    if (!m_local || m_local->roomId <= 0)
        return;

    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(220.0f, 90.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("副本");
    ImGui::Text("房间 ID: %d", m_local->roomId);
    if (ImGui::Button(m_local->offlineLaunch ? "返回启动入口" : "返回城镇", ImVec2(-1, 0)))
        onBack();
    ImGui::End();
}

}  // namespace gameui
