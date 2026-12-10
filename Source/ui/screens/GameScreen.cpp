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
#include "ui/party/PartyClient.h"
#include "ui/widgets/common/MessageDialog.h"

#include <net/client_game.pb.h>

#include "imgui.h"

namespace gameui
{

namespace
{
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

void GameScreen::onPrepareLoad()
{
    const int32_t roomId = m_local ? m_local->roomId : (m_net ? m_net->roomId : 0);
    if (roomId <= 0)
        return;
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
    Super::onEnter();
    if (!initInput())
    {
        MessageDialog::showGlobal("初始化失败", []() { ax::Director::getInstance()->end(); });
        return;
    }
    m_battleMode = createBattleMode();
    if (!m_battleMode || !m_battleMode->init(*getContent()->displayObject()))
    {
        AXLOGE("GameScreen: battle mode init failed");
        m_battleMode = nullptr;
        MessageDialog::showGlobal("初始化失败", []() { ax::Director::getInstance()->end(); });
        return;
    }
    m_battleInitialized = true;
    // 联网战斗由 game 服在创建时已让参战者离开城镇，这里不要再发 LeaveSceneReq。
    if (!m_net)
        leaveTownScene();
    // 只有本地 PvE 读取剧情事实；离线练习与联网决斗保持原流程。
    if (m_local && !m_local->offlinePractice)
        m_story = std::make_unique<StoryController>();
    InputFocus::setSampler(&m_battleMode->sampler());
    m_keyBindings.load();
    if (m_net)
        setLoadingMessage(m_net->kind == NetBattleKind::PartyDungeon ? "等待队员准备就绪…" : "等待双方准备就绪…");
    else
        setLoadingMessage("正在准备战斗场景…");
    AXLOGI("GameScreen: entered (localRoom={}, netBattle={})", m_local.has_value() ? m_local->roomId : 0,
           m_net.has_value() ? m_net->battleId : 0);
}

void GameScreen::onExit()
{
    m_battleInitialized = false;
    closeBattleRecovery();
    // 强制退出不写已看集合；网络确认由控制器析构取消。
    if (m_story)
    {
        m_story->cancel();
        m_story.reset();
    }
    InputFocus::setSampler(nullptr);
    if (m_keyboardListener)
    {
        ax::Director::getInstance()->getEventDispatcher()->removeEventListener(m_keyboardListener);
        m_keyboardListener = nullptr;
    }

    if (m_battleMode)
    {
        m_battleMode->onExit();
        m_battleMode = nullptr;
    }

    Super::onExit();
}

void GameScreen::onUpdate(float delta)
{
    if (m_netTownReturnQueued)
        return;

    if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()); net && net->kind() == NetBattleKind::PartyDungeon)
    {
        // 战斗服离线时可能只有权威返城载荷；不能等待结束推送或结果确认才消费。
        if (auto boot = AppContext::get().partyClient()->takeDungeonReturnBoot(net->params().battleId))
        {
            m_netTownReturnQueued = true;
            closeBattleRecovery();
            net->touchInput().cancel();
            InputFocus::releaseHeld();
            // serverReturn 随载荷传入，TownScreen 直接应用已代办的入场而不重发 EnterSceneReq。
            getScreenManager()->switchScreen<TownScreen>(std::move(*boot));
            return;
        }
    }

    if (m_battleMode)
        m_battleMode->onUpdate(delta);

