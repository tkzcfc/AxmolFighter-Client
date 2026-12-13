#include "mugen/sim/artifact/ArtifactRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/AbilityRules.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/AbilityDef.h"
#include "mugen/conf/battle/BuffDef.h"
#include "mugen/core/MacroDefinition.h"
#include <algorithm>
#include <limits>

namespace mugen::sim::artifact::rules
{
// 武装、职业和星级共同确定神器技能配置。
const conf::ArtifactConfig* findStarRow(int32_t armamentId, int32_t occupation, int32_t star)
{
    const auto& rows = conf::Config::instance().table<conf::ArtifactConfig>();
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const conf::ArtifactConfig& row) {
        return row.armamentId == armamentId && row.occupation == occupation && row.star == star;
    });
    return found == rows.end() ? nullptr : &*found;
}

// 只准入监听按钮的可执行能力，其他事件的能力不随按键进入角色列表。
std::vector<int32_t> buttonAbilityIds(const conf::ArtifactConfig& row)
{
    std::vector<int32_t> ids;
    if (!row.skillIdPresent || row.skillId <= 0 || !row.skill.metadataFound)
        return ids;
    for (const int64_t raw : row.skill.specialAbilityIds)
    {
        if (raw <= 0 || raw > std::numeric_limits<int32_t>::max())
            continue;
        const auto id = static_cast<int32_t>(raw);
        const auto* def = conf::Config::instance().find<conf::battle::AbilityDef>(id);
        if (def && def->status == conf::battle::LowerStatus::Lowered &&
            std::find(def->events.begin(), def->events.end(), conf::battle::TriggerPoint::ArtifactButton) !=
                def->events.end() && std::find(ids.begin(), ids.end(), id) == ids.end())
            ids.push_back(id);
    }
    return ids;
}

// 出生装配：setup 已在边界校验过星级行；缺行说明非法状态，直接断言不回退默认。
ArtifactSlotsComponent buildSlots(const PlayerSetup& setup)
{
    ArtifactSlotsComponent component;
    for (size_t i = 0; i < setup.artifactSlots.size() && i < kArtifactSlotCount; ++i)
    {
        const auto& source = setup.artifactSlots[i];
        if (source.armamentId == 0)
            continue;
        const auto* row = findStarRow(source.armamentId, source.occupation, source.star);
        if (!row)
        {
            MG_LOG_E("Artifact star row not found: armament {} occupation {} star {}", source.armamentId,
                     source.occupation, source.star);
            MG_ASSERT(row != nullptr && "Artifact star row was validated at the setup boundary");
            continue;
        }
        auto& slot = component.slots[i];
        slot.armamentId = source.armamentId;
        slot.occupation = source.occupation;
        slot.star       = source.star;
        slot.skillId    = static_cast<int32_t>(row->skillId);
    }
    return component;
}

// 出生时按槽位和配置顺序准入正数 Buff 标识，跳过空槽。
void admitSpawnBuffs(World& world, Entity entity, const PlayerSetup& setup)
{
    BuffContext spawnBuff;
    spawnBuff.applicator = entity;
    spawnBuff.target     = entity;
    for (size_t i = 0; i < setup.artifactSlots.size() && i < kArtifactSlotCount; ++i)
    {
        const auto& source = setup.artifactSlots[i];
        if (source.armamentId == 0)
            continue;
        const auto* row = findStarRow(source.armamentId, source.occupation, source.star);
        if (!row)
            continue;
        for (const int64_t buffId : row->skill.buffIds)
            if (buffId > 0)
                buff::rules::admit(world, entity, static_cast<int32_t>(buffId), spawnBuff);
    }
}

// 槽位可用且角色可控时才允许施放，受击和死亡期间禁用。
bool canCast(const World& world, Entity entity, const ArtifactSlotState& slot)
{
    if (slot.armamentId == 0 || slot.disabled)
        return false;
    if (slot.cdLeft > Fixed{} || slot.delayLeft > Fixed{})
        return false;
    if (!world.ecs().has<RoleStateComponent>(entity) || !world.ecs().has<StatusFlagsComponent>(entity))
        return false;
    const auto state = world.ecs().get<RoleStateComponent>(entity).state;
    if (state == RoleStateId::Death || role::isTobeHit(state))
        return false;
    return world.ecs().get<StatusFlagsComponent>(entity).canControl();
}

// 两次回调共享神器技能标识和槽位，分别观察本次计数增加前后的状态。
void cast(World& world, Entity entity, ArtifactSlotState& slot, int32_t index)
{
    const auto* mounted = world.ecs().tryGet<ArtifactSlotsComponent>(entity);
    if (!mounted || index < 1 || static_cast<size_t>(index) > kArtifactSlotCount ||
        &mounted->slots[static_cast<size_t>(index - 1)] != &slot || slot.armamentId <= 0 || slot.skillId <= 0)
        return;
    const auto* row = findStarRow(slot.armamentId, slot.occupation, slot.star);
    if (!row || !row->skillIdPresent || !row->skill.metadataFound || row->skillId != slot.skillId)
        return;
    BuffContext ctx;
    ctx.applicator    = entity;
    ctx.target        = entity;
    ctx.artifactId    = slot.skillId;
    ctx.artifactIndex = index;
    buff::rules::fire(world, entity, conf::battle::TriggerPoint::BeforeArtifactSkill, ctx);
    ++slot.uses;
    buff::rules::fire(world, entity, conf::battle::TriggerPoint::AfterArtifactSkill, ctx);
    // 冷却以秒配置，延迟以毫秒配置。直接取比值，避免先量化单个毫秒再放大误差。
    if (!row->skill.skillCd.empty() && row->skill.skillCd.front() > 0)
        slot.cdLeft = Fixed::fromInt(row->skill.skillCd.front());
    if (!row->skill.delay.empty() && row->skill.delay.front() > 0)
        slot.delayLeft = Fixed::ratio(row->skill.delay.front(), 1000);
    else
        buff::rules::fireArtifactButton(world, entity, index, ctx.artifactId);
}

// 所有请求先观察扣减前的计时；新施放也扣一帧，回调前先消费到期边沿。
void tickTimers(World& world, Entity entity, ArtifactSlotsComponent& slots, Fixed dtSec)
{
    for (size_t i = 0; i < slots.slots.size(); ++i)
    {
        auto& slot = slots.slots[i];
        slot.cdLeft = std::max(Fixed{}, slot.cdLeft - dtSec);
        if (slot.delayLeft <= Fixed{})
            continue;
        slot.delayLeft = std::max(Fixed{}, slot.delayLeft - dtSec);
        if (slot.delayLeft == Fixed{} && slot.uses > 0)
            buff::rules::fireArtifactButton(world, entity, static_cast<int32_t>(i + 1), slot.skillId);
    }
}
}  // namespace mugen::sim::artifact::rules
