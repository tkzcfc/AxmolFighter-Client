#pragma once

#include "ui/battle/BattleMode.h"
#include "ui/battle/BattlePresentation.h"
#include "ui/battle/BattleBootParams.h"
#include "ui/battle/BattleDebugPanel.h"
#include "ui/battle/BattleTouchInput.h"
#include "mugen/render/battle/PoseTrack.h"
#include "mugen/sim/World.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/net/NetBattleSync.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "ui/party/PartyState.h"

#include <net/client_battle.pb.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <variant>
#include <string>
#include <vector>

namespace net
{
class NetAgent;
}

namespace gameui
{
struct PartyOpResult;

// 联网战斗的一秒窗口统计，供调试面板区分「回滚 / 模拟」与「表现层」的耗时，不参与任何模拟逻辑。
struct NetBattlePerfWindow
{
    // 窗口内的渲染帧数。
    uint32_t renderFrames = 0;
    // 窗口内最长的渲染帧间隔（毫秒）。
    double deltaMsMax = 0.0;
    // 窗口内回滚次数、重推帧数、错误预测数（含本地槽位被服务器改写的次数）、预测停顿次数。
    uint64_t rollbacks            = 0;
    uint64_t resimFrames          = 0;
    uint64_t mispredictions       = 0;
    uint64_t localMispredictions  = 0;
    uint64_t stalls               = 0;
    // 单个渲染帧内（网络回调累计）重推帧数的最大值。
    uint32_t maxResimInFrame = 0;
    // 窗口内推进的逻辑帧数、追帧（单个渲染帧推进多于一帧）多出的帧数、单帧最大推进帧数。
    uint32_t tickedFrames  = 0;
    uint32_t catchUpFrames = 0;
    uint32_t maxTicksInFrame = 0;
    // 本地预测推进（快照 + 世界 tick）耗时：合计与单渲染帧最大值（毫秒）。
    double simMsTotal = 0.0;
    double simMsMax   = 0.0;
    // 网络回调（确认输入、回滚重推、哈希对账）耗时：合计与单次最大值（毫秒）。
    double netMsTotal = 0.0;
    double netMsMax   = 0.0;
    // 表现层交付耗时：合计与单次最大值（毫秒）。
    double presentMsTotal = 0.0;
    double presentMsMax   = 0.0;
    // 快照克隆的次数、合计与单次最大耗时（毫秒，包含在 sim/net 耗时内）。
    uint64_t snapshotClones = 0;
    double snapshotMsTotal = 0.0;
    double snapshotMsMax = 0.0;
};

// 调试用的模拟网络时延：把战斗消息额外延迟一段时间，便于在本机复现高延迟。默认全 0 即关闭，
// 只影响本客户端收发战斗消息的时机（同方向保持先后顺序，类似 TCP），不改变任何模拟逻辑。
struct SimulatedLatency
{
    // 上行（BattleInputPush）与下行（BattleFramesPush / BattleSnapshotPush）各自的额外单向延迟（毫秒）。
    int32_t upMs   = 0;
    int32_t downMs = 0;
    // 在两个方向的延迟上再叠加 [0, jitterMs] 的随机抖动（毫秒）。
    int32_t jitterMs = 0;
};

// 联网按槽位的参战者公开信息；队友 HUD 只读投影用。
using NetBattleRosterPlayer = PartyBattleParticipant;

// 结束推送直接到达，先前的权威帧和快照却可能还在有序延迟队列中。
class BattleEndingFlow
{
public:
    enum class Stage { Playing, Draining, Presenting, Presented, Immediate, Failed };
    bool accept(const PB::Battle::BattleEndPush& push, NetBattleKind kind,
                std::optional<uint32_t> localSlot, int64_t localPlayerId);
    Stage stage() const { return m_stage; }
    bool ended() const { return m_stage != Stage::Playing; }
    bool aborted() const { return m_reason == Reason::Abort; }
    uint32_t endFrame() const { return m_endFrame; }
    std::string_view dialog() const;

