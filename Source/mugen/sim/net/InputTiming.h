#pragma once

#include "mugen/sim/net/ProtocolLimits.h"
#include <cstdint>

namespace mugen::sim::net
{

// 本地输入延迟的控制模式（调试面板可切换）。
enum class LocalDelayMode : uint8_t
{
    // 按平滑 RTT 自适应：低于阈值为 0，高于阈值覆盖超出部分的一半。
    Auto = 0,
    // 固定为 localDelayForcedFrames（逐帧趋近，仍不丢输入）。
    Forced = 1,
    // 关闭，恒为 0。
    Off = 2,
};

// 客户端联网同步的调参项。由 BattleStartPush 的帧参数与既定常量共同确定。
struct NetBattleSyncConfig
{
    // 输入领先量（预测目标帧 = 估计服务器帧 + 领先量）的初始值，来自 BattleStartPush.input_delay_frames；
    // 之后由服务器的到达反馈自适应调整。
    uint32_t inputDelayFrames = 4;
    // 自适应领先量的下限与上限（帧）。上限还会被回滚窗口与服务器接受上限封顶。
    uint32_t minLeadFrames = 2;
    uint32_t maxLeadFrames = 30;
    // 期望本地输入到达服务器时至少还剩的富余帧数（对应抖动余量）；最小富余低于它立即增大领先量。
    int64_t slackTargetFrames = 2;
    // 一个观察窗口内最小富余超过「目标 + 该值」才允许缩小领先量，形成滞回避免来回抖动。
    int64_t shrinkMarginFrames = 2;
    // 缩小领先量的观察窗口（以服务器反馈的输入帧号跨度计，帧）；每个窗口至少缩小 1 帧，富余越大缩得越多。
    uint32_t shrinkWindowFrames = 30;
    // 单次反馈最多增加的领先帧数，避免一次客户端卡顿把领先量顶到上限。
    uint32_t maxLeadStep = 8;
    // 开局校准的最长等待（本地毫秒）：首个 RTT 样本到达前本地输入保持不采样（按键状态保留），
    // 超过该时长仍无样本则放行。
    uint32_t calibrationTimeoutMs = 1500;
    // 每逻辑帧毫秒数（来自 BattleStartPush.frame_ms）。
    uint32_t frameMs = 33;
    // 确定性哈希对账间隔帧数，与服务端一致。
    uint32_t hashInterval = kHashInterval;
    // 回滚窗口深度，决定预测允许领先已确认帧的最大帧数。
    uint32_t rollbackDepth = 120;
    // 时钟偏移 EMA 平滑分母。
    int64_t clockSmoothingDiv = 8;
    // 冗余重发的最近本地输入帧数。
    uint32_t redundantInputFrames = 6;

