#pragma once
#include "SnapshotHistory.h"
#include "PresentationDelivery.h"
#include "mugen/core/serialize/ByteBuffer.h"
#include "mugen/sim/World.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/input/FrameInput.h"
#include <cstdint>
#include <limits>
#include <map>
#include <vector>

namespace mugen::sim::rollback
{
// 默认回滚窗口深度：预测允许领先已确认帧的最多帧数。
inline constexpr uint32_t kDefaultRollbackDepth = 120;

// 回滚会话累计统计，供联机调试与基准输出。
struct RollbackStats
{
    // 实际执行回滚的次数。
    uint64_t rollbacks = 0;
    // 单次回滚重推的最大帧数。
    uint64_t maxDepth = 0;
    // 累计重推的帧数。
    uint64_t resimFrames = 0;
    // 因预测超前超过窗口深度被阻塞的次数。
    uint64_t stalls = 0;
    // 累计发现的错误预测（确认输入与已用输入不一致）次数。
    uint64_t mispredictions = 0;
    // 其中本地槽位的错误预测次数：本地输入被服务器改写（迟到被补空等），不应在正常网络下出现。
    uint64_t localMispredictions = 0;
    // 其中远端槽位的错误预测次数：远端边沿或状态变化与“状态不变”预测不符，属预期行为。
    uint64_t remoteMispredictions = 0;
};

// 单槽位单帧的输入条目：实际使用的命令及是否已由服务器确认。
struct SlotFrameEntry
{
    // 该帧实际推入世界的玩家输入。
    PlayerInput input;
    // 该输入是否来自服务器确认。
    bool confirmed = false;
};

// 整个世界的输入预测与回滚会话，编译进客户端与战斗服。
//
// 服务器权威：服务器按帧广播各槽位的确认输入。会话对缺失输入做本地预测
// （本地槽位用 addLocalInput 提交的输入，缺失或远端槽位预测为“状态不变”：方向与按住保持、无边沿），
// 当确认输入与已用预测不一致时，回滚到最早不一致帧之前的快照并按新输入重推。
// 预测只保持电平状态、不复制边沿，避免重复触发按下（如攻击按键）。
// 预测帧数受 m_depth 限制，超前过多时停止推进，避免快照被覆盖而无法回滚。
class RollbackSession
{
public:
    // 以本地槽位、槽位数与回滚窗口深度构造空会话；推进前须通过 setWorld 挂载世界。
    RollbackSession(uint32_t localSlot, uint32_t slotCount, uint32_t depth = kDefaultRollbackDepth);
    // 挂载已初始化世界并接管其所有权，重置全部输入与快照状态。
    void setWorld(World world);
    // 挂载后允许调整本地槽位。
    void setLocalSlot(uint32_t slot) { m_localSlot = slot; }

    World& world() { return m_world; }
    const World& world() const { return m_world; }
    uint32_t localSlot() const { return m_localSlot; }
    uint32_t slotCount() const { return m_slotCount; }

    // 本地槽位提交一帧预测输入；若该帧已确认则忽略本地预测。
    void addLocalInput(uint64_t frame, PlayerInput input);
    // 服务器确认一帧某槽位的输入；重复输入幂等，冲突记录错误，允许乱序到达。
    void addConfirmedInput(uint64_t frame, uint32_t slot, PlayerInput input);
    // 服务器确认一帧的房间级系统命令；命令本身不做预测，迟到的命令触发回滚。
    bool addConfirmedSystem(uint64_t frame, SystemCommand command);
    // 整帧入口在写入前核对全部槽位、命令和已有确认。重发只能重复原帧，不能追加命令。
    [[nodiscard]] bool addConfirmedFrame(const FrameInput& input);
    // 仅查询保留窗口内经整帧入口确认的帧，独立于逐槽确认进度。
    bool hasCompleteFrame(uint64_t frame) const;

    // 推进世界到指定帧；预测缺失时按规则补齐。预测超前超过窗口深度时返回 false 且不推进。
    bool advanceTo(uint64_t frame);
    // 推进一帧；预测超前超过窗口深度时返回 false 且不推进。
    bool tick();
    // 只查询下一帧是否仍在预测窗口内，不改变统计。
    bool canAdvance() const;
    // 已有推进需求时准入一次预测；窗口阻塞记一次停顿，须在采样之前调用。
    bool admitAdvance();
    // 立即执行待回滚（若有），不推进新帧；供哈希对账前把世界刷新到一致状态。
    bool flushPendingRollback();

