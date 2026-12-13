#pragma once

#include "mugen/sim/view/AutoFightView.h"
#include "mugen/sim/input/InputTypes.h"
#include <optional>

namespace gameui
{
// 持有本地自动战斗目标与走位随机状态，不写入模拟世界。
class AutoFightTactics
{
public:
    // 清除锁定、计时、生命基线与独立随机状态。
    void reset()
    {
        m_target = {};
        m_player = {};
        m_roomId = 0;
        m_lastFrame = 0;
        m_recheckFrames = 0;
        m_previousHp = {};
        m_damaged = false;
        m_taunted = false;
        m_alertFrame.reset();
        m_rng = 0;
        m_idleGoal.reset();
        m_reversePatrol = false;
        m_patrolResume = 0;
    }

    // 周期内只记录生命下降，十秒边界才重评；可见嘲讽冻结周期。
    std::optional<mugen::sim::view::AutoFightTarget> acquire(const mugen::sim::World& world, mugen::Entity player,
                                                              mugen::Entity preferred)
    {
        const auto state = mugen::sim::view::readAutoFightState(world, player);
        if (state.waiting)
        {
            reset();
            return std::nullopt;
        }
        const int32_t roomId = state.roomId;
        if (m_player != player || m_roomId != roomId || state.frame < m_lastFrame)
        {
            if (m_player.value)
                preferred = {};
            reset();
            m_player = player;
            m_roomId = roomId;
            m_previousHp = state.hp;
            m_lastFrame = state.frame;
        }
        const auto elapsed = state.frame - m_lastFrame;
        m_lastFrame = state.frame;
        m_damaged = m_damaged || state.hp < m_previousHp;
        m_previousHp = state.hp;
        // 嘲讽生效期间由视图强制选敌，解除当帧不继承强制目标。
        const auto locked = m_taunted ? mugen::Entity{} : (m_target.value ? m_target : preferred);
        auto result = mugen::sim::view::readAutoFightTarget(world, player, locked);
        m_taunted = result && result->taunted;
        if (!result)
        {
            if (m_target.value)
                m_idleGoal.reset();
            m_alertFrame.reset();
            m_target = {};
            m_recheckFrames = 0;
            m_damaged = false;
            return std::nullopt;
        }
        if (!result->taunted)
        {
            constexpr uint64_t period = 10 * 30;
            m_recheckFrames += elapsed;
            if (m_recheckFrames >= period)
            {
                m_recheckFrames %= period;
                if (m_damaged && result->entity == locked)
                    result = mugen::sim::view::readAutoFightTarget(world, player, {});
                m_damaged = false;
            }
        }
        if (m_target != result->entity || !result->canAttack ||
            (m_alertFrame && state.frame > *m_alertFrame + 1))
        {
            m_idleGoal.reset();
            m_alertFrame.reset();
        }
        m_target = result->entity;
        m_reversePatrol = false;
        m_patrolResume = 0;
        return result;
    }

    // 无目标时巡逻，有目标时仅在连续无技能空档内警戒走位。
    mugen::sim::InputDirection idleDirection(const mugen::sim::World& world, mugen::Entity player,
                                              const std::optional<mugen::sim::view::AutoFightTarget>& target)
    {
        if (target)
        {
            if (!target->canAttack || !target->alertMinMs)
                return mugen::sim::InputDirection::Neutral;
            if (!m_alertFrame)
            {
                m_alertStart = m_lastFrame;
                m_alertDelayMs = *target->alertMinMs;
                if (target->alertMaxMs > m_alertDelayMs)
                    m_alertDelayMs += (target->alertMaxMs - m_alertDelayMs) * randomFraction();
            }
            m_alertFrame = m_lastFrame;
            const auto frames = m_lastFrame - m_alertStart;
            if (frames < 30 || mugen::Fixed::fromInt(frames) * mugen::Fixed::fromInt(1000) <
                               m_alertDelayMs * mugen::Fixed::fromInt(30))
                return mugen::sim::InputDirection::Neutral;
        }
        if (!target && m_lastFrame < m_patrolResume)
            return mugen::sim::InputDirection::Neutral;
        const auto previousRng = m_rng;
        const auto randomX = m_idleGoal ? mugen::Fixed{} : randomFraction();
        const auto randomZ = m_idleGoal ? mugen::Fixed{} : randomFraction();
        const auto status = mugen::sim::view::readAutoFightIdleTarget(
            world, player, randomX, randomZ, m_idleGoal, target ? target->entity : mugen::Entity{}, m_reversePatrol);
        if (status.waiting || reached(status.delta, status.step))
        {
            if ((!target && !status.hasEnemy) || status.awaitingSpawn)
                m_rng = previousRng;
            if (status.patrolBlocked)
                turnPatrol();
            m_alertFrame.reset();
            m_idleGoal.reset();
            return mugen::sim::InputDirection::Neutral;
        }
        const auto result = direction(status.delta, status.step);
        if (!mugen::sim::view::autoFightMoveSafe(world, player, result))
        {
            if (!target)
                turnPatrol();
            m_alertFrame.reset();
            m_idleGoal.reset();
            return mugen::sim::InputDirection::Neutral;
        }
        m_idleGoal = status.goal;
        return result;
    }

private:
    // 首次受阻立即折返，两侧都走完后等待一个索敌周期，期间仍逐帧索敌。
    void turnPatrol()
    {
        m_reversePatrol = !m_reversePatrol;
        if (!m_reversePatrol)
            m_patrolResume = m_lastFrame + 10 * 30;
    }

