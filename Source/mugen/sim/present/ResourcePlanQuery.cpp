#include "mugen/sim/WorldSetup.h"
#include "mugen/sim/present/ResourcePlanQuery.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/battle/AbilityDef.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/BuffDef.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/conf/battle/SkillDef.h"
#include <algorithm>
#include <array>
#include <set>

namespace mugen::sim::present
{
namespace
{
// 配置里 0 和负数都表示未配置。
bool validId(int32_t id)
{
    return id > 0;
}

// 按角色技能与特效配置递归收集特效 Spine，访问过的 id 记入集合以避免循环。
class SpineCollector
{
public:
    // 按角色配置与 AI 展开特效。职业角色的装配技能必须走 addPlayer。
    void addRole(int32_t roleId, int32_t aiDifficulty)
    {
        addRoleConfig(roleId, aiDifficulty, nullptr);
    }

    // 按玩家装配展开职业角色会用到的特效：装配换算出的技能与已学会被动条目的 buff。
    void addPlayer(const PlayerSetup& setup)
    {
        addRoleConfig(setup.roleId, setup.aiDifficulty, &setup);
    }

    // 角色配置本身引用的特效，加上装配（职业角色）或 AI（怪物）引用的技能。
    void addRoleConfig(int32_t roleId, int32_t aiDifficulty, const PlayerSetup* setup)
    {
        if (!validId(roleId))
            return;
        const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(roleId);
        if (!role)
            return;

        if (m_roles.insert(roleId).second)
        {
            addEffect(role->deathEffectId);
            addEffect(role->koEffectId);
            for (const int32_t buffId : role->buffIds)
                addBuff(buffId);
        }

        if (setup)
        {
            for (const auto& entry : skill::rules::loadoutEntries(*setup))
                addSkill(entry.skillId);
            for (const int32_t buffId : profession::learnedPassiveBuffIds(setup->professionId))
                addBuff(buffId);
        }
        else if (!role->aiId.empty())
        {
            const size_t difficulty =
                aiDifficulty > 0 && static_cast<size_t>(aiDifficulty) <= role->aiId.size()
                    ? static_cast<size_t>(aiDifficulty - 1)
                    : role->aiId.size() - 1;
            addAi(role->aiId[difficulty]);
        }
    }

    // 返回已去重且按 id 升序的 Spine 资源列表。
    std::vector<int32_t> spines() const { return {m_spines.begin(), m_spines.end()}; }
    // 返回已展开的特效配置，供表现层按预建数量准备节点。
    std::vector<int32_t> effects() const { return {m_effects.begin(), m_effects.end()}; }

private:
    // 仅收录 res_spine 表中真实存在的资源。
    void addSpine(int32_t resSpineId)
    {
        if (!validId(resSpineId))
            return;
        if (!conf::Config::instance().find<conf::ResSpineConfig>(resSpineId))
            return;
        m_spines.insert(resSpineId);
    }

    // 收录 Buff 自身 Spine 及其绑定的特殊能力与生成特效。
    void addBuff(int32_t buffId)
    {
        if (!validId(buffId) || !m_buffs.insert(buffId).second)
            return;
        const auto* buff = conf::Config::instance().find<conf::battle::BuffDef>(buffId);
        if (!buff)
            return;
        addSpine(buff->presentation.spineId);
        addOps(buff->persistent);
        addOps(buff->onEnter);
        addOps(buff->onTick);
        addOps(buff->onBegin);
        addOps(buff->onEnd);
        addOps(buff->onExit);
        addOps(buff->watch);
        addOps(buff->choicePool);
    }

    // 遍历技能 op 中的生成特效、施加 Buff 与特殊能力。
    void addOps(const std::vector<conf::battle::BuffOp>& ops)
    {
        for (const auto& op : ops)
        {
            if (op.kind == conf::battle::BuffOpKind::SpawnEffect)
            {
                addEffect(op.i0);
                for (const int32_t id : op.ids)
                    addEffect(id);
            }
            else if (op.kind == conf::battle::BuffOpKind::Apply)
            {
                addBuff(op.i0);
                for (const int32_t id : op.ids)
                    addBuff(id);
            }
            else if (op.kind == conf::battle::BuffOpKind::Ability)
            {
                addAbility(op.i0);
                for (const int32_t id : op.ids)
                    addAbility(id);
            }
        }
    }

    // 沿 next 展开一条技能链上的全部片段。
    void addSkill(int32_t skillId)
    {
        while (validId(skillId) && m_skills.insert(skillId).second)
        {
            const auto* skill = conf::Config::instance().find<conf::battle::SkillDef>(skillId);
            if (!skill)
                return;
            addClipGroups(skill->sequences);
            addClipGroups(skill->releaseSequences);
            skillId = skill->next;
        }
    }

    // 展开技能动作二维数组。
    void addClipGroups(const std::vector<std::vector<int32_t>>& groups)
    {
        for (const auto& group : groups)
            for (const int32_t clipId : group)
                addClip(clipId);
    }