    // 已模拟到的最新帧号。
    uint64_t currentFrame() const { return m_currentFrame; }
    // 全部槽位均已确认到的最晚帧号。
    uint64_t confirmedFrame() const;
    // 当前世界确定性哈希。
    uint64_t hash() const { return m_world.hash(); }
    // 返回指定帧之后的世界快照哈希；快照已被覆盖时返回 0。
    uint64_t hashAt(uint64_t frame) const;
    // 只复制该帧结束后的状态，可能是预测帧。待回滚或快照不可用时保持 out 不变。
    [[nodiscard]] bool copyWorldAt(uint64_t frame, World& out) const;
    // 采用服务器快照复位到指定帧，丢弃旧输入与快照历史，继续匹配后续确认输入。
    bool resync(uint64_t frame, ByteBuffer& snapshot);

    // 自上次 clearEventsToPresent 以来新产生且去重后的表现事件。
    const std::vector<PresentationEvent>& eventsToPresent() const { return m_delivery.events(); }
    // 确认表现层已消费待表现事件；保留去重键，避免回滚后再次交付。
    void clearEventsToPresent() { m_delivery.clearPending(); }

    // 回滚统计。
    const RollbackStats& stats() const { return m_stats; }
    // 可选的客户端快照测量探针；计时由调用端完成，不进入世界、快照或哈希。
    using SnapshotProbe = void (*)(void* context, bool begin);
    void setSnapshotProbe(void* context, SnapshotProbe probe)
    {
        m_snapshotProbeContext = context;
        m_snapshotProbe = probe;
    }

private:
    // 判断两个玩家输入是否逐字段一致。
    static bool samePlayerInput(const PlayerInput& a, const PlayerInput& b);
    // 只读构造下一帧输入；成功推进后再记录各槽位实际使用的输入。
    FrameInput buildInput(uint64_t frame) const;
    // 记录一次错误预测并提前最早回滚帧。
    void markMisprediction(uint64_t frame);
    // 回滚到指定帧之前并重推到回滚前的最新帧。
    bool rollbackTo(uint64_t frame);
    // 内部推进一帧：存快照、构造输入、tick、收集事件。
    bool advanceOneFrame();
    // 保存“指定帧之后”的世界快照（用于回滚到该帧的下一帧）。
    void storeSnapshot(uint64_t afterFrame);
    // 更新槽位连续确认进度。
    void noteConfirmed(uint32_t slot, uint64_t frame);
    // 重置输入与快照历史到指定帧。
    void resetHistory(uint64_t frame);
    // 丢弃已落出回滚窗口（不可能再被回滚到）的输入与系统命令，避免历史无限增长。
    void pruneHistory();

    uint32_t m_localSlot = 0;
    uint32_t m_slotCount = 1;
    uint32_t m_depth = kDefaultRollbackDepth;

    World m_world;
    // world() 可写，单独初始化它并未建立会话快照基线。
    bool m_mounted = false;
    // 已模拟到的最新帧号。
    uint64_t m_currentFrame = 0;
    // 快照存储与可用范围，不拥有会话推进或表现交付策略。
    SnapshotHistory m_history;

    // 每槽位的帧输入条目：实际使用（含预测）与已确认输入。
    std::vector<std::map<uint64_t, SlotFrameEntry>> m_inputs;
    // 本地槽位的预测输入，按帧保存。
    std::map<uint64_t, PlayerInput> m_localInputs;
    // 每槽位连续确认到的最晚帧号。
    std::vector<uint64_t> m_confirmedUpTo;
    struct FrameCommands
    {
        std::vector<SystemCommand> commands;
        // 空命令列表也需区分已完整收到与尚未收到。
        bool complete = false;
    };
    std::map<uint64_t, FrameCommands> m_systemCommands;

    // 待回滚到的最早错误预测帧；0 表示无。
    uint64_t m_pendingRollback = 0;

    // 表现交付只拥有键环与待消费事件，不参与会话推进。
    PresentationDelivery m_delivery;

    RollbackStats m_stats;
    // 表现端拥有探针上下文，会话只在克隆边界通知。
    void* m_snapshotProbeContext = nullptr;
    SnapshotProbe m_snapshotProbe = nullptr;
};
}  // namespace mugen::sim::rollback
