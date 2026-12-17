#include "ui/battle/LocalAutoFightController.h"

#include "mugen/sim/input/InputTypes.h"
#include "mugen/sim/view/AutoFightSkillView.h"
#include "mugen/sim/view/AutoFightView.h"
#include "mugen/sim/view/AutoPortalView.h"
#include "mugen/sim/view/HudView.h"
#include "mugen/sim/view/WorldView.h"

#include <algorithm>
#include <optional>

namespace gameui
{
namespace
{
// 神器槽位（1 起）→ 键；槽位固定为 1、2。
mugen::sim::InputKey artifactKey(int32_t slot)
{
    switch (slot)
    {
    case 1:
        return mugen::sim::InputKey::Artifact1;
    case 2:
        return mugen::sim::InputKey::Artifact2;
    }
    return mugen::sim::InputKey::None;
}

using mugen::Fixed;
using mugen::sim::InputDirection;
using mugen::sim::InputKey;
namespace view = mugen::sim::view;

Fixed magnitude(Fixed value)
{
    return value < Fixed{} ? -value : value;
}

// 每次修正偏差较大的轴，避免一个轴来回跨过门心而另一个轴始终无法接近。
InputDirection portalDirection(const mugen::FixedVec3& delta)
{
    if (magnitude(delta.x) > magnitude(delta.z))
        return delta.x > Fixed{} ? InputDirection::Right : InputDirection::Left;
    if (delta.z != Fixed{})
        return delta.z > Fixed{} ? InputDirection::Up : InputDirection::Down;
    return InputDirection::Neutral;
}

// 两轴都要修正时斜向接近，避免沿单轴追逐移动目标时另一轴一直无法对齐。
InputDirection approach(const view::AutoFightTarget& target, Fixed maxGap, bool alignSkill)
{
    const auto gap   = magnitude(target.delta.x);
    const auto depth = magnitude(target.delta.z);
    const bool moveX = gap > maxGap && gap > target.step;
    const bool moveZ = depth > target.zTolerance || (alignSkill && depth + depth > target.step);
    const bool right = target.delta.x > Fixed{};
    if (moveZ && moveX)
        return target.delta.z > Fixed{} ? (right ? InputDirection::UpRight : InputDirection::UpLeft)
                                        : (right ? InputDirection::DownRight : InputDirection::DownLeft);
    if (moveZ)
        return target.delta.z > Fixed{} ? InputDirection::Up : InputDirection::Down;
    if (moveX)
        return right ? InputDirection::Right : InputDirection::Left;
    return InputDirection::Neutral;
}
}  // namespace

void LocalAutoFightController::reset()
{
    stop();
    m_active = true;
}

void LocalAutoFightController::stop()
{
    m_active           = false;
    m_manualFramesLeft = 0;
    resetRoom();
}

void LocalAutoFightController::resetRoom()
{
    m_target          = {};
    m_artifactEmitted = {};
    m_tactics.reset();
    m_skills.reset();
}

void LocalAutoFightController::observeWorld(const mugen::sim::World& world, mugen::Entity player)
{
    if (!m_active)
        return;

    const auto room = view::readBattleRoom(world, player);
    if (world.setup().mode == mugen::sim::WorldMode::Town || room.failure || room.reviving || room.returnToTown ||
        (room.victory && !room.hasNextRoom) || !view::readTargetBar(world, player).valid)
    {
        stop();
        return;
    }

    const auto map = view::readMapPresentation(world);
    if (m_roomId != room.roomId || m_enteredFrame != map.enteredFrame)
    {
        m_roomId       = room.roomId;
        m_enteredFrame = map.enteredFrame;
        resetRoom();
    }
}

std::optional<mugen::sim::PlayerInput> LocalAutoFightController::sample(
    const mugen::sim::World& world, mugen::Entity player, mugen::sim::InputSampler& sampler)
{
    auto physical = sampler.sample(0);
    if (m_submittedNeutralWhileBlocked)
    {
        // 上帧没有提交按住的键。保留新点按，丢弃跨阻塞的单独松开。
        physical.released &= physical.pressed & ~physical.held;
        physical.pressed |= physical.held;
        m_submittedNeutralWhileBlocked = false;
    }
    if (!m_active)
        return physical;

    observeWorld(world, player);
    if (!m_active)
        return physical;

    const auto room = view::readBattleRoom(world, player);

    mugen::sim::PlayerInput input;
    if (room.paused || view::readBossWarning(world).blocking || room.state == mugen::RoomState::StoryDoing)
    {
        m_skills.interrupt();
        // 反推上次已提交的按住电平，仅在进入阻塞时释放一次。
        input.released = mugen::sim::inputHeldAfter(physical.held, physical.released, physical.pressed);
        m_submittedNeutralWhileBlocked = true;
        return input;
    }
    const bool fighting = !room.victory && (!room.enabled || room.state == mugen::RoomState::Process);
    // 手动接管期间也推进技能计时，但不让自动输入抢占玩家操作。
    if (fighting && !world.setup().pvp)
        m_skills.tick(world, player);
    const bool manual = physical.direction != InputDirection::Neutral || physical.held != InputKey::None ||
                        physical.pressed != InputKey::None || physical.released != InputKey::None;
    if (manual || m_manualFramesLeft > 0)
    {
        if (m_manualFramesLeft == 0)
        {
            // 手动移动后按新位置重新索敌，不恢复接管前的锁定或巡逻点。
            m_target = {};
            m_tactics.reset();
            m_skills.interrupt();
        }
        m_manualFramesLeft = manual ? 30 : m_manualFramesLeft - 1;
        // 手动期间可能经历完整的冷却周期，不能让旧的已发标记一直占住槽位。
        if (m_artifactEmitted[0] || m_artifactEmitted[1])
            chooseArtifact(world, player, false);
        return physical;
    }
    if (fighting)
        return sampleCombat(world, player);

    m_skills.interrupt();
    if (!room.victory)
        return input;
    m_target          = {};
    m_artifactEmitted = {};
    // 已在门内时视图先指向出口，离开后再指回门内。
    if (const auto portal = view::readAutoPortal(world, player))
        input.direction = portalDirection(portal->delta);
    return input;
}

mugen::sim::PlayerInput LocalAutoFightController::sampleCombat(const mugen::sim::World& world, mugen::Entity player)
{
    mugen::sim::PlayerInput input;
    const bool practice = world.setup().pvp;
    const auto target = practice ? view::readAutoFightTarget(world, player, m_target)
                                 : m_tactics.acquire(world, player, m_target);
    if (!target)
    {
        m_skills.interrupt();
        m_target          = {};
        m_artifactEmitted = {};
        if (!practice)
            input.direction = m_tactics.idleDirection(world, player, target);
        return input;
    }
    if (target->entity != m_target || !target->canAttack)
        m_skills.interrupt();
    m_target = target->entity;
    view::AutoFightSkill skill;
    if (target->canAttack)
        skill = practice ? view::readAutoFightSkill(world, player, m_target) : m_skills.choose(world, player, m_target);

    // 每帧重查指令资格，已经开始的合法序列不能被走位或神器打断。
    if (m_skills.inCommand() && (skill.pending || skill.casting || skill.key == InputKey::None))
        m_skills.interrupt();
    const bool inCommand = m_skills.inCommand();
    // 只有短射程技能就绪时，进退使用同一上限，避免进入射程后又退回职业站位。
    const auto gap = magnitude(target->delta.x);
    const auto maxGap = std::min(target->maxGap, skill.approachGap.value_or(target->maxGap));
    if (!inCommand && !skill.pending && gap < target->minGap && target->canRetreat &&
        (practice || (!skill.continuing && gap + target->step <= maxGap)))
    {
        const bool right = target->delta.x == Fixed{} ? target->towardX > 0 : target->delta.x > Fixed{};
        input.direction = right ? InputDirection::Left : InputDirection::Right;
    }
    // 练习对手先调整横向间距，再对齐纵深，站稳前也不消耗神器键。
    else if (practice && gap > target->maxGap)
        input.direction = target->delta.x > Fixed{} ? InputDirection::Right : InputDirection::Left;
    else if (practice && magnitude(target->delta.z) > target->zTolerance)
        input.direction = target->delta.z > Fixed{} ? InputDirection::Up : InputDirection::Down;

    const bool moving = input.direction != InputDirection::Neutral;
    const auto artifact = chooseArtifact(world, player, target->canAttack && !skill.pending && !moving && !inCommand);
    if (skill.pending || moving)
        return input;
    // 施法中普通技能只预约同槽续招，避免连续换招挤掉拉开距离的移动窗口。
    if (skill.casting && !skill.continuing && !artifact)
        return input;
    const auto action = artifact.value_or(skill.key);
    if (action == InputKey::None)
    {
        if (!practice)
        {
            input.direction = approach(*target, maxGap, skill.approachGap.has_value());
            if (input.direction == InputDirection::Neutral)
                input.direction = m_tactics.idleDirection(world, player, target);
        }
    }
    else
    {
        // 转向与点按同帧交给技能，避免后退后单独向前走一步又跌出站位带。
        if (target->delta.x > Fixed{} && target->towardX < 0)
            input.direction = InputDirection::Right;
        else if (target->delta.x < Fixed{} && target->towardX > 0)
            input.direction = InputDirection::Left;
        if (practice || artifact)
        {
            input.pressed  = action;
            input.released = action;
        }
        else
        {
            // 指令起手可能只提交转向，概率失败时由技能策略清除方向。
            m_skills.emit(world, player, m_target, skill, input);
        }
    }
    return input;
}

std::optional<mugen::sim::InputKey> LocalAutoFightController::chooseArtifact(
    const mugen::sim::World& world, mugen::Entity player, bool allowAttack)
{
    // 延迟只是同一次施放的等待期。没有冷却时，不能因为效果到期就再次点按。
    // 选键只取首个（槽位 1 先于 2）未发过键的就绪槽；即使已选中也不提前返回，
    // 否则本次采样里条件断开的后续槽会残留旧标记，之后永远发不出键。
    // 槽位行缺失（组件被移除或行数不足）同样视为条件断开，清零该槽标记。
    const auto rows = view::artifactRows(world, player);
    std::optional<InputKey> selected;
    for (size_t index = 0; index < kArtifactSlotCount; ++index)
    {
        if (index >= rows.size())
        {
            m_artifactEmitted[index] = false;
            continue;
        }
        const auto& row = rows[index];
        if (!row.occupied || row.disabled || !row.skillAiAutoPermitted || row.cdLeft > Fixed{})
        {
            m_artifactEmitted[index] = false;
            continue;
        }
        if (!row.castReady || !allowAttack || selected || m_artifactEmitted[index])
            continue;
        const auto key = artifactKey(row.index);
        if (view::autoFightArtifactInRange(world, player, m_target, key))
        {
            m_artifactEmitted[index] = true;
            selected                 = key;
        }
    }
    return selected;
}

}  // namespace gameui
