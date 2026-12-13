#include "RollbackSession.h"

#include "mugen/core/serialize/Hash.h"

#include <algorithm>

namespace mugen::sim::rollback
{
namespace
{
// 整帧重发必须保留命令顺序和次数，包括同一帧内的重复命令。
bool sameCommands(const std::vector<SystemCommand>& left, const std::vector<SystemCommand>& right)
{
    if (left.size() != right.size())
        return false;
    if (left.empty())
        return true;
    ByteBuffer a, b;
    BinaryWriter first(a), second(b);
    if (!first.write(left) || !second.write(right))
        return false;
    first.finish();
    second.finish();
    return a.len() == b.len() && std::equal(a.data(), a.data() + a.len(), b.data());
}

// 缺帧时只沿用上一帧末的方向与按住状态，重放按键边沿或迟到步会重复触发动作。
PlayerInput unchangedPrediction(const World& world, uint32_t slot)
{
    PlayerInput input;
    input.slot        = slot;
    const auto& slots = world.ecs().singleton<PlayerSlots>().entities;
    const auto found  = slots.find(slot);
    if (found == slots.end())
        return input;
    if (const auto* state = world.ecs().tryGet<PlayerInputStateComponent>(found->second))
    {
        input.direction = state->direction;
        input.held      = state->held;
    }
    return input;
}
}  // namespace

RollbackSession::RollbackSession(uint32_t localSlot, uint32_t slotCount, uint32_t depth)
    : m_localSlot(localSlot), m_slotCount(slotCount), m_depth(depth == 0 ? kDefaultRollbackDepth : depth),
      m_history(m_depth), m_delivery(m_depth)
{
    if (m_slotCount == 0)
        m_slotCount = 1;
    m_inputs.resize(m_slotCount);
    m_confirmedUpTo.assign(m_slotCount, 0);
}

void RollbackSession::setWorld(World world)
{
    m_world        = std::move(world);
    m_currentFrame = m_world.frame();
    m_history.setMinimumFrame(m_currentFrame);
    storeSnapshot(m_currentFrame);
    m_localInputs.clear();
    m_systemCommands.clear();
    for (auto& slot : m_inputs)
        slot.clear();
    for (uint32_t slot = 0; slot < m_slotCount; ++slot)
        m_confirmedUpTo[slot] = m_currentFrame;
    m_pendingRollback = 0;
    m_stats           = {};
    m_delivery.reset();
    m_mounted = m_world.initialized();
}

void RollbackSession::addLocalInput(uint64_t frame, PlayerInput input)
{
    if (frame <= m_history.minimumFrame() || !isValidPlayerInput(input))
        return;
    input.slot = m_localSlot;
    m_localInputs[frame] = std::move(input);
}

void RollbackSession::addConfirmedInput(uint64_t frame, uint32_t slot, PlayerInput input)
{
    if (!isValidPlayerInput(input))
        return;
    if (frame == 0 || slot >= m_slotCount)
    {
        MG_LOG_E("addConfirmedInput out of range: slot {} frame {}", slot, frame);
        MG_ASSERT(frame != 0 && slot < m_slotCount);
        return;
    }
    // 修正第 F 帧需要 F-1 帧快照。窗口下界本身不能再改，已完整确认的帧也不接受单槽覆盖。
    if (frame <= m_history.minimumFrame() || hasCompleteFrame(frame))
        return;
    input.slot = slot;
    auto& entry = m_inputs[slot][frame];
    if (entry.confirmed)
    {
        if (!samePlayerInput(entry.input, input))
            MG_LOG_E("conflicting confirmed inputs for slot {} frame {}", slot, frame);
        return;
    }
    // 收包时只标记最早的分歧帧，同批确认写完后再统一重推。
    if (frame <= m_currentFrame && !samePlayerInput(entry.input, input))
    {
        markMisprediction(frame);
        if (slot == m_localSlot)
            ++m_stats.localMispredictions;
        else
            ++m_stats.remoteMispredictions;
    }
    entry = {input, true};
    noteConfirmed(slot, frame);
}

bool RollbackSession::addConfirmedSystem(uint64_t frame, SystemCommand command)
{
    if (!isValidSystemCommand(command))
        return false;
    if (frame == 0)
    {
        MG_LOG_E("addConfirmedSystem frame must be positive");
        MG_ASSERT(frame != 0);
        return false;
    }
    if (frame <= m_history.minimumFrame())
        return false;
    auto& entry = m_systemCommands[frame];
    // 逐条确认把相同命令视为重发。整帧命令可有重复项，须通过 addConfirmedFrame 一次提交。
    const uint64_t key = hashCanonical(command);
    for (const auto& existing : entry.commands)
        if (hashCanonical(existing) == key)
            return true;
    if (entry.complete)
        return false;
    entry.commands.push_back(std::move(command));
    if (frame <= m_currentFrame)
        markMisprediction(frame);
    return true;
}

bool RollbackSession::addConfirmedFrame(const FrameInput& input)
{
    const auto frame = input.frame;
    // 卡顿时连续确认可以远超模拟进度。只限制超出模拟和连续确认进度的乱序跨度。
    const auto frontier = std::max(m_currentFrame, confirmedFrame());
    if (!m_mounted || !m_world.initialized() || frame <= m_history.minimumFrame() ||
        (frame > frontier && frame - frontier > m_depth) || input.players.size() != m_slotCount ||
        !input.puppetUpdates.empty() || !isValidFrameInput(input))
        return false;

    // isValidFrameInput 已排除重复槽位。再核对范围和数量，才能保证没有预测槽位混入。
    for (const auto& player : input.players)
    {
        if (player.slot >= m_slotCount)
            return false;
        const auto& entries = m_inputs[player.slot];
        const auto it = entries.find(frame);
        if (it != entries.end() && it->second.confirmed && !samePlayerInput(it->second.input, player))
            return false;
    }
    const auto existing = m_systemCommands.find(frame);
    if (existing != m_systemCommands.end())
    {
        // 即使此前只逐条确认过命令，也要求整份列表一致，避免覆盖已经生效的顺序和次数。
        if (!sameCommands(existing->second.commands, input.systemCommands))
            return false;
        if (existing->second.complete)
            return true;
    }

    // 所有冲突都在首次写入前拒绝，避免部分槽位提前推进确认进度。
    for (const auto& player : input.players)
        addConfirmedInput(frame, player.slot, player);
    // 模拟时缺省为空命令。补到非空列表才需要纠错，空列表仍要登记整帧已收齐。
    if (existing == m_systemCommands.end() && !input.systemCommands.empty() && frame <= m_currentFrame)
        markMisprediction(frame);
    m_systemCommands[frame] = {input.systemCommands, true};
    return true;
}

bool RollbackSession::hasCompleteFrame(uint64_t frame) const
{
    const auto it = m_systemCommands.find(frame);
    return it != m_systemCommands.end() && it->second.complete;
}

bool RollbackSession::advanceTo(uint64_t frame)
{
    while (m_currentFrame < frame)
    {
        if (!tick())
            return false;
    }
    return true;
}

bool RollbackSession::tick()
{
    // 先执行待回滚，再决定是否推进下一帧。
    if (m_pendingRollback != 0)
    {
        if (!rollbackTo(m_pendingRollback))
            return false;
    }
    if (!admitAdvance())
        return false;
    return advanceOneFrame();
}

bool RollbackSession::canAdvance() const
{
    const uint64_t nextFrame = m_currentFrame + 1;
    // 已确认帧可能领先于当前帧（启动阻塞或卡顿后追帧），此时没有预测领先，不得做无符号减法。
    const uint64_t confirmed = confirmedFrame();
    if (nextFrame > confirmed && nextFrame - confirmed > m_depth)
        return false;
    return true;
}

bool RollbackSession::admitAdvance()
{
    if (!m_world.initialized() || m_world.frame() != m_currentFrame ||
        !isValidFrameInput(buildInput(m_currentFrame + 1)))
        return false;
    if (canAdvance())
        return true;
    ++m_stats.stalls;
    return false;
}

bool RollbackSession::flushPendingRollback()
{
    return m_pendingRollback == 0 || rollbackTo(m_pendingRollback);
}

uint64_t RollbackSession::confirmedFrame() const
{
    uint64_t result = std::numeric_limits<uint64_t>::max();
    for (uint32_t slot = 0; slot < m_slotCount; ++slot)
        result = std::min(result, m_confirmedUpTo[slot]);
    return result == std::numeric_limits<uint64_t>::max() ? 0 : result;
}

uint64_t RollbackSession::hashAt(uint64_t frame) const
{
    if (frame == m_currentFrame)
        return m_world.hash();
    if (!m_history.available(frame, m_currentFrame))
        return 0;
    return m_history.hashAt(frame);
}

bool RollbackSession::copyWorldAt(uint64_t frame, World& out) const
{
    // 纠错前当前世界和历史都可能来自错误预测，统一拒绝导出。读取副本不能替调用方触发重推。
    if (!m_mounted || &out == &m_world || !m_world.initialized() || m_world.frame() != m_currentFrame ||
        m_pendingRollback != 0)
        return false;
    if (frame == m_currentFrame)
    {
        out = m_world.clone();
        return true;
    }
    if (!m_history.available(frame, m_currentFrame))
        return false;
    World retained;
    m_history.restore(frame, retained);
    if (!retained.initialized() || retained.frame() != frame)
        return false;
    out = std::move(retained);
    return true;
}

bool RollbackSession::resync(uint64_t frame, ByteBuffer& snapshot)
{
    if (!m_world.deserialize(snapshot))
    {
        MG_LOG_E("resync snapshot deserialize failed");
        return false;
    }
    // 包头帧号不一致时只告警，后续确认与回滚下界均以实际恢复的世界为准。
    const uint64_t restoredFrame = m_world.frame();
    if (restoredFrame != frame)
        MG_LOG_W("resync frame {} does not match snapshot frame {}", frame, restoredFrame);
    resetHistory(restoredFrame);
    m_mounted = m_world.initialized();
    return true;
}

bool RollbackSession::samePlayerInput(const PlayerInput& a, const PlayerInput& b)
{
    return a.slot == b.slot && a.direction == b.direction && a.held == b.held && a.pressed == b.pressed &&
           a.released == b.released && a.lateSteps == b.lateSteps;
}

FrameInput RollbackSession::buildInput(uint64_t frame) const
{
    FrameInput input;
    input.frame = frame;
    for (uint32_t slot = 0; slot < m_slotCount; ++slot)
    {
        PlayerInput used;
        used.slot = slot;
        const auto it = m_inputs[slot].find(frame);
        if (it != m_inputs[slot].end() && it->second.confirmed)
        {
            used = it->second.input;
        }
        else if (slot == m_localSlot)
        {
            const auto local = m_localInputs.find(frame);
            used = local != m_localInputs.end() ? local->second : unchangedPrediction(m_world, slot);
        }
        else
        {
            used = unchangedPrediction(m_world, slot);
        }
        input.players.push_back(std::move(used));
    }
    const auto sysIt = m_systemCommands.find(frame);
    if (sysIt != m_systemCommands.end())
        input.systemCommands = sysIt->second.commands;
    return input;
}

void RollbackSession::markMisprediction(uint64_t frame)
{
    if (m_pendingRollback == 0 || frame < m_pendingRollback)
        m_pendingRollback = frame;
    ++m_stats.mispredictions;
}

bool RollbackSession::rollbackTo(uint64_t frame)
{
    const uint64_t target = m_currentFrame;
    if (!m_history.available(frame - 1, m_currentFrame))
    {
        MG_LOG_E("rollback target {} beyond snapshot depth (min {})", frame, m_history.minimumFrame());
        return false;
    }
    // 先确认 F-1 可恢复，再撤回从 F 开始尚未交付的事件。重推时保留已交付事件的去重键。
    m_delivery.retractFrom(frame);
    m_history.restore(frame - 1, m_world);
    m_currentFrame    = frame - 1;
    m_pendingRollback = 0;
    ++m_stats.rollbacks;
    const uint64_t resimCount = target - (frame - 1);
    if (resimCount > m_stats.maxDepth)
        m_stats.maxDepth = resimCount;
    for (uint64_t f = frame; f <= target; ++f)
    {
        if (!advanceOneFrame())
            return false;
        ++m_stats.resimFrames;
    }
    return true;
}

bool RollbackSession::advanceOneFrame()
{
    const uint64_t nextFrame = m_currentFrame + 1;
    const FrameInput input = buildInput(nextFrame);
    if (!m_world.initialized() || m_world.frame() != m_currentFrame || !isValidFrameInput(input))
        return false;
    storeSnapshot(m_currentFrame);
    if (!m_world.tick(input))
        return false;
    for (const auto& used : input.players)
    {
        auto& entries = m_inputs[used.slot];
        const auto found = entries.find(nextFrame);
        if (found == entries.end() || !found->second.confirmed)
            entries[nextFrame] = {used, false};
    }
    m_currentFrame = nextFrame;
    // 只在推进成功后淘汰旧输入，并在下一帧清空世界队列前复制表现事件。
    m_history.advanceMinimum(m_currentFrame);
    pruneHistory();
    m_delivery.collect(nextFrame, m_world.ecs().singleton<PresentationEvents>().events);
    return true;
}

void RollbackSession::pruneHistory()
{
    // 回滚到帧 f 需要 f-1 的快照，故输入只需保留快照下界之后的帧。
    for (auto& slot : m_inputs)
        slot.erase(slot.begin(), slot.upper_bound(m_history.minimumFrame()));
    m_localInputs.erase(m_localInputs.begin(), m_localInputs.upper_bound(m_history.minimumFrame()));
    m_systemCommands.erase(m_systemCommands.begin(), m_systemCommands.upper_bound(m_history.minimumFrame()));
}

void RollbackSession::storeSnapshot(uint64_t afterFrame)
{
    if (m_snapshotProbe)
        m_snapshotProbe(m_snapshotProbeContext, true);
    m_history.store(afterFrame, m_world);
    if (m_snapshotProbe)
        m_snapshotProbe(m_snapshotProbeContext, false);
}

void RollbackSession::noteConfirmed(uint32_t slot, uint64_t frame)
{
    if (frame == m_confirmedUpTo[slot] + 1)
    {
        ++m_confirmedUpTo[slot];
        while (true)
        {
            const auto it = m_inputs[slot].find(m_confirmedUpTo[slot] + 1);
            if (it == m_inputs[slot].end() || !it->second.confirmed)
                break;
            ++m_confirmedUpTo[slot];
        }
    }
}

void RollbackSession::resetHistory(uint64_t frame)
{
    m_currentFrame = frame;
    m_localInputs.clear();
    m_systemCommands.clear();
    for (auto& slot : m_inputs)
        slot.clear();
    for (uint32_t slot = 0; slot < m_slotCount; ++slot)
        m_confirmedUpTo[slot] = frame;
    m_pendingRollback = 0;
    storeSnapshot(frame);
    m_history.setMinimumFrame(frame);
    m_delivery.reset();
}
}  // namespace mugen::sim::rollback
