#include "TownNpcApproach.h"

#include <utility>

namespace gameui
{
namespace
{
using mugen::Fixed;
using mugen::sim::InputDirection;

// 以完成的 30Hz 帧计时，避免 1/30 的定点截断把边界推迟一帧。
constexpr uint64_t kRestartFrames = 3;
constexpr uint64_t kSettleFrames  = 15;
// 碰壁不应保持自动输入；总上限也覆盖外部反复推移等持续无效移动。
constexpr uint64_t kStallFrames       = 30;
constexpr uint64_t kMaxApproachFrames = 30 * 60;
constexpr Fixed kDirectDistance       = Fixed::fromInt(600);
constexpr Fixed kRouteDepth           = Fixed::fromInt(150);
constexpr Fixed kMaxOffset            = Fixed::fromInt(5);

Fixed absFixed(Fixed value)
{
    return value < Fixed{} ? -value : value;
}

// 单轴剩余位移小于一次实际轴向步长时停止该轴，防止八方向输入反复越过路径点。
int axisDirection(Fixed remaining, Fixed maxStep)
{
    if (absFixed(remaining) <= maxStep)
        return 0;
    return remaining > Fixed{} ? 1 : -1;
}

InputDirection directionOf(int x, int z)
{
    if (x > 0)
        return z > 0 ? InputDirection::UpRight : z < 0 ? InputDirection::DownRight : InputDirection::Right;
    if (x < 0)
        return z > 0 ? InputDirection::UpLeft : z < 0 ? InputDirection::DownLeft : InputDirection::Left;
    return z > 0 ? InputDirection::Up : z < 0 ? InputDirection::Down : InputDirection::Neutral;
}
}  // namespace

bool TownNpcApproach::start(const TownNpcApproachStart& request)
{
    cancel();
    if (request.target.presenterGeneration == 0 || request.target.npcId <= 0 || request.offset.x < -kMaxOffset ||
        request.offset.x > kMaxOffset || request.offset.z < -kMaxOffset || request.offset.z > kMaxOffset)
        return false;

    m_selected          = request.target;
    m_phase             = TownNpcApproachPhase::RestartDelay;
    m_phaseFrame        = request.logicFrame;
    m_lastFrame         = request.logicFrame;
    m_lastProgressFrame = request.logicFrame;
    m_lastHeroPosition  = request.heroPosition;

    const TownGroundPoint target{request.authoredPosition.x + request.offset.x,
                                 request.authoredPosition.z + request.offset.z};
    if (absFixed(target.x - request.heroPosition.x) <= kDirectDistance)
    {
        m_waypoints[0]  = target;
        m_waypointCount = 1;
    }
    else
    {
        const Fixed sign = Fixed::fromInt(target.x > request.heroPosition.x ? 1 : -1);
        m_waypoints[0]   = {request.heroPosition.x + sign, kRouteDepth};
        m_waypoints[1]   = {target.x - sign * kDirectDistance, kRouteDepth};
        m_waypoints[2]   = target;
        m_waypointCount  = 3;
    }
    return true;
}

void TownNpcApproach::cancel()
{
    m_phase         = TownNpcApproachPhase::Idle;
    m_selected      = std::nullopt;
    m_waypointCount = 0;
    m_waypointIndex = 0;
    m_readyPending  = false;
    queueMove(InputDirection::Neutral);
}

bool TownNpcApproach::active() const
{
    return m_phase != TownNpcApproachPhase::Idle && m_phase != TownNpcApproachPhase::Unreached;
}

bool TownNpcApproach::inputLocked() const
{
    return m_phase == TownNpcApproachPhase::Settling || m_phase == TownNpcApproachPhase::Ready;
}

void TownNpcApproach::update(const TownNpcApproachStep& step)
{
    if (!active() || step.logicFrame < m_lastFrame)
        return;
    if (step.resolvedTarget != m_selected)
    {
        cancel();
        return;
    }

    const bool newFrame = step.logicFrame > m_lastFrame;
    m_lastFrame        = step.logicFrame;
    if ((m_phase == TownNpcApproachPhase::RestartDelay || m_phase == TownNpcApproachPhase::Approaching) &&
        step.contact == m_selected)
    {
        m_phase        = TownNpcApproachPhase::Settling;
        m_phaseFrame   = step.logicFrame;
        m_readyPending = false;
        queueMove(InputDirection::Neutral);
        return;
    }

    if (m_phase == TownNpcApproachPhase::Settling)
    {
        if (step.logicFrame - m_phaseFrame >= kSettleFrames)
        {
            m_phase        = TownNpcApproachPhase::Ready;
            m_readyPending = true;
            queueMove(InputDirection::Neutral);
        }
        return;
    }
    if (m_phase == TownNpcApproachPhase::Ready || !newFrame)
        return;

    if (m_phase == TownNpcApproachPhase::RestartDelay)
    {
        if (step.logicFrame - m_phaseFrame < kRestartFrames)
            return;
        m_phase             = TownNpcApproachPhase::Approaching;
        m_phaseFrame        = step.logicFrame;
        m_lastProgressFrame = step.logicFrame;
        m_lastHeroPosition  = step.heroPosition;
    }
    if (step.maxLogicStep.x <= Fixed{} || step.maxLogicStep.z <= Fixed{})
    {
        markUnreached();
        return;
    }
    if (step.heroPosition != m_lastHeroPosition)
    {
        m_lastHeroPosition  = step.heroPosition;
        m_lastProgressFrame = step.logicFrame;
    }
    if (step.logicFrame - m_lastProgressFrame >= kStallFrames ||
        step.logicFrame - m_phaseFrame >= kMaxApproachFrames)
    {
        markUnreached();
        return;
    }
    steer(step);
}

void TownNpcApproach::steer(const TownNpcApproachStep& step)
{
    while (m_waypointIndex < m_waypointCount)
    {
        const auto& waypoint = m_waypoints[m_waypointIndex];
        const int x          = axisDirection(waypoint.x - step.heroPosition.x, step.maxLogicStep.x);
        const int z          = axisDirection(waypoint.z - step.heroPosition.z, step.maxLogicStep.z);
        if (x != 0 || z != 0)
        {
            queueMove(directionOf(x, z));
            return;
        }
        ++m_waypointIndex;
    }
    // 路线耗尽只说明普通输入无法继续接近；真正就绪必须先收到目标接触事实。
    markUnreached();
}

void TownNpcApproach::markUnreached()
{
    m_phase        = TownNpcApproachPhase::Unreached;
    m_readyPending = false;
    queueMove(InputDirection::Neutral);
}

void TownNpcApproach::queueMove(InputDirection direction)
{
    if (direction != InputDirection::Neutral && m_moveIntent == InputDirection::Neutral)
        return;
    m_moveIntent = direction;
}

std::optional<InputDirection> TownNpcApproach::takeMoveIntent()
{
    return std::exchange(m_moveIntent, std::nullopt);
}

std::optional<TownNpcIdentity> TownNpcApproach::takeReady()
{
    if (!m_readyPending)
        return std::nullopt;
    m_readyPending = false;
    return m_selected;
}

}  // namespace gameui
