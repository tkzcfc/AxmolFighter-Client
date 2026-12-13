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
    // 玩家输入分歧和迟到系统命令的总次数，同一次回滚可合并多处分歧。
    uint64_t mispredictions = 0;
    // 本地预测与权威输入不符的次数，例如迟到边沿被顺延。
    uint64_t localMispredictions = 0;
    // 远端输入与沿用上一帧状态的预测不符的次数。
    uint64_t remoteMispredictions = 0;
};

// 一个槽位在指定帧的预测或权威输入。
struct SlotFrameEntry
{
    // 确认可以早于模拟到达，也可以覆盖已用预测，供纠错重推。
    PlayerInput input;
    // 该输入是否来自服务器确认。
    bool confirmed = false;
};

// 会话优先使用权威输入，其次使用本地已安排的输入，缺失时沿用上一帧的方向和按住状态。
// 预测最多领先所有槽位共同确认的进度一个窗口，确保最早分歧帧之前的快照仍可用于重推。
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

    // 保存本地预测，组装该帧时已确认的输入优先。
    void addLocalInput(uint64_t frame, PlayerInput input);
    // 服务器确认一帧某槽位的输入；重复输入幂等，冲突记录错误，允许乱序到达。
    void addConfirmedInput(uint64_t frame, uint32_t slot, PlayerInput input);
    // 服务器确认一帧的房间级系统命令；命令本身不做预测，迟到的命令触发回滚。
    bool addConfirmedSystem(uint64_t frame, SystemCommand command);
    // 整帧入口在写入前核对全部槽位、命令和已有确认。重发只能重复原帧，不能追加命令。
    [[nodiscard]] bool addConfirmedFrame(const FrameInput& input);
    // 仅查询保留窗口内经整帧入口确认的帧，独立于逐槽确认进度。
    bool hasCompleteFrame(uint64_t frame) const;

    // 逐帧追至目标。已到达时不触发纠错，中途受阻时保留已完成的推进。
    bool advanceTo(uint64_t frame);
    // 先处理待回滚，再检查下一帧能否推进。
    bool tick();
    // 只查询下一帧是否仍在预测窗口内，不改变统计。
    bool canAdvance() const;
    // 已有推进需求时准入一次预测；窗口阻塞记一次停顿，须在采样之前调用。
    bool admitAdvance();
    // 立即执行待回滚（若有），不推进新帧；供哈希对账前把世界刷新到一致状态。
    bool flushPendingRollback();

    // 本地已模拟到的帧号，可能包含预测输入。
    uint64_t currentFrame() const { return m_currentFrame; }
    // 各槽位连续确认帧号的最小值。该进度可领先模拟，系统命令是否收齐需另查整帧标记。
    uint64_t confirmedFrame() const;
    // 当前世界确定性哈希。
    uint64_t hash() const { return m_world.hash(); }
    // 读取指定帧末的哈希。尚未模拟到或历史不可用时返回 0，调用前需自行处理待回滚。
    uint64_t hashAt(uint64_t frame) const;
    // 只复制该帧结束后的状态，可能是预测帧。待回滚或快照不可用时保持 out 不变。
    [[nodiscard]] bool copyWorldAt(uint64_t frame, World& out) const;
    // 成功后从快照实际帧重新累计确认，清除旧输入和表现交付记录。解码失败时会话保持不变。
    bool resync(uint64_t frame, ByteBuffer& snapshot);

    // 借用待交付批次。重推可替换未交付的后缀，表现尚未就绪时保留批次供重试。
    const std::vector<PresentationEvent>& eventsToPresent() const { return m_delivery.events(); }
    // 仅在表现层返回 Presented 后确认整批，保留去重键以免回滚后重复交付。
    void clearEventsToPresent() { m_delivery.clearPending(); }

    // 回滚统计。
    const RollbackStats& stats() const { return m_stats; }
    // 可选的客户端快照测量探针；计时由调用端完成，不进入世界、快照或哈希。
    using SnapshotProbe = void (*)(void* context, bool begin);
    // 在保存快照前后同步通知调用方，探针不接管上下文。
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
    // 直推和重推共用一次推进。校验输入后保存前一帧快照，成功后才记录预测与表现事件。
    bool advanceOneFrame();
    // 保存“指定帧之后”的世界快照（用于回滚到该帧的下一帧）。
    void storeSnapshot(uint64_t afterFrame);
    // 更新槽位连续确认进度。
    void noteConfirmed(uint32_t slot, uint64_t frame);
    // 重置输入与快照历史到指定帧。
    void resetHistory(uint64_t frame);
    // 丢弃已落出回滚窗口（不可能再被回滚到）的输入与系统命令，避免历史无限增长。
    void pruneHistory();

    // 本地预测所属槽位。
    uint32_t m_localSlot = 0;
    // 整帧须覆盖的槽位数。
    uint32_t m_slotCount = 1;
    // 预测最多可领先槽位确认的帧数。
    uint32_t m_depth = kDefaultRollbackDepth;

    // 当前模拟世界，由会话独占。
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
    // 系统命令与整帧确认标记一起随输入窗口淘汰。
    struct FrameCommands
    {
        // 按执行顺序保存，整帧中的相同命令可出现多次。
        std::vector<SystemCommand> commands;
        // 空命令列表也需区分已完整收到与尚未收到。
        bool complete = false;
    };
    // 按帧保留逐条确认和整帧确认的命令列表。
    std::map<uint64_t, FrameCommands> m_systemCommands;

    // 待回滚到的最早错误预测帧；0 表示无。
    uint64_t m_pendingRollback = 0;

    // 表现交付只拥有键环与待消费事件，不参与会话推进。
    PresentationDelivery m_delivery;

    // 挂载世界时清零，重同步时继续累计。
    RollbackStats m_stats;
    // 表现端拥有探针上下文，会话只在克隆边界通知。
    void* m_snapshotProbeContext = nullptr;
    // 可选的快照测量回调。
    SnapshotProbe m_snapshotProbe = nullptr;
};
}  // namespace mugen::sim::rollback