    if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()))
    {
        if (!net->hasReceivedStart())
            setLoadingMessage(net->kind() == NetBattleKind::PartyDungeon ? "等待队员准备就绪…" : "等待双方准备就绪…");
        else if (net->isAwaitingSnapshot())
            setLoadingMessage("正在恢复战斗进度…");
        else
            setLoadingMessage("正在准备战斗场景…");
    }

    if (m_battleMode && m_battleMode->presentationReady() && !m_hudOpened)
    {
        m_hudOpened = true;
        getScreenManager()->getUIManager()->open<BattleHudPanel>(*m_battleMode);
    }

    if (auto* local = dynamic_cast<LocalBattleMode*>(m_battleMode.get()))
    {
        if (m_story)
        {
            if (local->result() || local->returnToTownRequested())
                m_story->cancel();
            else
                m_story->update(*local);
        }
        if (!m_resultShown && local->result())
            openDungeonResult(*local);
        if (local->returnToTownRequested())
        {
            if (m_story)
                m_story->cancel();
            closeBattleRecovery();
            // 返城来源随本地参数携带：有来源回到入口附近站位，无来源保持默认返城。
            getScreenManager()->switchScreen<TownScreen>(
                townBootFromReturn(m_local ? m_local->returnSource : std::nullopt));
        }
        else if (!m_resultShown && m_hudOpened)
            updateBattleRecovery(*local);
    }
    if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()))
    {
        // 组队副本的复活等待面板与结算互斥：战斗结束/结算出现即收起复活面板。
        if (m_resultShown || net->hasEnded())
            closeBattleRecovery();
        else if (m_hudOpened && net->kind() == NetBattleKind::PartyDungeon)
            updateNetRecovery(*net);
        // 组队副本只从上方的权威返城入口切城；决斗仍在确认结果后默认返城。
        if (net->kind() == NetBattleKind::Duel && net->returnToTownRequested())
            getScreenManager()->switchScreen<TownScreen>();
    }
}

bool GameScreen::isReadyToReveal() const
{
    return m_battleInitialized && m_hudOpened && m_battleMode->presentationReady();
}

void GameScreen::onLoadingRevealed()
{
    InputFocus::releaseHeld();
    if (m_battleMode)
        m_battleMode->onLoadingRevealed();
}

void GameScreen::onKeyPressed(ax::EventKeyboard::KeyCode code, ax::Event* /*event*/)
{
    if (isLoadingCovered() || getScreenManager()->getCurrentScreen() != this)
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
    if (isLoadingCovered() || getScreenManager()->getCurrentScreen() != this)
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

    m_keyboardListener                = ax::EventListenerKeyboard::create();
    m_keyboardListener->onKeyPressed  = AX_CALLBACK_2(GameScreen::onKeyPressed, this);
    m_keyboardListener->onKeyReleased = AX_CALLBACK_2(GameScreen::onKeyReleased, this);
    ax::Director::getInstance()->getEventDispatcher()->addEventListenerWithSceneGraphPriority(m_keyboardListener,
                                                                                              currentScene);
    return true;
}

std::unique_ptr<IBattleMode> GameScreen::createBattleMode()
{
    if (m_local)
        return std::make_unique<LocalBattleMode>(*m_local);
    if (m_net)
        return std::make_unique<NetBattleMode>(*m_net, *this);
    return std::make_unique<LocalBattleMode>();
}

void GameScreen::openDungeonResult(LocalBattleMode& local)
{
    closeBattleRecovery();
    if (m_story)
        m_story->cancel();
    m_resultShown = true;
    local.setPaused(true);
    getScreenManager()->getUIManager()->open<BattleResultPanel>(*local.result(), [&local]() {
        local.setPaused(false);
        local.requestReturnToTown();
    }, [this]() {
        if (m_local)
            getScreenManager()->switchScreen<GameScreen>(*m_local);
    });
}

void GameScreen::updateBattleRecovery(LocalBattleMode& local)
{
    const auto room = mugen::sim::view::readBattleRoom(local.world(), local.localPlayer());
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
            local.requestReturnToTown();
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
    const auto room = mugen::sim::view::readBattleRoom(net.world(), net.localPlayer());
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
            // 只发出离场请求；返城一律等待 1424 携带的权威场景，不本地切城。
            net.requestLeave();
            break;
        }
    }
}

void GameScreen::leaveTownScene()
{
    PB::Game::LeaveSceneReq req;
    this->call(req, [](const PB::Game::LeaveSceneResp* resp, std::string_view err) {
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
    if (auto* localBattle = dynamic_cast<LocalBattleMode*>(m_battleMode.get()))
        localBattle->renderDebugPanel();
    if (auto* netBattle = dynamic_cast<NetBattleMode*>(m_battleMode.get()))
        netBattle->renderDebugPanel();
    if (!m_local || m_local->roomId <= 0)
        return;

    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(220.0f, 90.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("副本");
    ImGui::Text("房间 ID: %d", m_local->roomId);
    if (ImGui::Button("返回城镇", ImVec2(-1, 0)))
        if (auto* local = dynamic_cast<LocalBattleMode*>(m_battleMode.get()))
            local->requestReturnToTown();
    ImGui::End();
}

}  // namespace gameui
