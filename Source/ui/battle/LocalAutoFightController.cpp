#include "ui/battle/LocalAutoFightController.h"

#include "mugen/sim/input/InputTypes.h"
#include "mugen/sim/view/HudView.h"
#include "mugen/sim/view/WorldView.h"

#include <limits>
#include <optional>
#include <vector>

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

// 收集观察者视角全部敌对可视角色（含召唤物）；敌对判断与移动选向共用，避免重复筛选循环。
void collectHostileRoles(const mugen::sim::World& world, mugen::Entity viewer,
                          std::vector<mugen::sim::VisualEntityView>& out)
{
    std::vector<mugen::sim::VisualEntityView> entities;
    mugen::sim::view::collectVisualEntities(world, entities, viewer);
    for (const auto& entity : entities)
        if (entity.kind == mugen::sim::VisualEntityKind::Role && entity.hostileToViewer.value_or(false))
            out.push_back(entity);
}
}  // namespace

void LocalAutoFightController::reset()
{
    m_active          = true;
    m_syntheticHeld   = mugen::sim::InputKey::None;
    m_artifactEmitted = {};
}

void LocalAutoFightController::stop()
{
    m_active          = false;
    m_syntheticHeld   = mugen::sim::InputKey::None;
    m_artifactEmitted = {};
}

std::optional<mugen::sim::PlayerInput> LocalAutoFightController::sample(
    const mugen::sim::World& world, mugen::Entity player, mugen::sim::InputSampler& sampler)
{
    const auto physical = sampler.sample(0);
    const bool physicalInput = physical.direction != mugen::sim::InputDirection::Neutral ||
                               physical.held != mugen::sim::InputKey::None ||
                               physical.pressed != mugen::sim::InputKey::None ||
                               physical.released != mugen::sim::InputKey::None;

    const auto room   = mugen::sim::view::readBattleRoom(world, player);
    const auto warning = mugen::sim::view::readBossWarning(world);
    if (physicalInput || room.failure || room.victory || room.reviving || room.returnToTown || warning.blocking)
    {
        stop();
        return physicalInput ? std::optional{physical} : std::nullopt;
    }
    if (!m_active)
        // 已交还控制权后空采样也要原样回传：sim 对缺席槽位保留旧方向，
        // 不发 Neutral 的话松开摇杆后角色会一直走，不会回到站立。
        return physical;

    mugen::sim::PlayerInput input;
    input.slot      = 0;
    input.direction = chooseDirection(world, player);
    if (const auto action = chooseAction(world, player))
    {
        input.pressed  = *action;
        input.released = *action;
    }
    return input;
}

std::optional<mugen::sim::InputKey> LocalAutoFightController::chooseAction(
    const mugen::sim::World& world, mugen::Entity player)
{
    // 门 1：只有存在敌对角色时才可能发神器键；敌对集合同时用于清零已发键标记。
    std::vector<mugen::sim::VisualEntityView> hostiles;
    collectHostileRoles(world, player, hostiles);

    // 门 2–3：每个采样先推进全部槽位的“本次连续就绪期间已发键”标记，再选键。
    // 选键只取首个（槽位 1 先于 2）未发过键的就绪槽；即使已选中也不提前返回，
    // 否则本次采样里条件断开的后续槽会残留旧标记，之后永远发不出键。
    // 槽位行缺失（组件被移除或行数不足）同样视为条件断开，清零该槽标记。
    const auto rows   = mugen::sim::view::artifactRows(world, player);
    std::optional<mugen::sim::InputKey> selected;
    for (size_t index = 0; index < kArtifactSlotCount; ++index)
    {
        if (index >= rows.size())
        {
            m_artifactEmitted[index] = false;
            continue;
        }
        const auto& row  = rows[index];
        const bool eligible =
            !hostiles.empty() && row.occupied && row.castReady && row.skillAiAutoPermitted;
        if (!eligible)
        {
            m_artifactEmitted[index] = false;
            continue;
        }
        if (m_artifactEmitted[index])
            continue;
        if (!selected)
        {
            m_artifactEmitted[index] = true;
            selected                 = artifactKey(row.index);
        }
    }
    if (selected)
        return *selected;

    const auto hotbars = mugen::sim::view::hotbarRows(world, player);
    for (size_t index = 0; index < hotbars.size(); ++index)
    {
        const auto& row = hotbars[index];
        if (!row.entry)
            continue;
        const auto cooldown = mugen::sim::view::readSlotCooldown(world, player, *row.entry);
        if (!cooldown.cooling)
            return mugen::sim::hotbarKey(index);
    }
    return mugen::sim::InputKey::Attack;
}

mugen::sim::InputDirection LocalAutoFightController::chooseDirection(
    const mugen::sim::World& world, mugen::Entity player) const
{
    mugen::FixedVec3 playerPosition;
    if (!mugen::sim::view::readEntityPosition(world, player, playerPosition))
        return mugen::sim::InputDirection::Neutral;

    std::vector<mugen::sim::VisualEntityView> hostiles;
    collectHostileRoles(world, player, hostiles);
    const mugen::sim::VisualEntityView* target = nullptr;
    mugen::Fixed closest = mugen::Fixed::fromRaw(std::numeric_limits<int64_t>::max());
    for (const auto& entity : hostiles)
    {
        const auto distance = (entity.position - playerPosition).lengthSq();
        if (!target || distance < closest)
        {
            target  = &entity;
            closest = distance;
        }
    }
    if (!target)
        return mugen::sim::InputDirection::Neutral;

    const auto delta = target->position - playerPosition;
    if (delta.x > mugen::Fixed::fromInt(1))
        return mugen::sim::InputDirection::Right;
    if (delta.x < mugen::Fixed::fromInt(-1))
        return mugen::sim::InputDirection::Left;
    if (delta.z > mugen::Fixed::fromInt(1))
        return mugen::sim::InputDirection::Up;
    if (delta.z < mugen::Fixed::fromInt(-1))
        return mugen::sim::InputDirection::Down;
    return mugen::sim::InputDirection::Neutral;
}

}  // namespace gameui
