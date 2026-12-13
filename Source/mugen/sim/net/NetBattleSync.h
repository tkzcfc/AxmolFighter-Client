#pragma once

#include "mugen/sim/net/InputTiming.h"
#include "mugen/sim/net/LocalInputSchedule.h"
#include "mugen/sim/net/ProtocolLimits.h"  // kHashInterval / kMaxInputLead
#include "mugen/sim/rollback/RollbackSession.h"
#include "mugen/sim/input/FrameInput.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/World.h"

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace mugen::sim::net
{

// 协议无关的客户端锁步同步逻辑：时钟同步、自适应输入领先量、预测帧目标、输入冗余、哈希对账与重同步决策。
// 不依赖引擎与网络；NetBattleMode 把 protobuf 推送翻译成本类的调用，便于无头回环测试。
class NetBattleSync
{
public:
    NetBattleSync(uint32_t localSlot, uint32_t slotCount, NetBattleSyncConfig config = {});

    // 挂载已初始化世界，记录服务器帧 0 对应的墙钟时间戳，并以当前本地时钟建立首个偏移样本。
    void start(World world, uint64_t startServerTimeMs, uint64_t localNowMs);

    rollback::RollbackSession& session() { return m_session; }
    const rollback::RollbackSession& session() const { return m_session; }

    uint32_t localSlot() const { return m_localSlot; }

    // 用 FramesPush 的 server_frame/server_time_ms 更新时钟偏移估计。
    void onServerClock(uint64_t serverFrame, uint64_t serverTimeMs, uint64_t localNowMs);
    // 消化服务器的输入到达反馈：用回显时间戳测 RTT，用到达富余帧数调整输入领先量。
    // 领先量只影响之后推进的帧，不会跳帧、也不会改写已发送帧的内容：增大时预测多追几帧，
    // 缩小时在 targetFrame 追上之前暂停推进。
    void onServerFeedback(const ServerInputFeedback& feedback, uint64_t localNowMs);

    // 本地输入此刻是否应当采样（frame 为即将推进的帧号）。调用方在返回 false 时跳过输入采样并提交空输入，
    // 按键状态保留（不丢失、不重复），放行后的第一帧照常发出。以下情况返回 false：
    // 1) 首个 RTT 样本到达前：初始领先量远小于 RTT；
    // 2) 领先量刚增大或刚从卡顿 / 重同步追帧期间：追帧生成的帧领先估计服务器帧不足（早已过去），
    //    其输入必然迟到，被服务器顺延执行后客户端要回滚，表现为角色被拉回；
    // 3) 本地输入延迟 D 刚减小：本帧的生效帧（frame + D）已被上一次采样占用，不能改写，留到下一帧采样。
    // 校准超时后无条件放行 1)。
    bool inputReady(uint64_t localNowMs, uint64_t frame) const;
    // 本地时钟下应预测到的目标帧号（估计服务器帧 + 当前输入领先量，受回滚窗口封顶）。
    uint64_t targetFrame(uint64_t localNowMs) const;
    // 由时钟偏移估计服务端当前帧号。
    uint64_t estimatedServerFrame(uint64_t localNowMs) const;
    // 由时钟偏移估计服务端当前时间（本地单调时钟 + 平滑偏移）。
    uint64_t estimatedServerNowMs(uint64_t localNowMs) const;

    // 提交即将推进的 frame 的本地输入（input 为 inputReady 放行时的采样结果，否则为空 = 状态不变），并记录到冗余环。
    // 采样结果被安排到 frame + D 帧（D 为当前本地输入延迟）：每个帧号恰好获得一份输入且之后不再改写——
    // D 增大时中间空出的帧补“状态不变”输入，D 减小时调用方因 inputReady 为 false 而不采样，本帧不安排新输入。
    // frame 自身的输入取自此前安排的结果（D = 0 时即本次提交）。
    void submitLocalInput(uint64_t frame, std::optional<PlayerInput> input);
    // 服务器确认单帧输入 / 系统命令（委托给回滚会话）。
    void confirmInput(uint64_t frame, uint32_t slot, PlayerInput input);
    bool confirmSystem(uint64_t frame, SystemCommand command);
    // 只传入成功解码的整帧。核对包头、槽位与全部命令后一次确认，拒绝时不写入部分输入。
    // 此入口替代该帧的逐条 confirmInput / confirmSystem。仅逐槽确认不能证明命令已收齐。
    [[nodiscard]] bool confirmAuthoritativeFrame(uint64_t wrapperFrame, const FrameInput& input);
    // 从挂载或恢复基线连续收到的完整权威帧，可领先本地模拟。
    uint64_t authoritativeThrough() const { return m_authoritativeThrough; }
    // 仅复制已模拟且连续确认的精确帧。失败时保持 out 不变，调用方不能用预测世界替代。
    [[nodiscard]] bool copyAuthoritativeWorldAt(uint64_t frame, World& out) const;
    // 应用全部已提交确认后立即执行待回滚，刷新世界到一致状态（哈希对账前调用）。
    bool flushRollback() { return m_session.flushPendingRollback(); }
    // 服务器哈希对账；与本地不一致时记录失步并返回 true（需重同步）。
    bool reportHashCheck(uint64_t frame, uint64_t authHash);
    // 服务器哈希对账；与本地不一致时返回 true（需重同步）。
    bool checkServerHash(uint64_t frame, uint64_t hash) { return reportHashCheck(frame, hash); }
    // 收集已确认哈希帧的客户端哈希（供 BattleInputPush.client_hashes，增量）。
    void collectClientHashes(std::vector<std::pair<uint64_t, uint64_t>>& out);
    // 收集仍未确认的本地输入帧（供 BattleInputPush.inputs 冗余重发）。
    void collectPendingInputs(std::vector<std::pair<uint64_t, PlayerInput>>& out);
    // 采用服务器快照复位到指定帧。
    bool resync(uint64_t frame, ByteBuffer& snapshot, InputSampler& sampler);
    // 以快照携带的服务器时间直接重置时钟偏移（不做 EMA 平滑）。重连时世界从帧 0 的开始参数
    // 引导、再由快照跳到远大于 0 的当前帧，必须立刻把估计服务器帧对齐到快照帧附近。
    void resetClock(uint64_t serverTimeMs, uint64_t localNowMs);

    // 平滑后的时钟偏移（ms，= 服务端时间 - 本地单调时钟）。
    int64_t clockOffsetMs() const { return m_timing.clockOffsetMs(); }
    // 当前自适应输入领先量（帧）：预测目标帧领先估计服务器帧的帧数。
    uint32_t inputLeadFrames() const { return m_timing.inputLeadFrames(); }
    // 当前本地输入延迟 D（帧）：本地输入晚 D 帧才在本地预测里生效。
    uint32_t localInputDelayFrames() const { return m_timing.localInputDelayFrames(); }
    // 调试：切换本地输入延迟的控制模式（Auto / Forced / Off）；Forced 时 forcedFrames 为目标 D。
    // D 仍按每次 1 帧趋近目标，切换过程中不丢输入。
    void setLocalDelayMode(LocalDelayMode mode, uint32_t forcedFrames);
    LocalDelayMode localDelayMode() const { return m_timing.localDelayMode(); }
    uint32_t localDelayForcedFrames() const { return m_timing.localDelayForcedFrames(); }
    // 最近一个已安排输入的帧号（含尚未推进到的未来帧）。
    uint64_t scheduledThroughFrame() const { return m_localInputSchedule.scheduledThroughFrame(); }
    // 平滑 RTT 与抖动（ms，含至多一个服务器 tick 的持有时间）；尚无回显样本时为 0。
    int64_t rttMs() const { return m_timing.rttMs(); }
    int64_t rttJitterMs() const { return m_timing.rttJitterMs(); }
    // 服务器累计记录的本槽位迟到输入帧数，以及最近一次反馈的最小富余帧数。
    uint64_t serverLateInputs() const { return m_timing.serverLateInputs(); }
    int64_t lastSlackMin() const { return m_timing.lastSlackMin(); }
    uint32_t lateInputs() const { return m_timing.lateInputs(); }
    int32_t lastSlackFrames() const { return m_timing.lastSlackFrames(); }
    // 哈希对账累计匹配次数。
    uint64_t hashMatchCount() const { return m_hashMatchCount; }
    // 最近一次对账是否发现失步。
    bool desynced() const { return m_desynced; }
    uint64_t desyncFrame() const { return m_desyncFrame; }
    uint64_t desyncLocalHash() const { return m_desyncLocalHash; }
    uint64_t desyncAuthHash() const { return m_desyncAuthHash; }
    // 当前预测领先已确认帧的帧数。
    uint64_t aheadFrames() const;

private:
    // 计时与原始配置的唯一所有者。
    InputTiming m_timing;
    uint32_t m_localSlot = 0;
    rollback::RollbackSession m_session;
    // 乱序完成标记随会话的命令窗口保存和回收，这里只保留无缺口的进度。
    uint64_t m_authoritativeThrough = 0;
    // 最近一次已发送客户端哈希的帧号。
    uint64_t m_lastSentHashFrame = 0;
    // 哈希对账累计匹配次数。
    uint64_t m_hashMatchCount = 0;
    // 最近一次对账失步记录。
    bool m_desynced = false;
    uint64_t m_desyncFrame = 0;
    uint64_t m_desyncLocalHash = 0;
    uint64_t m_desyncAuthHash = 0;
    // 本地输入安排与冗余历史。
    LocalInputSchedule m_localInputSchedule;
};

}  // namespace mugen::sim::net