    // 只有队列排空且恢复基线可用时才能选帧。后续重试复用同一份世界和事件。
    void prepare(mugen::sim::net::NetBattleSync* sync, bool inboundPending);
    mugen::sim::World& world() { return *m_world; }
    const mugen::sim::World& world() const { return *m_world; }
    mugen::Entity player() const { return m_player; }
    mugen::sim::view::ViewerContext viewer() const;
    const std::vector<mugen::sim::PresentationEvent>& events() const { return m_events; }
    void acknowledge(PresentationAck ack, uint64_t revision, BattleHudPublication& hud,
                     mugen::sim::rollback::RollbackSession& session);
    static std::vector<mugen::sim::PresentationEvent> throughFrame(
        const std::vector<mugen::sim::PresentationEvent>& events, uint64_t frame);

private:
    enum class Reason : int32_t { Ko = 0, Timeout = 1, Surrender = 2, Disconnect = 3, Abort = 4 };
    Stage m_stage = Stage::Playing;
    std::optional<Reason> m_reason;
    NetBattleKind m_kind = NetBattleKind::Duel;
    uint32_t m_endFrame = 0;
    bool m_win = false;
    bool m_draw = false;
    std::optional<mugen::sim::World> m_world;
    mugen::Entity m_player{};
    std::vector<mugen::sim::PresentationEvent> m_events;
};

// 联网 1v1 决斗战斗模式：服务器权威 lockstep + 客户端回滚（NetBattleSync）。
// 进入后先发 BattleReadyReq；收到 BattleStartPush 引导世界并启动本地预测，
// 随后以 BattleInputPush 提交预测输入、按 BattleFramesPush 确认帧对账，
// 哈希不一致时发 BattleResyncReq，收到 BattleSnapshotPush 复位。
class NetBattleMode : public IBattleMode
{
public:
    NetBattleMode(NetBattleParams params, net::NetAgent& agent);
    ~NetBattleMode() override;

    bool init(ax::Node& screenRoot) override;
    void onUpdate(float delta) override;
    bool presentationReady() const override;
    BattleDelivery delivery() const override;
    bool retryPresentation(uint64_t candidate) override;
    void acknowledgeReveal(uint64_t batch) override;
    void setControlsBlocked(bool blocked) override;
    PresentationAck lastPresentationAck() const override { return delivery().ack; }
    bool hasPublishedPresentation() const override { return m_hud.published(); }
    bool gameplayControlsFrozen() const override { return !canSubmitInput(); }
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
    bool textPresentationRevealed() const noexcept override { return m_textRevealed && !m_presentation.frozen(); }
    void onLoadingRevealed() override;
    void renderDebugPanel(const std::function<void()>& onLeave);

    const mugen::sim::World& world() const override;
    // 当前本地槽位的完整代际句柄；快照替换后仍以当前同步 World 为准。
    mugen::Entity localPlayer() const override;
    mugen::Entity lastHurtTarget() const override { return m_hud.lastHurtTarget(); }
    bool netInfo(BattleNetInfo& out) const override;

    // 世界已引导且已就位（重连时需等快照复位完成），供 GameScreen 延迟打开 HUD。
    bool isStarted() const { return m_started && !m_awaitSnapshot && !m_invalidated && !m_recoveryFailed; }
    // 已收到 BattleStartPush；重连快照完成前仍不可进入战斗。
    bool hasReceivedStart() const { return m_started; }
    // 重连开始后等待权威快照恢复的状态。
    bool isAwaitingSnapshot() const { return m_awaitSnapshot; }
    // 战斗已收到结束推送（含中止）；复活等待面板应立即收起。
    bool hasEnded() const { return m_ending.ended(); }
    const BattleEndingFlow& ending() const { return m_ending; }
    bool currentParticipation() const;
    void invalidateSession();
    // 权威终局接管页面后仍保留失败锁，禁止迟到的恢复数据重新引导。
    bool recoveryFailed() const { return m_recoveryFailed && !hasEnded(); }
    bool canSubmitInput() const;
    // 投降：发送 BattleLeaveReq。仅由玩家显式操作触发，关闭客户端 / 断线 / 切屏都不会调用。
    void requestLeave();
    bool partyLeaveRejected() const;
    bool leaveUnknown() const;
    bool leavePending() const;
    // 组队副本全员复活请求：服务端校验全灭暂停态后排队 ReviveCommand，重复提交由服务端合并；
    // 复活生效以权威帧改写房间事实为准，客户端不做乐观本地复活。
    void requestRevive();

