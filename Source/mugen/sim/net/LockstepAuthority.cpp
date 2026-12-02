#include "LockstepAuthority.h"

#include "mugen/sim/BattleBootstrap.h"
#include "mugen/core/serialize/BinaryArchive.h"

#include <utility>

namespace mugen::sim::net
{
LockstepAuthority::LockstepAuthority(const WorldSetup& setup)
{
    // 槽位容器先按槽位数建好：即便引导失败，所有按槽位访问的接口也不会越界。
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
    // 过旧来源帧不再参与电平更新或输入质量统计。
    if (frame + kReceivedWindowFrames <= m_lastTickedFrame)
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
    // 过期状态可能尚未在世界中落地；补发边沿仍必须能从当前已应用状态向前执行。
    if (frame <= m_lastTickedFrame && m_lastTickedFrame - frame < kMaxLateCarryFrames)
    {
        InputKeyMask held = m_lastState[slot].held;
        for (const auto& [lateFrame, late] : m_carry[slot])
            if (m_lastTickedFrame - lateFrame < kMaxLateCarryFrames)
                held = inputHeldAfter(held, late.pressed, late.released);
        if (!isValidInputStep({input.direction, input.pressed, input.released}, held))
        {
            MG_LOG_E("submitInput rejected inconsistent carry step frame {} for slot {}", frame, slot);
            return false;
        }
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
    m_lastSubmittedFrame[slot] = frame;
    m_lastSubmittedHeld[slot] = input.held;

    input.slot = slot;
    if (frame > m_lastTickedFrame)
    {
        m_submitted[slot].emplace(frame, std::move(input));
        return true;
    }

    // 迟到：目标帧已被权威 tick（当时按状态不变处理）。
    ++stats.lateInputs;
    const bool hasEdges = input.pressed != InputKey::None || input.released != InputKey::None;
    if (m_lastTickedFrame - frame >= kMaxLateCarryFrames)
    {
        // 过期太久：按下/松开边沿丢弃，方向与按住是电平状态，丢掉会让角色永久停在旧状态，继续并入下一帧。
        m_carry[slot].emplace(frame, unchangedInput(input));
        if (!hasEdges)
            return true;
        ++stats.droppedInputs;
        MG_LOG_D("submitInput dropped stale edges frame {} for slot {} (ticked {})", frame, slot, m_lastTickedFrame);
        return false;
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
    m_lastSubmittedHeld[slot] = InputKey::None;
    PlayerInput idle;
    idle.slot     = slot;
    idle.released = m_lastState[slot].held;
    m_submitted[slot].emplace(m_lastTickedFrame + 1, std::move(idle));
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
        // 边界保证每槽位来源帧严格递增：补发从客户端上次提交的电平开始，缺帧保持该电平，
        // 不可能在已接受的新输入之后插入更早的按放；步骤只能按此前态向前回放，绝不修补边沿。
        PlayerInput used  = unchangedInput(m_lastState[slot]);
        uint64_t usedFrom = m_lastStateFrame[slot];
        auto updateState = [&](uint64_t sourceFrame, const PlayerInput& part) {
            if (sourceFrame >= usedFrom)
            {
                used.direction = part.direction;
                used.held      = part.held;
                usedFrom       = sourceFrame;
            }
        };
        for (const auto& [lateFrame, late] : m_carry[slot])
        {
            updateState(lateFrame, late);
            if (m_lastTickedFrame - lateFrame >= kMaxLateCarryFrames)
                continue;
            const InputStep step{late.direction, late.pressed, late.released};
            if (step.pressed == InputKey::None && step.released == InputKey::None &&
                !used.lateSteps.empty() && used.lateSteps.back() == step)
                continue;
            used.lateSteps.push_back(step);
        }
        m_carry[slot].clear();
        auto& submitted = m_submitted[slot];
        const auto it   = submitted.find(frame);
        if (it != submitted.end())
        {
            updateState(frame, it->second);
            used.pressed = it->second.pressed;
            used.released = it->second.released;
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

    m_world.tick(input);
    m_lastTickedFrame = frame;
    m_lastInput       = std::move(input);

    if (frame % kHashInterval == 0)
    {
        m_hashes[frame] = m_world.hash();
        // 只保留最近 kHashHistoryFrames 帧内的哈希，避免长对局无限增长。
        if (frame > kHashHistoryFrames)
            m_hashes.erase(m_hashes.begin(), m_hashes.upper_bound(frame - kHashHistoryFrames));
    }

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
