#include "mugen/sim/artifact/ArtifactRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/BuffDef.h"
#include "mugen/core/MacroDefinition.h"
#include <algorithm>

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
    BuffContext ctx;
    ctx.applicator    = entity;
    ctx.target        = entity;
    ctx.artifactId    = slot.skillId;
    ctx.artifactIndex = index;
    buff::rules::fire(world, entity, conf::battle::TriggerPoint::BeforeArtifactSkill, ctx);
    ++slot.uses;
    buff::rules::fire(world, entity, conf::battle::TriggerPoint::AfterArtifactSkill, ctx);
    // 回调后按槽位的星级查表，只写显式配置的正秒数。
    const auto* row = findStarRow(slot.armamentId, slot.occupation, slot.star);
    if (row && !row->skill.delay.empty() && row->skill.delay[0] > 0)
        slot.delayLeft = Fixed::fromInt(row->skill.delay[0]);
    if (row && !row->skill.skillCd.empty() && row->skill.skillCd[0] > 0)
    {
        // 神器冷却倍率固定为 1。
        slot.cdLeft = Fixed::fromInt(row->skill.skillCd[0]) * Fixed::fromInt(1);
    }
}
}  // namespace mugen::sim::artifact::rules
