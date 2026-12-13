#pragma once

#include "mugen/core/math/Random.h"
#include "mugen/sim/view/AutoFightSkillView.h"
#include "mugen/sim/input/FrameInput.h"
#include <algorithm>
#include <optional>
#include <vector>

namespace gameui
{
// 本地自动战斗技能与指令状态，不写入 World、快照或共享随机流。
class AutoFightSkills
{
    using Facts = mugen::sim::view::AutoFightPlayerFacts;
    using Option = mugen::sim::view::AutoFightSkillOption;
    using Key = mugen::sim::InputKey;
    using Direction = mugen::sim::InputDirection;

public:
    void reset() { *this = AutoFightSkills{}; }
    void interrupt() { m_command.reset(); }
    bool inCommand() const { return m_command.has_value(); }

    // 只在新的逻辑帧确认输入与施放。预约和暂停缓存都可能延迟多帧。
    void tick(const mugen::sim::World& world, mugen::Entity player)
    {
        const auto facts = mugen::sim::view::readAutoFightPlayerFacts(world, player);
        if (!facts || m_frame == facts->frame) return;
        if (!m_frame)
        {
            m_frame = facts->frame;
            return;
        }
        m_frame = facts->frame;
        m_selected.reset();
        m_elapsed += facts->dtMs;
        for (auto& state : m_cooldowns)
            state.check = std::max(mugen::Fixed{}, state.check - facts->dtMs);
        if (m_attempt && facts->frame > m_attempt->frame)
            confirmAttempt(*facts);
        if (m_command && facts->frame > m_command->frame)
            confirmStep(*facts);
    }

    // 只选候选，不初始化或推进冷却，不抽概率。保留所有就绪起手的追击上限。
    mugen::sim::view::AutoFightSkill choose(const mugen::sim::World& world, mugen::Entity player, mugen::Entity target)
    {
        mugen::sim::view::AutoFightSkill result;
        m_selected.reset();
        const auto facts = mugen::sim::view::readAutoFightPlayerFacts(world, player);
        if (!facts) return result;
        result.casting = facts->cast.skill >= 0;
        result.pending = facts->nextSkill >= 0 || facts->bufferedKey != Key::None;
        if (result.pending) return result;
        const auto options = mugen::sim::view::readAutoFightSkillOptions(world, player, target);
        for (const auto& option : options)
        {
            if (!ready(option) || option.probability <= 0) continue;
            if (!result.approachGap || option.maxGap > *result.approachGap)
                result.approachGap = option.maxGap;
            if (!option.inRange || (result.casting && option.command)) continue;
            const bool active = m_command && option.command && m_command->target == target &&
                                m_command->index == option.skillIndex;
            if (!m_selected || active) m_selected = option;
        }
        if (m_command && (!m_selected || !m_selected->command || m_selected->skillIndex != m_command->index ||
                          m_command->target != target))
            interrupt();
        if (m_selected)
        {
            result.key = m_selected->key;
            result.continuing = m_selected->continuing;
        }
        return result;
    }

    // 指令方向必须产生真实变化。已按住同方向时先松开，下一帧再按。
    void emit(const mugen::sim::World& world, mugen::Entity player, mugen::Entity target,
              const mugen::sim::view::AutoFightSkill& skill, mugen::sim::PlayerInput& input)
    {
        if (!m_selected || skill.key != m_selected->key) return;
        const auto facts = mugen::sim::view::readAutoFightPlayerFacts(world, player);
        if (!facts) return;
        const auto& option = *m_selected;
        if (option.command)
        {
            // 背向时先提交控制器给出的转向，下一帧再按实际朝向起手。
            if (!m_command && input.direction != Direction::Neutral) return;
            if (!m_command)
                m_command = CommandState{option.skillIndex, target, facts->towardX};
            auto& command = *m_command;
            const auto& step = option.steps[command.step];
            command.frame = facts->frame;
            command.serial = facts->historySerial;
            command.neutral = false;
            command.key = Key::None;
            if (step.kind == mugen::conf::battle::CommandStepKind::Direction)
            {
                const auto want = direction(step.direction, command.step ? command.facing : facts->towardX);
                command.neutral = facts->direction == want;
                command.direction = command.neutral ? Direction::Neutral : want;
                input.direction = command.direction;
                // 输入系统先记方向再记按键，末方向与终键必须一起提交，避免手动单键补齐。
                if (command.neutral || command.step + 2 != option.steps.size()) return;
            }
            else
            {
                input.direction = command.direction = Direction::Neutral;
                command.key = keyFor(step.key);
                if (command.step + 1 < option.steps.size())
                {
                    input.pressed = input.released = command.key;
                    return;
                }
            }
            interrupt();
        }
        if (attempt(option, *facts, player))
            input.pressed = input.released = option.key;
        else
            input.direction = Direction::Neutral;
    }

private:
    struct Cooldown
    {
        int32_t index;
        mugen::Fixed check;
        int32_t uses;
    };
    struct Attempt
    {
        int32_t index;
        Key key;
        uint64_t frame;
        mugen::sim::view::AutoFightCastFacts prior;
        bool queued;
    };
    struct CommandState
    {
        int32_t index;
        mugen::Entity target;
        int32_t facing;
        size_t step = 0;
        uint64_t frame = 0;
        uint64_t serial = 0;
        uint64_t first = 0;
        uint64_t completed = 0;
        Key key = Key::None;
        Direction direction = Direction::Neutral;
        bool neutral = false;
    };

