#pragma once

#include "ui/core/Screen.h"
#include "net/NetAgent.h"
#include "ui/core/Navigation.h"
#include "ui/party/PartyState.h"
#include "ui/battle/LocalPresentationBatch.h"
#include "ui/widgets/common/VirtualJoystick.h"
#include "mugen/sim/World.h"
#include "mugen/sim/input/InputSampler.h"
#include "ui/input/KeyBindings.h"
#include "mugen/sim/input/FrameInput.h"
#include "mugen/sim/view/WorldView.h"
#include "mugen/core/math/FixedVec3.h"
#include "ui/town/TownPortalTrigger.h"
#include "ui/dungeon/DungeonEntry.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <net/game_types.pb.h>

namespace PB::Types
{
class TownMovement;
}

namespace PB::Town { class TownPositionCorrectionPush; }
namespace PB::Game
{
class EnterSceneReq;
class EnterSceneResp;
}

namespace gameui
{

class TownSync;
class TownNpcInteraction;

// 服务器代发的返城入场（组队副本 1424）：服务端已接受入场编号并下发权威场景与玩家，
// 客户端不再发送 EnterSceneReq。
struct TownServerReturn
{
    // 服务端接受的本玩家返城入场编号。
    std::uint64_t enterId = 0;
    // 权威场景公开信息（只支持普通地图）。
    PB::Types::SceneInfo scene;
    // 场景内全部玩家快照（含自己）。
    std::vector<PB::Types::TownPlayerInfo> players;
};

// 进入/切换城镇参数（城际传送门传入）
struct TownBootParams
{
    int32_t townId = 41;
    // <0 表示使用 TownConfig.actorPos
    int32_t spawnX = -1;
    int32_t spawnZ = -1;
    int32_t facing = 1;
    // 组队副本返城：有值时跳过 EnterSceneReq，直接按服务端已入场的状态开城。
    std::optional<TownServerReturn> serverReturn;
};

class TownScreen : public Screen
{
public:
    typedef Screen Super;

public:
    TownScreen();
    explicit TownScreen(TownBootParams boot);
    ~TownScreen() override;

    std::vector<std::string> getPackages() const override
    {
        // Res_GeneralIcons: MainMenu head icon (ui://37kbt1d9...)
        return {"UI/Common_Base", "UI/Res_GeneralIcons", "UI/Screen_Town"};
    }

    GComponent* onCreateContent() override
    {
        return UIPackage::createObject("Screen_Town", "TownScreen")->as<GComponent>();
    }

    virtual void onEnter() override;
    virtual void onExit() override;
    virtual void onUpdate(float delta) override;
    virtual void onImGUIRender() override;
    void onBack() override;
    bool isReadyToReveal() const override;
    // 未建立 TownSync 时暂不判断；已有同步状态只接纳严格更新的权威入场编号。
    std::optional<bool> acceptsNewerServerEnter(std::uint64_t enterId) const;
#if _AX_TESTS
    net::NetAgent& networkForTest() { return m_network; }
    const TownSync* townSyncForTest() const { return m_townSync.get(); }
#endif

protected:
    void replayReturnPushes(const std::vector<std::pair<std::uint16_t, std::string>>& pushes);

private:
    class TownNetwork final : public net::NetAgent
    {
    public:
        void replayReturnPush(std::uint16_t id, std::string_view bytes) { dispatchPush(id, bytes); }
    };

    void onPrepareLoad() override;
    void onDeactivate() override;
    bool sameSession() const;
    bool isCurrentTown() const;

    struct TownPortal
    {
        int32_t portalId   = 0;
        int32_t slot       = 0;
        int32_t destType   = 0;
        int32_t destTownId = 0;
        int32_t destPosX   = 0;
        int32_t destPosZ   = 0;
        int32_t destFacing = 1;
        mugen::Entity entity;
        // 世界坐标与触发半径（来自 TownConfig.portalPosX/Z 与 PortalConfig.radius）。
        mugen::Fixed posX;
        mugen::Fixed posZ;
        mugen::Fixed radius;
    };

    bool initTown();
    void stopTownSync();
    void sendEnterScene();
    virtual void requestEnterScene(const PB::Game::EnterSceneReq& request,
                                   std::function<void(const PB::Game::EnterSceneResp*, std::string_view)> reply);
    void presentEnterNetworkError();
    // 组队副本返城：服务端已代办入场，直接落地权威场景与玩家快照。
    void applyServerReturn();
    void fillLocalMovement(PB::Types::TownMovement* movement) const;
    void reportLocalState(float delta);
    void applyLocalCorrection();
    void receivePositionCorrection(const PB::Town::TownPositionCorrectionPush& push);

    void initPortals();
    void onPortalTriggered(const TownPortal& portal);
    // 每帧边沿触发检测；门禁（遮罩/加载盖/非栈顶/非本机操控）期间只跟踪不触发。
    void updatePortalTriggers();
    // 进入场景时用当前落点初始化逐门触发锁存，出生在门内不制造边沿。
    void initializePortalLatches();
    // 推送选关页：捕获返城来源并释放输入（Stage 类别由调用方解码）。
    void openDungeonSelect(DungeonEntryCategory category);

