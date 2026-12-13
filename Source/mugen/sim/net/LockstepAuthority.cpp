#include "LockstepAuthority.h"

#include "mugen/sim/BattleBootstrap.h"
#include "mugen/core/serialize/BinaryArchive.h"

#include <utility>

namespace mugen::sim::net
{
LockstepAuthority::LockstepAuthority(const WorldSetup& setup)
{
    // 槽位编号用作数组下标，调用方须保证从零开始连续分配。
    m_slotCount = static_cast<uint32_t>(setup.players.size());
    m_submitted.resize(m_slotCount);
    m_lastSubmittedFrame.assign(m_slotCount, 0);
    m_lastSubmittedHeld.assign(m_slotCount, InputKey::None);
    m_carry.resize(m_slotCount);
    m_lastState.resize(m_slotCount);
    m_lastStateFrame.assign(m_slotCount, 0);
    for (uint32_t slot = 0; slot < m_slotCount; ++slot)
        m_lastState[slot].slot = slot;
    m_stats.resize(m_slotCount);
    const auto heroes = bootstrapBattle(m_world, setup);
    m_bootstrapped    = !heroes.empty();
    if (!m_bootstrapped)
        MG_LOG_E("LockstepAuthority failed to bootstrap battle room {}", setup.roomId);
    m_lastTickedFrame = m_world.frame();
}

bool LockstepAuthority::needsInput(uint32_t slot, uint64_t frame) const
{
    if (slot >= m_slotCount || frame == 0)
        return false;
    if (frame > m_lastTickedFrame + kMaxInputLead)
        return false;
    return frame > m_lastSubmittedFrame[slot];
}

bool LockstepAuthority::submitInput(uint32_t slot, uint64_t frame, PlayerInput input)
{
    if (slot >= m_slotCount)
    {
        MG_LOG_E("submitInput slot out of range: {}", slot);
        return false;
    }
    if (frame <= m_lastSubmittedFrame[slot])
    {
        MG_LOG_E("submitInput rejected non-monotonic frame {} for slot {} (last accepted {})", frame, slot,
                 m_lastSubmittedFrame[slot]);
        return false;
    }
    if (!isValidPlayerInput(input, m_lastSubmittedHeld[slot]) || !input.lateSteps.empty())
    {
        MG_LOG_E("submitInput rejected invalid input frame {} for slot {}", frame, slot);
        return false;
    }
    if (!needsInput(slot, frame))
    {
        MG_LOG_D("submitInput rejected frame {} for slot {} (ticked {})", frame, slot, m_lastTickedFrame);
        return false;
    }
    // 提交链独立于世界消费进度；同批次的过期按下和后续松开都必须推进客户端基线。
    m_lastSubmittedFrame[slot] = frame;
    m_lastSubmittedHeld[slot] = input.held;
    input.slot = slot;
    if (frame <= m_lastTickedFrame && m_lastTickedFrame - frame >= kReceivedWindowFrames)
    {
        // 窗口外不计输入质量，但仍接续提交链并保留最新电平。
        m_carry[slot].emplace(frame, unchangedInput(input));
        return true;
    }

    // 富余帧数：输入还能领先被消费帧多少帧，0 刚好赶上，负数迟到。
    const int64_t slack = static_cast<int64_t>(frame) - static_cast<int64_t>(m_lastTickedFrame) - 1;
    auto& stats = m_stats[slot];
    if (stats.windowSamples == 0 || slack < stats.windowMinSlack)
    {
        stats.windowMinSlack = slack;
        stats.windowMinFrame = frame;
    }
    ++stats.windowSamples;
    if (frame > m_lastTickedFrame)
    {
        m_submitted[slot].emplace(frame, std::move(input));
        return true;
    }

    // 权威世界不回滚。迟到输入只能并入下一帧，达到补发上限时只保留最终状态。
    ++stats.lateInputs;
    const bool hasEdges = input.pressed != InputKey::None || input.released != InputKey::None;
    if (m_lastTickedFrame - frame >= kMaxLateCarryFrames)
    {
        // 即使松开边沿过期，按住状态也要更新，否则角色会继续执行先前的操作。
        m_carry[slot].emplace(frame, unchangedInput(input));
        if (!hasEdges)
            return true;
        ++stats.droppedInputs;
        MG_LOG_D("submitInput dropped stale edges frame {} for slot {} (ticked {})", frame, slot, m_lastTickedFrame);
        return true;
    }
    if (hasEdges)
        ++stats.carriedInputs;
    m_carry[slot].emplace(frame, std::move(input));
    MG_LOG_D("submitInput carried late input frame {} for slot {} (ticked {})", frame, slot, m_lastTickedFrame);
    return true;
}

void LockstepAuthority::resetSlackWindow(uint32_t slot)
{
    auto& stats = m_stats[slot];
    stats.windowMinSlack = 0;
    stats.windowMinFrame = 0;
    stats.windowSamples  = 0;
}

bool LockstepAuthority::submitSystem(uint64_t frame, SystemCommand command)
{
    if (!isValidSystemCommand(command))
        return false;
    if (frame <= m_lastTickedFrame)
    {
        MG_LOG_D("submitSystem late frame {} (ticked {})", frame, m_lastTickedFrame);
        return false;
    }
    if (frame > m_lastTickedFrame + kMaxInputLead)
    {
        MG_LOG_D("submitSystem frame {} too far ahead (ticked {})", frame, m_lastTickedFrame);
        return false;
    }
    m_systemCommands[frame].push_back(std::move(command));
    return true;
}

void LockstepAuthority::releaseSlot(uint32_t slot)
{
    if (slot >= m_slotCount)
    {
        MG_LOG_E("releaseSlot slot out of range: {}", slot);
        return;
    }
    m_submitted[slot].clear();
    m_carry[slot].clear();
    m_lastSubmittedFrame[slot] = m_lastTickedFrame;
    m_lastSubmittedHeld[slot] = InputKey::None;
    PlayerInput idle;
    idle.slot     = slot;
    idle.released = m_lastState[slot].held;
    m_submitted[slot].emplace(m_lastTickedFrame + 1, std::move(idle));
}

void LockstepAuthority::rebaseSlot(uint32_t slot)
{
    if (slot >= m_slotCount)
    {
        MG_LOG_E("rebaseSlot slot out of range: {}", slot);
        return;
    }
    const auto entity = m_world.ecs().singleton<PlayerSlots>().entities.at(slot);
    const auto& state = m_world.ecs().get<PlayerInputStateComponent>(entity);
    m_submitted[slot].clear();
    m_carry[slot].clear();
    m_lastSubmittedFrame[slot] = m_lastTickedFrame;
    m_lastSubmittedHeld[slot] = state.held;
    m_lastState[slot] = {};
    m_lastState[slot].slot = slot;
    m_lastState[slot].direction = state.direction;
    m_lastState[slot].held = state.held;
    m_lastStateFrame[slot] = m_lastTickedFrame;
}

const FrameInput& LockstepAuthority::step()
{
    MG_ASSERT(m_bootstrapped && "LockstepAuthority stepped without a bootstrapped world");
    const uint64_t frame = m_lastTickedFrame + 1;
    advanceOneFrame(frame);
    return m_lastInput;
}

void LockstepAuthority::advanceOneFrame(uint64_t frame)
{
    FrameInput input;
    input.frame = frame;
    for (uint32_t slot = 0; slot < m_slotCount; ++slot)
    {
        // 客户端提交链可包含已丢边沿的状态；步骤只能从真正进入世界的前态回放。
        PlayerInput used  = unchangedInput(m_lastState[slot]);
        InputKeyMask replayHeld = used.held;
        InputDirection replayDirection = used.direction;
        uint64_t usedFrom = m_lastStateFrame[slot];
        auto updateState = [&](uint64_t sourceFrame, const PlayerInput& part) {
            if (sourceFrame >= usedFrom)
            {
                used.direction = part.direction;
                used.held      = part.held;
                usedFrom       = sourceFrame;
            }
        };
        // 最终方向和按住状态按来源帧更新，边沿则从已执行的状态依次重放。两者可能因过期而不同。
        for (const auto& [lateFrame, late] : m_carry[slot])
        {
            updateState(lateFrame, late);
            if (m_lastTickedFrame - lateFrame >= kMaxLateCarryFrames)
                continue;
            const InputStep step{late.direction, late.pressed, late.released};
            if (!isValidPlayerInput(late, replayHeld))
            {
                // 先前过期边沿未执行：此步降为电平更新，不能阻断后续客户端提交。
                if (step.pressed != InputKey::None || step.released != InputKey::None)
                {
                    --m_stats[slot].carriedInputs;
                    ++m_stats[slot].droppedInputs;
                }
                continue;
            }
            if (step.pressed == InputKey::None && step.released == InputKey::None &&
                step.direction == replayDirection)
                continue;
            used.lateSteps.push_back(step);
            replayHeld = inputHeldAfter(replayHeld, step.pressed, step.released);
            replayDirection = step.direction;
        }
        m_carry[slot].clear();
        auto& submitted = m_submitted[slot];
        const auto it   = submitted.find(frame);
        if (it != submitted.end())
        {
            updateState(frame, it->second);
            if (isValidPlayerInput(it->second, replayHeld))
            {
                used.pressed = it->second.pressed;
                used.released = it->second.released;
            }
            else if (it->second.pressed != InputKey::None || it->second.released != InputKey::None)
                ++m_stats[slot].droppedInputs;
        }
        submitted.erase(submitted.begin(), submitted.upper_bound(frame));
        used.slot              = slot;
        m_lastState[slot]      = unchangedInput(used);
        m_lastStateFrame[slot] = usedFrom;
        input.players.push_back(std::move(used));
    }
    const auto sysIt = m_systemCommands.find(frame);
    if (sysIt != m_systemCommands.end())
    {
        input.systemCommands = std::move(sysIt->second);
        m_systemCommands.erase(sysIt);
    }

    // 所有公开输入入口已校验，组帧必须保持可执行不变量。
    const bool advanced = m_world.tick(input);
    MG_ASSERT(advanced && "Authority assembled an invalid frame");
    (void)advanced;
    m_lastTickedFrame = frame;
    m_lastInput       = std::move(input);

    if (frame % kHashInterval == 0)
    {
        m_hashes[frame] = m_world.hash();
        // 只保留最近 kHashHistoryFrames 帧内的哈希，避免长对局无限增长。
        if (frame > kHashHistoryFrames)
            m_hashes.erase(m_hashes.begin(), m_hashes.upper_bound(frame - kHashHistoryFrames));
    }

    // 本帧的结算事件在下次推进时会清空，先保存权威胜方和结束原因。
    if (!m_outcome)
        for (const auto& event : m_world.ecs().singleton<PresentationEvents>().events)
            if (const auto* end = std::get_if<PvpRoundEnd>(&event.payload))
                m_outcome = BattleOutcome{end->winnerCamp, end->reason};
}

uint64_t LockstepAuthority::hashAt(uint64_t frame) const
{
    if (frame == m_lastTickedFrame)
        return m_world.hash();
    const auto it = m_hashes.find(frame);
    return it == m_hashes.end() ? 0 : it->second;
}

uint64_t LockstepAuthority::recordedHashAt(uint64_t frame) const
{
    const auto it = m_hashes.find(frame);
    return it == m_hashes.end() ? 0 : it->second;
}

void LockstepAuthority::serializeWorld(std::string& out) const
{
    ByteBuffer buffer;
    m_world.serialize(buffer);
    out.assign(reinterpret_cast<const char*>(buffer.data()), buffer.len());
}
}  // namespace mugen::sim::net