    // 按记录的首步锁定朝向。按键瞬时完成，持续方向直到松开才开始等待。
    void confirmStep(const Facts& facts)
    {
        auto& command = *m_command;
        if (facts.historySerial <= command.serial || facts.historyFrame != command.frame + 1 ||
            facts.historyKey != command.key || facts.direction != command.direction ||
            facts.historyFloor > (command.first ? command.first : facts.historySerial))
        {
            interrupt();
            return;
        }
        if (!command.neutral)
        {
            if (!command.step)
            {
                command.first = facts.historySerial;
                command.facing = facts.historyFacing;
            }
            ++command.step;
        }
        if (command.key != Key::None || command.neutral)
            command.completed = facts.historyFrame;
        else
            command.completed = 0;
        if (command.completed && facts.frame + 1 - command.completed > facts.commandStepFrames)
            interrupt();
    }

    bool ready(const Option& option) const
    {
        if (option.aiConfigId <= 0) return true;
        if (m_elapsed < mugen::Fixed::fromInt(option.loadCdMs) || option.useCount == 0) return false;
        for (const auto& state : m_cooldowns)
            if (state.index == option.skillIndex)
                return state.check <= mugen::Fixed{} && state.uses != 0;
        return true;
    }

    // 检查间隔属于尝试，次数属于实际起手。百分比抽样使用闭区间 1 到 100。
    bool attempt(const Option& option, const Facts& facts, mugen::Entity player)
    {
        if (option.aiConfigId <= 0) return true;
        auto found = std::find_if(m_cooldowns.begin(), m_cooldowns.end(), [&](const Cooldown& state) {
            return state.index == option.skillIndex;
        });
        if (found == m_cooldowns.end())
        {
            m_cooldowns.push_back({option.skillIndex, {}, option.useCount});
            found = m_cooldowns.end() - 1;
        }
        found->check = mugen::Fixed::fromInt(option.checkCdMs);
        if (option.probability < 100 && !m_seeded)
        {
            m_random.seed(facts.seed ^ (static_cast<uint64_t>(player.value) << 32));
            m_seeded = true;
        }
        if (option.probability < 100 && m_random.randomN(1, 100) > option.probability) return false;
        if (found->uses > 0)
            m_attempt = Attempt{option.skillIndex, option.key, facts.frame, facts.cast, false};
        return true;
    }

    // 同段连发不能只比较配置编号。预约出队、次数消耗或首片段回绕表明新一次起手。
    void confirmAttempt(const Facts& facts)
    {
        auto& attempt = *m_attempt;
        if (facts.nextSkill == attempt.index || facts.bufferedKey == attempt.key)
        {
            attempt.queued = facts.nextSkill == attempt.index;
            attempt.prior = facts.cast;
            return;
        }
        const auto& cast = facts.cast;
        const auto& prior = attempt.prior;
        if (cast.skill == attempt.index && (prior.skill != cast.skill || attempt.queued || cast.charges < prior.charges ||
            (cast.clip == 0 && (prior.clip > 0 || cast.clipMs < prior.clipMs))))
        {
            for (auto& state : m_cooldowns)
                if (state.index == attempt.index && state.uses > 0) --state.uses;
        }
        m_attempt.reset();
    }

    static mugen::sim::InputKey keyFor(mugen::conf::battle::CommandKey key)
    {
        switch (key)
        {
        case mugen::conf::battle::CommandKey::Attack:
            return mugen::sim::InputKey::Attack;
        case mugen::conf::battle::CommandKey::Jump:
            return mugen::sim::InputKey::Jump;
        case mugen::conf::battle::CommandKey::Skill:
            return mugen::sim::InputKey::Skill;
        }
        return mugen::sim::InputKey::None;
    }

    static mugen::sim::InputDirection direction(mugen::conf::battle::CommandDirection step, int32_t facing)
    {
        const bool right = facing >= 0;
        switch (step)
        {
        case mugen::conf::battle::CommandDirection::Up: return mugen::sim::InputDirection::Up;
        case mugen::conf::battle::CommandDirection::Down: return mugen::sim::InputDirection::Down;
        case mugen::conf::battle::CommandDirection::Back: return right ? mugen::sim::InputDirection::Left : mugen::sim::InputDirection::Right;
        case mugen::conf::battle::CommandDirection::Forward: return right ? mugen::sim::InputDirection::Right : mugen::sim::InputDirection::Left;
        case mugen::conf::battle::CommandDirection::UpBack: return right ? mugen::sim::InputDirection::UpLeft : mugen::sim::InputDirection::UpRight;
        case mugen::conf::battle::CommandDirection::UpForward: return right ? mugen::sim::InputDirection::UpRight : mugen::sim::InputDirection::UpLeft;
        case mugen::conf::battle::CommandDirection::DownBack: return right ? mugen::sim::InputDirection::DownLeft : mugen::sim::InputDirection::DownRight;
        case mugen::conf::battle::CommandDirection::DownForward: return right ? mugen::sim::InputDirection::DownRight : mugen::sim::InputDirection::DownLeft;
        }
        return mugen::sim::InputDirection::Neutral;
    }

    std::optional<CommandState> m_command;
    std::optional<mugen::sim::view::AutoFightSkillOption> m_selected;
    std::optional<Attempt> m_attempt;
    std::vector<Cooldown> m_cooldowns;
    std::optional<uint64_t> m_frame;
    mugen::Fixed m_elapsed{};
    mugen::Random m_random;
    bool m_seeded = false;
};
}  // namespace gameui