    // 本地输入延迟 D（帧）：采样于第 t 帧的本地输入安排到第 t + D 帧生效并提前发给服务器，
    // 本地预测因此晚 D 帧才执行它，作为交换，客户端领先估计服务器帧的量同步减少 D 帧
    // （领先量 + D 恒等于覆盖 RTT 所需的帧数），本地对远端预测得更少，远端被回滚拉回的距离随之变小。
    LocalDelayMode localDelayMode = LocalDelayMode::Auto;
    // Forced 模式下的目标延迟帧数（上限 localDelayDebugMaxFrames）。
    uint32_t localDelayForcedFrames = 0;
    // 平滑 RTT 不超过该毫秒数时不启用本地输入延迟；超出部分的一半（按帧向上取整）由 D 承担。
    int64_t localDelayRttThresholdMs = 250;
    // 自动模式下 D 的上限（帧）。
    uint32_t localDelayMaxFrames = 5;
    // 调试强制模式下 D 的上限（帧）。
    uint32_t localDelayDebugMaxFrames = 8;
    // 增大 D 的最小间隔（本地毫秒，每次 1 帧）：升得快，但不在同一瞬间连升多帧。
    uint32_t localDelayRaiseIntervalMs = 100;
    // 减小 D 须持续满足条件的时长（本地毫秒，每次 1 帧）：降得慢。
    uint32_t localDelayLowerHoldMs = 2000;
    // 减小 D 的 RTT 滞回量（毫秒）：RTT 加上该值之后算出的 D 仍低于当前值才计入降低时长，避免阈值附近来回抖动。
    int64_t localDelayLowerMarginMs = 30;
};

// 服务器随 BattleFramesPush 下发的、针对本槽位的输入到达反馈（BattleFramesPush 字段的无协议镜像）。
struct ServerInputFeedback
{
    // 回显的本客户端最近一次推送时间戳（本地单调毫秒）；0 表示无新回显。
    uint64_t echoClientTimeMs = 0;
    // 自上次反馈以来首次到达输入的最小富余帧数及其输入帧号；slackSamples 为 0 表示无样本。
    int64_t slackMin = 0;
    uint64_t slackFrame = 0;
    uint32_t slackSamples = 0;
    // 服务器累计记录的本槽位迟到输入帧数。
    uint64_t lateInputs = 0;
};

// 单个同步实例的整数时钟、校准、RTT、领先量与输入延迟状态，不持有会话或安排引用。
class InputTiming
{
public:
    // 保留原始配置，初始 D 为零时钳制领先量。
    explicit InputTiming(NetBattleSyncConfig config);
    // 会话策略只读借用同一份原始配置。
    const NetBattleSyncConfig& config() const { return m_config; }
    // 在世界快照探针之前更新开始时间，其余状态留到原来的重置位置。
    void stageStartTimestamp(uint64_t startServerTimeMs);
    // 在会话槽位设置之后建立本次校准起点。
    void beginCalibration(uint64_t localNowMs);
    // 安排与哈希重置之后清理其余计时状态并建立偏移。
    void resetForStart(uint64_t startServerTimeMs, uint64_t localNowMs, uint64_t scheduledThrough);
    // 时钟样本不使用反馈中的服务器帧号。
    void onServerClock(uint64_t serverFrame, uint64_t serverTimeMs, uint64_t localNowMs);
    // 安排前沿为本次同步调用的值，不另存副本。
    void onServerFeedback(const ServerInputFeedback& feedback, uint64_t localNowMs, uint64_t scheduledThrough);
    // 先检查输入生效帧是否占用，再检查校准与领先量。
    bool inputReady(uint64_t localNowMs, uint64_t frame, uint64_t scheduledThrough) const;
    // 估计均只读取调用方提供的整数时间。
    uint64_t estimatedServerNowMs(uint64_t localNowMs) const;
    uint64_t estimatedServerFrame(uint64_t localNowMs) const;
    // 直接对齐偏移，保留 RTT、D 与领先量。
    void resetClock(uint64_t serverTimeMs, uint64_t localNowMs, uint64_t scheduledThrough);
    // 平滑后的时钟偏移（ms，= 服务端时间 - 本地单调时钟）。
    int64_t clockOffsetMs() const { return m_clockOffsetMs; }
    // 当前自适应输入领先量（帧）：预测目标帧领先估计服务器帧的帧数。
    uint32_t inputLeadFrames() const { return m_leadFrames; }
    // 当前本地输入延迟 D（帧）：本地输入晚 D 帧才在本地预测里生效。
    uint32_t localInputDelayFrames() const { return m_localDelay; }
    // 调试：切换本地输入延迟的控制模式（Auto / Forced / Off）；Forced 时 forcedFrames 为目标 D。
    // D 仍按每次 1 帧趋近目标，切换过程中不丢输入。
    void setLocalDelayMode(LocalDelayMode mode, uint32_t forcedFrames);
    LocalDelayMode localDelayMode() const { return m_config.localDelayMode; }
    uint32_t localDelayForcedFrames() const { return m_config.localDelayForcedFrames; }
    // 平滑 RTT 与抖动（ms，含至多一个服务器 tick 的持有时间）；尚无回显样本时为 0。
    int64_t rttMs() const { return m_rttMs; }
    int64_t rttJitterMs() const { return m_rttVarMs; }
    // 服务器累计记录的本槽位迟到输入帧数，以及最近一次反馈的最小富余帧数。
    uint64_t serverLateInputs() const { return m_lateInputs; }
    int64_t lastSlackMin() const { return m_lastSlack; }
    uint32_t lateInputs() const { return static_cast<uint32_t>(m_lateInputs); }
    int32_t lastSlackFrames() const { return static_cast<int32_t>(m_lastSlack); }

private:
    // 领先量上限：配置上限，同时留出回滚窗口与服务器接受窗口的余量。
    uint32_t maxLead() const;
    // 缩小领先量的下限：配置下限与按 RTT + 抖动估计的所需帧数（扣除本地输入延迟 D 已承担的部分）取大。
    uint32_t shrinkFloor() const;
    // 设置新领先量；之后真正按新领先量发出（追帧完成后）的帧才算新领先量下的样本。
    void setLead(uint32_t lead, uint64_t localNowMs, uint64_t scheduledThrough);
    // 领先量或 D 变化后重置反馈样本的有效起点并清空缩小观察窗口。
    void restartSlackSampling(uint64_t localNowMs, uint64_t scheduledThrough);
    // 清空缩小观察窗口。
    void resetShrinkWindow();
    // 自动模式的目标 D：按平滑 RTT 计算（可附加滞回量），受 localDelayMaxFrames 封顶。
    uint32_t desiredLocalDelay(int64_t rttMs) const;
    // 每次反馈后按滞回规则把 D 向目标靠拢（每次 1 帧），并让「领先量 + D」保持不变。
    void updateLocalDelay(uint64_t localNowMs, uint64_t scheduledThrough);
    // 把 D 改成 delay（相差 1 帧），同步调整领先量并重置反馈样本的有效起点。
    void setLocalDelay(uint32_t delay, uint64_t localNowMs, uint64_t scheduledThrough);

