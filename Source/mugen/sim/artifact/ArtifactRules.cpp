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
// 由（武装、职业、星级）联合查找作者星级行。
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

// 星级技能的作者 buff_id 是玩法链入口；specialAbilityIds 是平行表现层，不在此准入。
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

// 施放门与来源一致：死亡与受击族（含起身）不可施放，须有控制、未禁用且冷却/延迟归零。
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

// 先 Before 再 After；上下文只带元数据标识与槽位，不写 skillId（它不是 SkillDef）。
// 作者缺省 skill_cd/delay 保持 0：空 skillCd 绝不暗填表级默认 20。延迟到点也不触发 ArtifactButton。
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
    const auto* row = findStarRow(slot.armamentId, slot.occupation, slot.star);
    if (row && !row->skill.delay.empty() && row->skill.delay[0] > 0)
        slot.delayLeft = Fixed::fromInt(row->skill.delay[0]);
    if (row && !row->skill.skillCd.empty() && row->skill.skillCd[0] > 0)
    {
        // 冷却倍率固定为 1；ArtifactCdRate 相关 op 仍为空作用，不在此实现。
        slot.cdLeft = Fixed::fromInt(row->skill.skillCd[0]) * Fixed::fromInt(1);
    }
}
}  // namespace mugen::sim::artifact::rules