    // 局部 xorshift 状态独立于模拟 RngState。
    uint64_t nextRandom()
    {
        if (m_rng == 0)
            m_rng = 0x9e3779b97f4a7c15ULL ^ (static_cast<uint64_t>(m_player.value) << 17) ^
                    static_cast<uint64_t>(m_roomId);
        m_rng ^= m_rng << 13;
        m_rng ^= m_rng >> 7;
        m_rng ^= m_rng << 17;
        return m_rng;
    }

    mugen::Fixed randomFraction()
    {
        return mugen::Fixed::fromRaw(static_cast<int64_t>(nextRandom() >> (64 - mugen::Fixed::kFracBits)));
    }

    static mugen::Fixed magnitude(mugen::Fixed value) { return value < mugen::Fixed{} ? -value : value; }

    static bool reached(mugen::FixedVec3 delta, mugen::Fixed step)
    {
        return magnitude(delta.x) <= step && magnitude(delta.z) <= step;
    }

    static mugen::sim::InputDirection direction(mugen::FixedVec3 delta, mugen::Fixed step)
    {
        const bool x = magnitude(delta.x) > step;
        const bool z = magnitude(delta.z) > step;
        const bool right = delta.x > mugen::Fixed{};
        const bool up = delta.z > mugen::Fixed{};
        if (x && z)
        {
            if (right)
                return up ? mugen::sim::InputDirection::UpRight : mugen::sim::InputDirection::DownRight;
            return up ? mugen::sim::InputDirection::UpLeft : mugen::sim::InputDirection::DownLeft;
        }
        if (x)
            return right ? mugen::sim::InputDirection::Right : mugen::sim::InputDirection::Left;
        if (z)
            return up ? mugen::sim::InputDirection::Up : mugen::sim::InputDirection::Down;
        return mugen::sim::InputDirection::Neutral;
    }

    mugen::Entity m_player;      // 当前自动操控玩家。
    mugen::Entity m_target;      // 保留的目标实体句柄。
    int32_t m_roomId = 0;        // 目标锁定所属房间。
    uint64_t m_lastFrame = 0;    // 最近一次采样的模拟帧。
    uint64_t m_recheckFrames = 0; // 距离十秒重新评估的有效帧数。
    bool m_damaged = false;      // 本周期内观察到生命下降。
    bool m_taunted = false;      // 上次选敌受到嘲讽强制。
    std::optional<uint64_t> m_alertFrame; // 最近一次连续警戒空档帧。
    uint64_t m_alertStart = 0;   // 本次空档开始帧。
    mugen::Fixed m_alertDelayMs; // 每次警戒只抽取一次延迟。
    mugen::Fixed m_previousHp;   // 最近观察到的生命值，用于发现受伤。
    uint64_t m_rng = 0;          // 与模拟随机流隔离的本地随机状态。
    bool m_reversePatrol = false; // 单侧巡逻偏移是否已折返。
    uint64_t m_patrolResume = 0; // 一轮巡逻结束后的恢复帧。
    std::optional<mugen::FixedVec3> m_idleGoal; // 世界原点也是合法巡逻目标。
};
}  // namespace gameui
