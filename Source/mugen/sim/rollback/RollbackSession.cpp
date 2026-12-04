#include "RollbackSession.h"

#include "mugen/core/serialize/Hash.h"

#include <algorithm>

namespace mugen::sim::rollback
{
namespace
{
// 已表现事件键环的“未占用”哨兵帧号。
constexpr uint64_t kNoFrame = std::numeric_limits<uint64_t>::max();

// 槽位当前的按键状态（世界停在上一帧末），作为缺失输入的“状态不变”预测。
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
    : m_localSlot(localSlot), m_slotCount(slotCount), m_depth(depth)
{
    if (m_depth == 0)
        m_depth = kDefaultRollbackDepth;
    if (m_slotCount == 0)
        m_slotCount = 1;
    m_snapshots.resize(m_depth);
    m_inputs.resize(m_slotCount);
    m_confirmedUpTo.assign(m_slotCount, 0);
    m_presentedKeys.resize(m_depth);
    m_presentedKeyFrame.assign(m_depth, kNoFrame);
}

void RollbackSession::setWorld(World world)
{
    m_world        = std::move(world);
    m_currentFrame = m_world.frame();
    m_minSnapshotFrame = 0;
    storeSnapshot(0);
    m_localInputs.clear();
    m_systemCommands.clear();
    for (auto& slot : m_inputs)
        slot.clear();
    for (uint32_t slot = 0; slot < m_slotCount; ++slot)
        m_confirmedUpTo[slot] = 0;
    m_pendingRollback = 0;
    m_stats           = {};
    for (auto& keys : m_presentedKeys)
        keys.clear();
    for (auto& frame : m_presentedKeyFrame)
        frame = kNoFrame;
    m_eventsToPresent.clear();
}

void RollbackSession::addLocalInput(uint64_t frame, PlayerInput input)
{
    input.slot = m_localSlot;
    m_localInputs[frame] = std::move(input);
}

void RollbackSession::addConfirmedInput(uint64_t frame, uint32_t slot, PlayerInput input)
{
    if (frame == 0 || slot >= m_slotCount)
    {
        MG_LOG_E("addConfirmedInput out of range: slot {} frame {}", slot, frame);
        MG_ASSERT(frame != 0 && slot < m_slotCount);
        return;
    }
    // 已落出回滚窗口的确认输入既不可能被回滚到也无需记录（其效果已包含在快照 / 已丢弃的历史里）。
    if (frame <= m_minSnapshotFrame)
        return;
    input.slot = slot;
    auto& entry = m_inputs[slot][frame];
    if (entry.confirmed)
    {
        if (!samePlayerInput(entry.input, input))
            MG_LOG_E("conflicting confirmed inputs for slot {} frame {}", slot, frame);
        return;
    }
    // 该帧已用预测输入模拟过且与确认不一致时，记录错误预测并回滚。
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

void RollbackSession::addConfirmedSystem(uint64_t frame, SystemCommand command)
{
    if (frame == 0)
    {
        MG_LOG_E("addConfirmedSystem frame must be positive");
        MG_ASSERT(frame != 0);
        return;
    }
    if (frame <= m_minSnapshotFrame)
        return;
    auto& commands     = m_systemCommands[frame];
    const uint64_t key = hashCanonical(command);
    for (const auto& existing : commands)
        if (hashCanonical(existing) == key)
            return;
    commands.push_back(std::move(command));
    if (frame <= m_currentFrame)
        markMisprediction(frame);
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
    if (!canAdvance())
        return false;
    advanceOneFrame();
    return true;
}

bool RollbackSession::canAdvance()
{
    const uint64_t nextFrame = m_currentFrame + 1;
    // 已确认帧可能领先于当前帧（启动阻塞或卡顿后追帧），此时没有预测领先，不得做无符号减法。
    const uint64_t confirmed = confirmedFrame();
    if (nextFrame > confirmed && nextFrame - confirmed > m_depth)
    {
        ++m_stats.stalls;
        return false;
    }
    return true;
}

void RollbackSession::flushPendingRollback()
{
    if (m_pendingRollback != 0)
        rollbackTo(m_pendingRollback);
}

uint64_t RollbackSession::confirmedFrame() const
{
    uint64_t result = std::numeric_limits<uint64_t>::max();
    for (uint32_t slot = 0; slot < m_slotCount; ++slot)
        result = std::min(result, m_confirmedUpTo[slot]);
    return result == std::numeric_limits<uint64_t>::max() ? 0 : result;
}

bool RollbackSession::checkHash(uint64_t frame, uint64_t expected) const
{
    if (frame != m_currentFrame)
        MG_LOG_W("checkHash frame {} does not match current frame {}", frame, m_currentFrame);
    return m_world.hash() != expected;
}

uint64_t RollbackSession::hashAt(uint64_t frame) const
{
    if (frame == m_currentFrame)
        return m_world.hash();
    if (!hasSnapshot(frame))
        return 0;
    return m_snapshots[snapshotIndex(frame)].hash();
}

bool RollbackSession::resync(uint64_t frame, ByteBuffer& snapshot)
{
    if (!m_world.deserialize(snapshot))
    {
        MG_LOG_E("resync snapshot deserialize failed");
        return false;
    }
    const uint64_t restoredFrame = m_world.frame();
    if (restoredFrame != frame)
        MG_LOG_W("resync frame {} does not match snapshot frame {}", frame, restoredFrame);
    resetHistory(restoredFrame);
    return true;
}

bool RollbackSession::samePlayerInput(const PlayerInput& a, const PlayerInput& b)
{
    return a.slot == b.slot && a.direction == b.direction && a.held == b.held && a.pressed == b.pressed &&
           a.released == b.released && a.lateSteps == b.lateSteps;
}

FrameInput RollbackSession::buildInput(uint64_t frame)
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
            // 远端槽位预测：状态不变，不复制边沿，避免重复触发按下（如攻击按键）。
            used = unchangedPrediction(m_world, slot);
        }
        if (it == m_inputs[slot].end() || !it->second.confirmed)
            m_inputs[slot][frame] = {used, false};
        input.players.push_back(std::move(used));
    }
    const auto sysIt = m_systemCommands.find(frame);
    if (sysIt != m_systemCommands.end())
        input.systemCommands = sysIt->second;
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
    if (!hasSnapshot(frame - 1))
    {
        MG_LOG_E("rollback target {} beyond snapshot depth (min {})", frame, m_minSnapshotFrame);
        return false;
    }
    // 仅撤回尚未交付的旧分支事件及其键；同帧已交付事件的键必须保留。
    std::erase_if(m_eventsToPresent, [&](const PresentationEvent& event) {
        if (event.frame < frame)
            return false;
        const uint32_t index = snapshotIndex(event.frame);
        if (m_presentedKeyFrame[index] == event.frame)
            m_presentedKeys[index].erase(eventKey(event));
        return true;
    });
    m_world           = m_snapshots[snapshotIndex(frame - 1)];
    m_currentFrame    = frame - 1;
    m_pendingRollback = 0;
    ++m_stats.rollbacks;
    const uint64_t resimCount = target - (frame - 1);
    if (resimCount > m_stats.maxDepth)
        m_stats.maxDepth = resimCount;
    for (uint64_t f = frame; f <= target; ++f)
    {
        advanceOneFrame();
        ++m_stats.resimFrames;
    }
    return true;
}