    // 以「服务端时间 - 本地单调时钟」为样本做 EMA 平滑。
    void updateClockOffset(uint64_t serverTimeMs, uint64_t localNowMs);

    // 原始配置由计时状态独占，保留构造值。
    NetBattleSyncConfig m_config;
    // 服务器帧 0 对应的墙钟时间戳。
    uint64_t m_startServerTimeMs = 0;
    bool m_hasStart = false;
    // start() 时的本地单调毫秒，用于校准超时。
    uint64_t m_startLocalMs = 0;

    // 服务端时钟偏移（ms），EMA 平滑。
    int64_t m_clockOffsetMs = 0;
    bool m_hasOffset = false;
    // 当前自适应输入领先量（帧）。
    uint32_t m_leadFrames = 2;
    // 本领先量生效后首个发出的输入帧号（输入帧 = 推进帧 + D）；早于它的反馈样本属于旧领先量 / 旧 D，忽略。
    uint64_t m_leadEffectiveFrame = 0;
    // 缩小观察窗口：起点输入帧号与窗口内最小富余。
    uint64_t m_shrinkWindowStart = 0;
    int64_t m_shrinkWindowMinSlack = 0;
    // RTT 平滑值与平均偏差（ms）。
    int64_t m_rttMs = 0;
    int64_t m_rttVarMs = 0;
    bool m_hasRtt = false;
    uint64_t m_lateInputs = 0;
    int64_t m_lastSlack = 0;
    // 当前本地输入延迟 D（帧）。
    uint32_t m_localDelay = 0;
    // 上一次增大 / 调整 D 的本地时间（毫秒），用于增大间隔。
    uint64_t m_localDelayChangedMs = 0;
    // 自动模式下「目标 D 低于当前 D」持续的起点（本地毫秒）；0 表示当前不满足。
    uint64_t m_localDelayLowerSinceMs = 0;
};

}  // namespace mugen::sim::net