    // 战斗种类与公开参战者名单；队友 HUD 只读投影，不参与模拟。
    NetBattleKind kind() const noexcept { return m_params.kind; }
    std::int64_t captainPlayerId() const noexcept;
    std::uint32_t localSlot() const noexcept { return m_localSlot; }
    const std::vector<NetBattleRosterPlayer>& roster() const noexcept { return m_roster; }
    // 启动参数只读回放（含组队副本运行标识），返城对账用。
    const NetBattleParams& params() const noexcept { return m_params; }

private:
#ifdef _AX_TESTS
    friend class NetBattleRecoveryTestAccess;
    uint32_t m_sentInputPushes = 0;
#endif
    void failRecovery(const char* reason);
    bool acceptsPush(uint32_t battleId) const;
    bool canSendInput() const;
    void notifyInput(const PB::Battle::BattleInputPush& push);
    bool validStart(const PB::Battle::BattleStartPush& push, const mugen::sim::WorldSetup& setup) const;
    bool restoreSnapshot(const PB::Battle::BattleSnapshotPush& push);
    virtual void sendPartyLeave(std::function<void(const PartyOpResult&)> callback);
    virtual void sendDuelLeave(const PB::Battle::BattleLeaveReq& request);
    void registerPushes();
    void sendReady();
    void sendInputPush();
    void sendResync(uint32_t frame);
    void onBattleStart(const PB::Battle::BattleStartPush& push);
    void applyRemoteAppearances(const PB::Battle::BattleStartPush& push);
    void onFrames(const PB::Battle::BattleFramesPush& push);
    void onSnapshot(const PB::Battle::BattleSnapshotPush& push);
    void onEnd(const PB::Battle::BattleEndPush& push);
    void updateEnding(float delta);
    // 由已确认/快照中的 PlayerSlots 收敛公开战场名单，绝不本地删除模拟实体。
    void refreshActiveRoster(const mugen::sim::World& source);
    void subscribeAppearanceEvents();
    void refreshLocalAppearance();
    int32_t resolveFollowPetId() const;
    void applyPresentationAck(PresentationAck ack);
    bool controlsBlocked() const;
    void invalidatePresentation();
    void freezeChangedOccurrence();
    // 收到下行推送：模拟时延关闭且队列为空时直接处理，否则按模拟时延排队。
    void deliverFrames(const PB::Battle::BattleFramesPush& push);
    void deliverSnapshot(const PB::Battle::BattleSnapshotPush& push);
    // 发出上行输入推送：同上，按模拟时延排队。
    void dispatchInputPush(PB::Battle::BattleInputPush push);
    // 处理已到期的模拟时延消息（每个渲染帧开头调用）。
    void flushSimulatedMessages(int64_t nowMs);
    // 返回 base 加抖动后的模拟延迟（毫秒）。
    int64_t simulatedDelayMs(int32_t baseMs);
    // 收集角色当前模拟位置，用于回滚前后比较。
    void collectRolePositions(std::vector<std::pair<mugen::Entity, mugen::FixedVec3>>& out);
    // 把一次回滚对各角色位置的改写（新 - 旧）交给表现层平滑消化。
    void applyRollbackCorrections(const std::vector<std::pair<mugen::Entity, mugen::FixedVec3>>& before);
    // 把一次网络回调的耗时与重推帧数记入统计窗口。
    void recordNetCallback(double ms, uint64_t resimFrames);
    // 快照边界探针：墙钟测量始终留在客户端。
    static void snapshotProbe(void* context, bool begin);
    // 渲染帧末尾结算：折算单帧重推最大值、滚动一秒窗口。
    void finishRenderFrame(float delta);

    class WorldPresenterHolder;
    std::unique_ptr<WorldPresenterHolder> m_presenter;
    std::unique_ptr<mugen::sim::net::NetBattleSync> m_sync;
    // 所属 Screen 的原生显示节点，战斗世界挂在此节点下。
    ax::Node* m_screenRoot = nullptr;

    NetBattleParams m_params;
    PartySessionIdentity m_partyIdentity;
    std::shared_ptr<void> m_pushLifetime;
    bool m_invalidated = false;
    bool m_recoveryFailed = false;
    double m_rejoinElapsed = 0;
    // 首次揭盖前推进的帧不能在首次输入排程补齐间隙时补发。
    uint64_t m_inputAfterFrame = 0;
    net::NetAgent& m_agent;
    // 本地按键采样器。
    mugen::sim::InputSampler m_sampler;
    // 与 HUD 共享的触屏边界；回滚与快照后保留键盘物理状态。
    BattleTouchInput m_touchInput{m_sampler};
    BattleDebugPanel m_debugPanel;