void RollbackSession::advanceOneFrame()
{
    const uint64_t nextFrame = m_currentFrame + 1;
    storeSnapshot(m_currentFrame);
    const FrameInput input = buildInput(nextFrame);
    m_world.tick(input);
    m_currentFrame = nextFrame;
    // 环形快照覆盖的最早帧号，受快照深度与最近一次复位点共同约束（不复位点之后不得回退）。
    const uint64_t ringMin = m_currentFrame >= m_depth ? m_currentFrame - m_depth : 0;
    m_minSnapshotFrame     = std::max(m_minSnapshotFrame, ringMin);
    pruneHistory();
    collectEvents(nextFrame);
}

void RollbackSession::pruneHistory()
{
    // 回滚到帧 f 需要 f-1 的快照，故输入只需保留 m_minSnapshotFrame 之后的帧。
    for (auto& slot : m_inputs)
        slot.erase(slot.begin(), slot.upper_bound(m_minSnapshotFrame));
    m_localInputs.erase(m_localInputs.begin(), m_localInputs.upper_bound(m_minSnapshotFrame));
    m_systemCommands.erase(m_systemCommands.begin(), m_systemCommands.upper_bound(m_minSnapshotFrame));
}

void RollbackSession::storeSnapshot(uint64_t afterFrame)
{
    if (m_snapshotProbe)
        m_snapshotProbe(m_snapshotProbeContext, true);
    m_snapshots[snapshotIndex(afterFrame)] = m_world.clone();
    if (m_snapshotProbe)
        m_snapshotProbe(m_snapshotProbeContext, false);
}

bool RollbackSession::hasSnapshot(uint64_t afterFrame) const
{
    return afterFrame < m_currentFrame && afterFrame >= m_minSnapshotFrame;
}

void RollbackSession::collectEvents(uint64_t frame)
{
    auto& keys = m_presentedKeys[snapshotIndex(frame)];
    if (m_presentedKeyFrame[snapshotIndex(frame)] != frame)
    {
        keys.clear();
        m_presentedKeyFrame[snapshotIndex(frame)] = frame;
    }
    for (const auto& event : m_world.ecs().singleton<PresentationEvents>().events)
        if (keys.insert(eventKey(event)).second)
            m_eventsToPresent.push_back(event);
}

uint64_t RollbackSession::eventKey(const PresentationEvent& event)
{
    ByteBuffer buffer;
    BinaryWriter writer(buffer);
    writer.write(event.frame);
    writer.write(event.entity);
    writer.write(event.ordinal);
    writer.write(hashCanonical(event.payload));
    writer.finish();
    return xxh64(buffer.data(), buffer.len());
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
    m_minSnapshotFrame                = frame;
    for (auto& keys : m_presentedKeys)
        keys.clear();
    for (auto& f : m_presentedKeyFrame)
        f = kNoFrame;
    m_eventsToPresent.clear();
}
}  // namespace mugen::sim::rollback
