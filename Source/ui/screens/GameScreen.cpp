#include "GameScreen.h"

#include "TownScreen.h"
#include "mugen/conf/ReflectedConfig.h"
#include "resource/builtin/MapResource.h"
#include "resource/builtin/RoleEffectHelper.h"
#include "ui/battle/BattleHudPanel.h"
#include "ui/battle/BattleResultPanel.h"
#include "ui/battle/LocalBattleMode.h"
#include "ui/battle/NetBattleMode.h"
#include "mugen/sim/input/ControlManagerCore.h"
#include "ui/battle/LocalRoleUtils.h"
#include "ui/core/ScreenManager.h"
#include "ui/widgets/common/MessageDialog.h"

#include <net/client_game.pb.h>

#include "imgui.h"

namespace gameui
{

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
        // 联网决斗：双方职业 id 由 game 服随开始/重连消息下发，预加载全部参战者的技能特效。
        for (const int32_t roleId : m_net->roleIds)
            gameres::addRoleEffects(loader, roleId, difficulty);
        return;
    }
    if (!m_local)
        return;

    if (m_local->roleId > 0)
        gameres::addRoleEffects(loader, m_local->roleId, difficulty);
    else if (const auto playerRole = resolveLocalPlayerRoleId())
        gameres::addRoleEffects(loader, *playerRole, difficulty);
    else
        AXLOGE("GameScreen: cannot preload local player role");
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
    if (!m_battleMode || !m_battleMode->init())
    {
        AXLOGE("GameScreen: battle mode init failed");
        m_battleMode = nullptr;
        MessageDialog::showGlobal("初始化失败", []() { ax::Director::getInstance()->end(); });
        return;
    }
    // 联网战斗由 game 服在创建时已让双方离开城镇，这里不要再发 LeaveSceneReq。
    if (!m_net)
        leaveTownScene();
    if (auto* local = dynamic_cast<LocalBattleMode*>(m_battleMode.get()))
        getScreenManager()->getUIManager()->open<BattleHudPanel>(*local);
    m_slotMap.clear();
    using Key = ax::EventKeyboard::KeyCode;
    using ControlKey = mugen::sim::ControlKey;
    m_slotMap[Key::KEY_LEFT_ARROW]  = static_cast<uint32_t>(ControlKey::Left);
    m_slotMap[Key::KEY_RIGHT_ARROW] = static_cast<uint32_t>(ControlKey::Right);
    m_slotMap[Key::KEY_UP_ARROW]    = static_cast<uint32_t>(ControlKey::Up);
    m_slotMap[Key::KEY_DOWN_ARROW]  = static_cast<uint32_t>(ControlKey::Down);
    m_slotMap[Key::KEY_X]           = static_cast<uint32_t>(ControlKey::AttackA);
    m_slotMap[Key::KEY_Z]           = static_cast<uint32_t>(ControlKey::AttackB);
    m_slotMap[Key::KEY_C]           = static_cast<uint32_t>(ControlKey::AttackC);
    m_slotMap[Key::KEY_A]           = static_cast<uint32_t>(ControlKey::AttackD);
    m_slotMap[Key::KEY_S]           = static_cast<uint32_t>(ControlKey::AttackE);
    m_slotMap[Key::KEY_D]           = static_cast<uint32_t>(ControlKey::AttackF);
    m_slotMap[Key::KEY_F]           = static_cast<uint32_t>(ControlKey::AttackG);
    m_slotMap[Key::KEY_G]           = static_cast<uint32_t>(ControlKey::AttackH);
    m_slotMap[Key::KEY_H]           = static_cast<uint32_t>(ControlKey::AttackI);
    m_slotMap[Key::KEY_Q]           = static_cast<uint32_t>(ControlKey::AttackJ);
    m_slotMap[Key::KEY_W]           = static_cast<uint32_t>(ControlKey::AttackK);
    m_slotMap[Key::KEY_E]           = static_cast<uint32_t>(ControlKey::AttackL);
    m_slotMap[Key::KEY_R]           = static_cast<uint32_t>(ControlKey::AttackM);
    m_slotMap[Key::KEY_T]           = static_cast<uint32_t>(ControlKey::AttackN);
    m_slotMap[Key::KEY_Y]           = static_cast<uint32_t>(ControlKey::AttackO);
    m_slotMap[Key::KEY_U]           = static_cast<uint32_t>(ControlKey::AttackQ);
    m_slotMap[Key::KEY_P]           = static_cast<uint32_t>(ControlKey::AttackQ);
    AXLOGI("GameScreen: entered (localRoom={}, netBattle={})", m_local.has_value() ? m_local->roomId : 0,
           m_net.has_value() ? m_net->battleId : 0);
}

void GameScreen::onExit()
{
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
    if (m_battleMode)
        m_battleMode->onUpdate(delta);
    if (auto* local = dynamic_cast<LocalBattleMode*>(m_battleMode.get()))
    {
        if (!m_resultShown && local->result())
            openDungeonResult(*local);
        if (local->returnToTownRequested())
            getScreenManager()->switchScreen<TownScreen>();
    }
    if (auto* net = dynamic_cast<NetBattleMode*>(m_battleMode.get()))
    {
        // 世界引导完成后才打开 HUD（HUD 需要读取已初始化的世界）。
        if (net->isStarted() && !m_hudOpened)
        {
            m_hudOpened = true;
            getScreenManager()->getUIManager()->open<BattleHudPanel>(*net);
        }
        if (net->returnToTownRequested())
            getScreenManager()->switchScreen<TownScreen>();
    }
}

void GameScreen::onKeyPressed(ax::EventKeyboard::KeyCode code, ax::Event* /*event*/)
{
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
    setInputFromKey(code, false);
}

void GameScreen::setInputFromKey(ax::EventKeyboard::KeyCode code, bool pressed)
{
    if (!m_battleMode)
        return;

    auto it = m_slotMap.find(code);
    if (it == m_slotMap.end())
        return;

    m_battleMode->setInput(it->second, pressed);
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