    uint32_t m_localSlot = 0;
    uint32_t m_frameMs   = 33;
    // 仅由 GameScreen 的实际加载揭盖置位，控制 HUD 是否可排空文本。
    bool m_textRevealed  = false;
    BattlePresentation m_presentation;
    bool m_controlsBlocked = false;
    BattleHudPublication m_hud;
    BattleInputBoundary m_inputBoundary;
    bool m_occurrenceFrozen = false;
    bool m_started       = false;
    // 已收到 resume 开始参数但快照尚未到达：此期间不推进、不对账。
    bool m_awaitSnapshot = false;
    BattleEndingFlow m_ending;
    bool m_leaveSent     = false;
    bool m_duelSendFailed = false;
    double m_duelLeaveElapsed = 0;
    // 每次申请独占一份结果，旧回执不能影响下一次申请或已销毁的战斗。
    enum class PartyLeave { Pending, Accepted, Rejected, Unknown };
    std::shared_ptr<PartyLeave> m_partyLeave;
    bool m_resyncPending = false;
    // 渲染插值进度：从最近一次逻辑 tick 起算，与逻辑 tick 同相。
    mugen::TickAlpha m_tickAlpha;
    mugen::Entity m_localPlayer{};

    // 当前一秒窗口与上一个完整窗口（面板显示后者）。
    NetBattlePerfWindow m_perfWindow;
    NetBattlePerfWindow m_perfLast;
    // 整场战斗中出现过的最坏值，便于复现后读取。
    NetBattlePerfWindow m_perfWorst;
    // 当前窗口起点的回滚统计，窗口结束时求差。
    mugen::sim::rollback::RollbackStats m_perfStatsBase;
    float m_perfWindowElapsed = 0.0f;
    // 当前渲染帧内网络回调累计重推帧数。
    uint64_t m_frameResim = 0;
    // 当前一次快照克隆的起始时间。
    double m_snapshotBeginMs = 0.0;
    // 本场战斗累计发出的重同步请求次数（哈希不一致时）。
    uint32_t m_resyncRequests = 0;
    // 回滚改写了本地英雄位置的次数、最近一次与累计的改写距离（渲染单位）。
    uint32_t m_localCorrections       = 0;
    float m_lastLocalCorrection       = 0.0f;
    float m_worstLocalCorrection      = 0.0f;
    // 回滚改写了对端英雄位置的次数、最近一次与最大的改写距离（渲染单位；表现层以长时间常数滑行消化）。
    uint32_t m_remoteCorrections      = 0;
    float m_lastRemoteCorrection      = 0.0f;
    float m_worstRemoteCorrection     = 0.0f;
    // 调试面板的本地输入延迟设置：模式（0 自动 / 1 固定 / 2 关闭）与固定帧数。
    int m_delayModeUi   = 0;
    int m_delayForcedUi = 2;

    // 模拟时延设置与排队中的消息。
    SimulatedLatency m_sim;
    // 参战者公开名单（按 BattleStartPush 下发顺序），队友 HUD 投影用。
    std::vector<NetBattleRosterPlayer> m_startRoster;
    // 原形的完整代际句柄按槽保存，变身后仍能区分同职业参战者。
    std::vector<mugen::Entity> m_originalActors;
    std::vector<NetBattleRosterPlayer> m_roster;
    struct DelayedInbound
    {
        int64_t dueMs = 0;
        std::variant<PB::Battle::BattleFramesPush, PB::Battle::BattleSnapshotPush> push;
    };
    struct DelayedOutbound
    {
        int64_t dueMs = 0;
        PB::Battle::BattleInputPush push;
    };
    std::deque<DelayedInbound> m_inbound;
    std::deque<DelayedOutbound> m_outbound;
    // 各方向最近一次排队消息的到期时间，保证同方向消息不乱序。
    int64_t m_lastInboundDueMs  = 0;
    int64_t m_lastOutboundDueMs = 0;
    uint32_t m_simRng           = 12345;
};

}  // namespace gameui
