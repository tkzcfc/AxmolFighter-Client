#include "NetBattleSync.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace mugen::sim::net
{

NetBattleSync::NetBattleSync(uint32_t localSlot, uint32_t slotCount, NetBattleSyncConfig config)
    : m_timing(config)
    , m_localSlot(localSlot)
    , m_session(localSlot, slotCount, config.rollbackDepth)
{
}

void NetBattleSync::start(World world, uint64_t startServerTimeMs, uint64_t localNowMs)
{
    m_timing.stageStartTimestamp(startServerTimeMs);
    m_session.setWorld(std::move(world));
    m_authoritativeThrough = m_session.currentFrame();
    m_session.setLocalSlot(m_localSlot);
    m_timing.beginCalibration(localNowMs);
    m_lastSentHashFrame = 0;
    m_hashMatchCount    = 0;
    m_desynced          = false;
    m_desyncFrame       = 0;
    m_desyncLocalHash   = 0;
    m_desyncAuthHash    = 0;
    m_localInputSchedule.reset(m_session.currentFrame(), {});
    m_timing.resetForStart(startServerTimeMs, localNowMs, m_localInputSchedule.scheduledThroughFrame());
}

void NetBattleSync::onServerClock(uint64_t serverFrame, uint64_t serverTimeMs, uint64_t localNowMs)
{
    m_timing.onServerClock(serverFrame, serverTimeMs, localNowMs);
}

void NetBattleSync::onServerFeedback(const ServerInputFeedback& feedback, uint64_t localNowMs)
{
    m_timing.onServerFeedback(feedback, localNowMs, m_localInputSchedule.scheduledThroughFrame());
}

bool NetBattleSync::inputReady(uint64_t localNowMs, uint64_t frame) const
{
    return m_timing.inputReady(localNowMs, frame, m_localInputSchedule.scheduledThroughFrame());
}

uint64_t NetBattleSync::estimatedServerNowMs(uint64_t localNowMs) const
{
    return m_timing.estimatedServerNowMs(localNowMs);
}

uint64_t NetBattleSync::estimatedServerFrame(uint64_t localNowMs) const
{
    return m_timing.estimatedServerFrame(localNowMs);
}

void NetBattleSync::setLocalDelayMode(LocalDelayMode mode, uint32_t forcedFrames)
{
    m_timing.setLocalDelayMode(mode, forcedFrames);
}

uint64_t NetBattleSync::targetFrame(uint64_t localNowMs) const
{
    uint64_t target = estimatedServerFrame(localNowMs) + m_timing.inputLeadFrames();
    // 预测不得超过回滚窗口，提前封顶避免会话 tick 因领先过多而停顿。
    const uint64_t maxPredict = m_session.confirmedFrame() + m_timing.config().rollbackDepth;
    if (target > maxPredict)
        target = maxPredict;
    return target;
}

void NetBattleSync::submitLocalInput(uint64_t frame, std::optional<PlayerInput> input)
{
    m_localInputSchedule.submit(frame, std::move(input), m_localSlot, m_timing.localInputDelayFrames(),
                                m_timing.config().redundantInputFrames, m_session);
}

void NetBattleSync::confirmInput(uint64_t frame, uint32_t slot, PlayerInput input)
{
    m_session.addConfirmedInput(frame, slot, std::move(input));
}

bool NetBattleSync::confirmSystem(uint64_t frame, SystemCommand command)
{
    return m_session.addConfirmedSystem(frame, std::move(command));
}

bool NetBattleSync::confirmAuthoritativeFrame(uint64_t wrapperFrame, const FrameInput& input)
{
    if (wrapperFrame != input.frame || !m_session.addConfirmedFrame(input))
        return false;
    // 缺口不因较晚帧到达、时间推进或窗口淘汰而自动闭合。
    while (m_authoritativeThrough != std::numeric_limits<uint64_t>::max() &&
           m_session.hasCompleteFrame(m_authoritativeThrough + 1))
        ++m_authoritativeThrough;
    return true;
}

bool NetBattleSync::copyAuthoritativeWorldAt(uint64_t frame, World& out) const
{
    return frame <= m_authoritativeThrough && m_session.copyWorldAt(frame, out);
}

bool NetBattleSync::reportHashCheck(uint64_t frame, uint64_t authHash)
{
    const uint64_t mine = m_session.hashAt(frame);
    if (mine == 0)
        return false;  // 快照已被覆盖，无法对账。
    if (mine == authHash)
    {
        ++m_hashMatchCount;
        return false;
    }
    m_desynced        = true;
    m_desyncFrame     = frame;
    m_desyncLocalHash = mine;
    m_desyncAuthHash  = authHash;
    return true;
}

void NetBattleSync::collectClientHashes(std::vector<std::pair<uint64_t, uint64_t>>& out)
{
    const uint64_t confirmed = m_session.confirmedFrame();
    const uint64_t first = (m_lastSentHashFrame / m_timing.config().hashInterval + 1) * m_timing.config().hashInterval;
    for (uint64_t frame = first; frame <= confirmed; frame += m_timing.config().hashInterval)
    {
        const uint64_t hash = m_session.hashAt(frame);
        if (hash != 0)
            out.emplace_back(frame, hash);
        m_lastSentHashFrame = frame;
    }
}

void NetBattleSync::collectPendingInputs(std::vector<std::pair<uint64_t, PlayerInput>>& out)
{
    m_localInputSchedule.collectPendingInputs(m_session.confirmedFrame(), out);
}

bool NetBattleSync::resync(uint64_t frame, ByteBuffer& snapshot, InputSampler& sampler)
{
    if (!m_session.resync(frame, snapshot))
        return false;
    m_authoritativeThrough = m_session.currentFrame();
    // 对账或重连都以快照为新基线；服务端同时重建提交链，旧输入不再重发或预测。
    PlayerInput baseline;
    baseline.slot = m_localSlot;
    const auto& ecs = m_session.world().ecs();
    const Entity entity = ecs.singleton<PlayerSlots>().entities.at(m_localSlot);
    const auto& state = ecs.get<PlayerInputStateComponent>(entity);
    baseline.direction = state.direction;
    baseline.held = state.held;
    m_localInputSchedule.reset(m_session.currentFrame(), std::move(baseline));
    sampler.resetBaseline(state.direction, state.held);
    return true;
}

void NetBattleSync::resetClock(uint64_t serverTimeMs, uint64_t localNowMs)
{
    m_timing.resetClock(serverTimeMs, localNowMs, m_localInputSchedule.scheduledThroughFrame());
}

uint64_t NetBattleSync::aheadFrames() const
{
    const uint64_t current   = m_session.currentFrame();
    const uint64_t confirmed = m_session.confirmedFrame();
    return current > confirmed ? current - confirmed : 0;
}

}  // namespace mugen::sim::net