    void addMessagePushReceiver();
    virtual bool initInput();
    void onKeyPressed(ax::EventKeyboard::KeyCode code, ax::Event* event);
    void onKeyReleased(ax::EventKeyboard::KeyCode code, ax::Event* event);
    void setInputFromKey(ax::EventKeyboard::KeyCode code, bool pressed);
    void bindJoystick();
    void initNpcInteraction();
    void bindNpcInputFocus();
    void cancelNpcInteraction();
    std::optional<mugen::sim::VisualEntityView> localNpcHero() const;
    bool npcOverlayPresent(const class UIWidget* excluded = nullptr) const;
    // 新到组队邀请的弹窗调度；弹窗本体由 UIManager 持有。
    void updatePartyInvitation();

    void sendDuelInvite(int64_t targetPlayerId);
    void respondDuelInvite(int32_t accept);

    void bindMainMenuUi();
    void setupMainMenuButtonIcon();
    void onClickMainMenuButton(EventContext* context);
    void openMainMenu();
    void closeMainMenu();
    void destroyMainMenu();
    void setMainMenuInteractive(bool enabled);
    void layoutMainMenu(bool offscreen);
    void bindMainMenuFeatureButtons();
    void refreshMainMenuPlayerInfo();
    void subscribeAppearanceEvents();
    void refreshLocalAppearance();
    void refreshLocalPet();
    void applyPresentationAck(PresentationAck ack);
    void presentEntryFailure();
    bool gameplayControlsFrozen() const
    {
        return gameplayFrozenAfterPublish(m_hasPublishedPresentation, m_lastAck);
    }

private:
    struct EntryRetryLifetime
    {
        TownScreen* screen = nullptr;
    };

    TownBootParams m_boot;
    PartySessionIdentity m_identity;
    int64_t m_playerId = 0;
    int64_t m_characterId = 0;
    std::shared_ptr<EntryRetryLifetime> m_entryRetryLifetime;
    std::vector<TownPortal> m_portals;
    mugen::sim::World m_world;
    // 本地按键采样器（城镇只用方向）。
    mugen::sim::InputSampler m_sampler;
    mugen::Entity m_localEntity;
    TownNetwork m_network;
    std::unique_ptr<TownSync> m_townSync;
    std::shared_ptr<TownNpcInteraction> m_npcInteraction;
    // 物理键 → 逻辑输入。
    KeyBindings m_keyBindings;
    VirtualJoystick m_joystick;
    ax::EventListenerKeyboard* m_keyboardListener = nullptr;
    float m_accumulator                           = 0.0f;
    bool m_initialized                            = false;
    LocalPresentationBatch m_presentationBatch;
    PresentationAck m_lastAck                     = PresentationAck::Preparing;
    bool m_hasPublishedPresentation               = false;
    bool m_entryFailureShown                      = false;
    // 冻结上升沿已把按住收成松开边沿；解冻后清掉，供下一次冻结再释放。
    bool m_freezeHeldReleased                     = false;
    class WorldPresenterHolder;
    std::unique_ptr<WorldPresenterHolder> m_presenter;

    bool m_enteredScene = false;
    // 保留最近一次入场编号，包含已中止但仍可确认重试的请求。
    uint64_t m_enterId = 0;
    std::optional<std::string> m_pendingEnterNetworkError;
    float m_reportTimer = 0.0f;

    // 本地玩家角色半径（来自 RoleDef），用于传送门触发圆判定。
    mugen::Fixed m_roleRadius;
    // 逐门边沿触发规则类；门列表与锁存归它管理。
    TownPortalTrigger m_portalTrigger;

    // 本地移动上报：client_seq 与最近一次上报的离散状态（用于即时上报起停/朝向/状态变化）。
    uint32_t m_clientSeq  = 0;
    int32_t m_lastFacing  = 0;
    bool m_lastMoving     = false;
    std::string m_lastState;
    // 已应用的位置校正序号（拒绝更旧的校正）。
    uint32_t m_lastCorrectionSeq = 0;
    // 已确认给服务端的最近校正序号（回填到 TownMoveReport.ack_correction_seq）。
    uint32_t m_ackCorrectionSeq = 0;
    // 应用校正后强制下一帧立即上报，尽快把 ack 送回服务端。
    bool m_forceReport = false;
    // 待应用的权威位置校正（下一个逻辑帧前吸附本地玩家）。
    std::optional<mugen::FixedVec3> m_pendingCorrection;

    int64_t m_selectedPlayerId = 0;
    // 当前发出或收到的决斗邀请对象，作为远端显示的重要对象。
    int64_t m_interactingPlayerId = 0;

    bool m_showDuelInvite   = false;
    NavigationTicket m_duelEntry;
    uint32_t m_duelBattleId = 0;
    bool m_duelPopupVisible = false;
    int64_t m_duelInviterId = 0;
    std::string m_duelInviterName;

    // 组队邀请弹窗：已弹出过的邀请编号与在窗实例。
    std::uint64_t m_lastPromptedInvitationId = 0;
    std::weak_ptr<class PartyInvitePrompt> m_partyPrompt;

    GComponent* m_maskLayer      = nullptr;
    GComponent* m_mainMenuButton = nullptr;
    GComponent* m_mainMenu       = nullptr;
    bool m_mainMenuAnimating     = false;
};

}  // namespace gameui