    // 收录角色动作生成的特效、附加 Buff 与召唤。
    void addClip(int32_t clipId)
    {
        if (!validId(clipId))
            return;
        const auto* clip = conf::Config::instance().find<conf::battle::ClipDef>(clipId);
        if (!clip)
            return;
        for (const int32_t buffId : clip->clipBuffs)
            addBuff(buffId);
        addCues(clip->cues, false);
    }

    // 收录特效动作的子特效，并展开召唤角色。
    void addEffectClip(int32_t clipId)
    {
        if (!validId(clipId))
            return;
        const auto* clip = conf::Config::instance().find<conf::battle::EffectClipDef>(clipId);
        if (!clip)
            return;
        addCues(clip->cues, true);
    }

    // 遍历片段 cue：生成特效、演出 Spine、变身与召唤。
    void addCues(const std::vector<conf::battle::ClipCue>& cues, bool effectClip)
    {
        for (const auto& cue : cues)
        {
            if (cue.kind == conf::battle::ClipCueKind::SpawnEffect)
                addEffect(cue.effectId);
            else if (cue.kind == conf::battle::ClipCueKind::DisplaySpine)
            {
                for (const auto& group : cue.displaySpineGroups)
                    for (const int32_t spineId : group)
                        addSpine(spineId);
            }
            else if (cue.kind == conf::battle::ClipCueKind::Transform)
                addRole(cue.transformId, 0);
            else if (cue.kind == conf::battle::ClipCueKind::Summon)
                addRole(cue.summonId, 0);
            else if (effectClip && cue.kind == conf::battle::ClipCueKind::None && validId(cue.effectId))
                addEffect(cue.effectId);
        }
    }

    // 递归收录特效本体、命中特效、后继特效和子动作。
    void addEffect(int32_t effectId)
    {
        if (!validId(effectId))
            return;
        const auto* effect = conf::Config::instance().find<conf::battle::EffectDef>(effectId);
        if (!effect || !m_effects.insert(effectId).second)
            return;

        addSpine(effect->resSpineId);
        addEffect(effect->nextEffectId);
        for (const int32_t hitId : effect->hitEffectIds)
            addEffect(hitId);
        for (const int32_t clipId : effect->clips)
            addEffectClip(clipId);
        for (const int32_t buffId : effect->debuffId)
            addBuff(buffId);
        if (const auto* all = std::get_if<int32_t>(&effect->buffAllId))
            addBuff(*all);
        else if (const auto* many = std::get_if<std::vector<int32_t>>(&effect->buffAllId))
            for (const int32_t buffId : *many)
                addBuff(buffId);
        for (const int32_t buffId : effect->buffId)
            addBuff(buffId);
        addAbility(effect->specialabilityId);
        addAbility(effect->specialabilityAllId);
    }

    // 收录特殊能力的表现 Spine 及其触发特效。
    void addAbility(int32_t abilityId)
    {
        if (!validId(abilityId) || !m_abilities.insert(abilityId).second)
            return;
        const auto* ability = conf::Config::instance().find<conf::battle::AbilityDef>(abilityId);
        if (!ability)
            return;
        addSpine(ability->presentation.spineId);
        addOps(ability->ops);
    }

    // 展开怪物 AI 技能组。
    void addAi(int32_t aiId)
    {
        const auto* ai = conf::Config::instance().find<conf::battle::AiDef>(aiId);
        if (!ai)
            return;
        const std::array<const std::vector<std::vector<int32_t>>*, 4> groups = {
            &ai->skillIds, &ai->crazySkillIds, &ai->joystickSkillIds, &ai->otherSkillIds};
        for (const auto* group : groups)
            for (const auto& slot : *group)
                for (const int32_t skillId : slot)
                    addSkill(skillId);
    }

    // 已收集的特效 Spine 资源 id。
    std::set<int32_t> m_spines;
    // 已展开的角色，避免召唤环。
    std::set<int32_t> m_roles;
    // 已展开的技能链节点。
    std::set<int32_t> m_skills;
    // 已展开的特效配置。
    std::set<int32_t> m_effects;
    // 已展开的 Buff。
    std::set<int32_t> m_buffs;
    // 已展开的特殊能力。
    std::set<int32_t> m_abilities;
};
}
// 收集战斗玩家装配与房间怪物引用的特效配置。
std::vector<int32_t> collectBattleEffectIds(const WorldSetup& setup)
{
    SpineCollector collector;
    for (const auto& player : setup.players)
        collector.addPlayer(player);
    if (const auto* room = conf::Config::instance().find<conf::RoomConfig>(setup.roomId))
        for (const int32_t roleId : room->monsterIds)
            collector.addRole(roleId, room->monsterAiDifficulty);
    return collector.effects();
}

// 收集角色配置与 AI 会引用的特效 Spine 资源 id，升序去重。
std::vector<int32_t> collectRoleEffectSpineIds(int32_t roleId, int32_t aiDifficulty)
{
    SpineCollector collector;
    collector.addRole(roleId, aiDifficulty);
    return collector.spines();
}

// 收集玩家按其装配在战斗中会引用的特效 Spine 资源 id，升序去重。
std::vector<int32_t> collectPlayerEffectSpineIds(const PlayerSetup& setup)
{
    SpineCollector collector;
    collector.addPlayer(setup);
    return collector.spines();
}
}
