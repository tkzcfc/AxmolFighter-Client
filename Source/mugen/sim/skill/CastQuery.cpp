#include "mugen/sim/skill/CastQuery.h"
#include "mugen/sim/skill/SkillRulesInternal.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include <algorithm>

namespace mugen::sim::skill::rules
{
namespace
{
// 目标是否可作为 SkillAi 对手：存活、有坐标、未回收。
bool skillAiTargetValid(const World& world, Entity self, Entity opp)
{
    if (opp.value == 0 || opp == self || !world.ecs().alive(opp))
        return false;
    if (world.ecs().has<DespawningComponent>(opp) || world.ecs().has<InactiveComponent>(opp))
        return false;
    if (world.ecs().tryGet<TransformComponent>(opp) == nullptr)
        return false;
    if (const auto* health = world.ecs().tryGet<HealthComponent>(opp))
        if (health::rules::isDead(*health))
            return false;
    return true;
}

// SkillAi 状态码：-1 恒真，1 受击，2 浮空，3 下落，4 倒地，5 起身，6 攻击。
bool matchesStatus(const World& world, Entity entity, int32_t code)
{
    if (code == -1)
        return true;
    const auto* state = world.ecs().tryGet<RoleStateComponent>(entity);
    if (!state)
        return false;
    switch (code)
    {
    case 1:
        return state->state == RoleStateId::Hit;
    case 2:
        return state->state == RoleStateId::HitUp;
    case 3:
        return state->state == RoleStateId::HitDown;
    case 4:
        return state->state == RoleStateId::HitFloor;
    case 5:
        return state->state == RoleStateId::Wake;
    case 6:
        return state->state == RoleStateId::Attack;
    default:
        return false;
    }
}

// 求定点绝对值。
Fixed absFixed(Fixed value)
{
    return value < Fixed{} ? -value : value;
}

// 距离条件按单轴绝对值判断，两端各容许一帧移动量。
bool matchesDistance(const std::vector<int32_t>& bounds, Fixed delta, Fixed tolerance)
{
    const Fixed distance = absFixed(delta);
    return bounds.size() >= 2 && Fixed::fromInt(bounds[0]) - tolerance <= distance &&
           distance <= Fixed::fromInt(bounds[1]) + tolerance;
}

// 怪物使用已绑定的运行计时器，玩家策略在本地维护计时器。
bool checkSkillAi(const World& world, Entity self, Entity opp, const SkillRuntime& skill)
{
    if (skill.aiConfigId <= 0)
        return true;
    const auto* row = conf::Config::instance().find<conf::battle::SkillAiDef>(skill.aiConfigId);
    if (!row)
        return true;
    if (skill.aiLoadCd > Fixed{} || (skill.aiUseCount != -1 && skill.aiUseCount <= 0) || skill.aiCheckCd > Fixed{})
        return false;
    return querySkillAiMatch(world, self, opp, *row, skill.aiMoveDistanceFrame).matches;
}
} // namespace

// 每个分支同时求实际结果与移动后的可能性，任选组只需一个分支通过。
SkillAiMatch querySkillAiMatch(const World& world, Entity self, Entity opp, const conf::battle::SkillAiDef& definition,
                               Fixed tolerance)
{
    const auto* row = &definition;
    const bool oppValid = skillAiTargetValid(world, self, opp);
    const auto* selfPos = world.ecs().tryGet<TransformComponent>(self);
    const auto* oppPos  = oppValid ? world.ecs().tryGet<TransformComponent>(opp) : nullptr;

    const auto evalCond = [&](int32_t cond) -> bool {
        switch (cond)
        {
        case 1:
        {
            return oppValid && selfPos && oppPos &&
                   matchesDistance(row->oppDisX, oppPos->position.x - selfPos->position.x, tolerance);
        }
        case 2:
        {
            return oppValid && selfPos && oppPos &&
                   matchesDistance(row->oppDisZ, oppPos->position.z - selfPos->position.z, tolerance);
        }
        case 3:
            return oppValid && matchesStatus(world, opp, row->oppStatus);
        case 4:
        {
            if (row->oppCombo == -1)
                return true;
            if (!oppValid)
                return false;
            const auto* oppState = world.ecs().tryGet<RoleStateComponent>(opp);
            const auto* oppCast  = world.ecs().tryGet<SkillCastComponent>(opp);
            const auto* oppBook  = world.ecs().tryGet<SkillBookComponent>(opp);
            if (!oppState || !oppCast || !oppBook || oppState->state != RoleStateId::Attack ||
                oppCast->skill < 0 || static_cast<size_t>(oppCast->skill) >= oppBook->skills.size())
                return false;
            return oppBook->skills[static_cast<size_t>(oppCast->skill)].step > 1;
        }
        case 5:
        {
            if (row->oppSkillId == -1)
                return true;
            if (!oppValid)
                return false;
            const auto* oppState = world.ecs().tryGet<RoleStateComponent>(opp);
            const auto* oppCast  = world.ecs().tryGet<SkillCastComponent>(opp);
            const auto* oppBook  = world.ecs().tryGet<SkillBookComponent>(opp);
            if (!oppState || !oppCast || !oppBook || oppState->state != RoleStateId::Attack ||
                oppCast->skill < 0 || static_cast<size_t>(oppCast->skill) >= oppBook->skills.size())
                return false;
            return oppBook->skills[static_cast<size_t>(oppCast->skill)].configId == row->oppSkillId;
        }
        case 6:
        {
            if (row->selfHp.size() < 2)
                return false;
            const auto* health = world.ecs().tryGet<HealthComponent>(self);
            if (!health || health->maxHp <= Fixed{})
                return false;
            const Fixed per = Fixed::fromInt(100) * health->hp / health->maxHp;
            return Fixed::fromInt(row->selfHp[0]) <= per && per <= Fixed::fromInt(row->selfHp[1]);
        }
        case 7:
            return matchesStatus(world, self, row->selfStatus);
        default:
            return false;
        }
    };

    const auto reachable = [&](int32_t c, bool matched) {
        return matched || (selfPos && oppPos && ((c == 1 && row->oppDisX.size() >= 2) ||
                                                 (c == 2 && row->oppDisZ.size() >= 2)));
    };
    bool all = true;
    bool requiresX = false;
    for (const int32_t c : row->mustAll)
    {
        const bool matched = c == -1 || evalCond(c);
        if (!reachable(c, matched)) return {};
        all &= matched;
        requiresX |= c == 1;
    }
    bool any = row->mustAny.empty();
    bool viaX = false;
    bool viaOther = any;
    for (const int32_t c : row->mustAny)
    {
        const bool matched = c == -1 || evalCond(c);
        any |= matched;
        if (reachable(c, matched))
        {
            viaX |= c == 1;
            viaOther |= c != 1;
        }
    }
    if (!viaX && !viaOther) return {};
    SkillAiMatch result{true, all && any, std::nullopt};
    if (requiresX || !viaOther)
        result.maxGap = Fixed::fromInt(row->oppDisX[1]) + tolerance;
    return result;
}

// 非距离条件不限制站位。任选组含无条件或非空间分支时，距离本身不能排除该技能。
bool skillAiInRange(const conf::battle::SkillAiDef& row, const FixedVec3& delta, Fixed tolerance)
{
    const auto matches = [&](int32_t condition) {
        if (condition == 1)
            return matchesDistance(row.oppDisX, delta.x, tolerance);
        if (condition == 2)
            return matchesDistance(row.oppDisZ, delta.z, tolerance);
        return true;
    };
    return std::all_of(row.mustAll.begin(), row.mustAll.end(), matches) &&
           (row.mustAny.empty() || std::any_of(row.mustAny.begin(), row.mustAny.end(), matches));
}

// 任选组中只要有非横向分支，横向条件就不是该组的必要条件。
std::optional<Fixed> skillAiMaxGap(const conf::battle::SkillAiDef& row, Fixed tolerance)
{
    const auto horizontal = [](int32_t condition) { return condition == 1; };
    const bool required = std::any_of(row.mustAll.begin(), row.mustAll.end(), horizontal) ||
                          (!row.mustAny.empty() && std::all_of(row.mustAny.begin(), row.mustAny.end(), horizontal));
    if (!required || row.oppDisX.size() < 2)
        return std::nullopt;
    return Fixed::fromInt(row.oppDisX[1]) + tolerance;
}

namespace detail
{
// 技能配置是否带指定 sorderControl。
bool hasSorderControl(const conf::battle::SkillDef* def, int32_t value)
{
    if (!def)
        return false;
    return std::find(def->sorderControl.begin(), def->sorderControl.end(), value) != def->sorderControl.end();
}

// 技能所属条目键。
SkillEntryKey slotOf(const SkillBookComponent& book, const SkillRuntime& skill)
{
    return book.entries[static_cast<size_t>(skill.slot)];
}

// 从技能修正来源实例取得绑定技能。
int32_t boundSkillForMod(const World& world, Entity entity, const SkillMod& mod)
{
    if (mod.source == 0 || !world.ecs().has<BuffListComponent>(entity))
        return -1;
    for (const auto& instance : world.ecs().get<BuffListComponent>(entity).instances)
        if (instance.serial == mod.source && !instance.removing)
            return instance.boundSkill;
    return -1;
}

// 预检和扣费共用此计算。魔力倍率按增量相加，连携加成看 link，不看链内步骤。
// 能量倍率相乘后再加范围内的固定修正。
SkillCost skillCost(const World& world, Entity entity, const SkillBookComponent& book, const SkillRuntime& skill,
                    const conf::battle::SkillDef& def)
{
    const Fixed one = Fixed::fromInt(1);
    Fixed skillMpScale = one;
    Fixed skillEpScale = one;
    Fixed epPlus;
    for (const auto& mod : book.mods)
    {
        if (!buff::rules::skillInScope(book, skill, mod, boundSkillForMod(world, entity, mod)))
            continue;
        switch (mod.field)
        {
        case conf::battle::SkillModField::None:
        case conf::battle::SkillModField::CdScale:
        case conf::battle::SkillModField::DisableSlot:
        case conf::battle::SkillModField::DisableArtifact:
            break;
        case conf::battle::SkillModField::MpCostScale:
            skillMpScale += mod.value;
            break;
        case conf::battle::SkillModField::EpPlus:
            epPlus += mod.value;
            break;
        }
    }

    Fixed entityMpScale = one;
    Fixed entityEpScale = one;
    if (world.ecs().has<StatsComponent>(entity))
    {
        const auto& stats = world.ecs().get<StatsComponent>(entity);
        entityMpScale = stats.finalStat(conf::battle::BuffStat::MpCostScale);
        entityEpScale = stats.finalStat(conf::battle::BuffStat::EpCostScale);
    }

    Fixed mpRate = (skillMpScale - one) + (entityMpScale - one);
    if (skill.link > 1)
        mpRate += conf::kLinkSkillMpRate - one;
    const Fixed mpCost = Fixed::fromInt(def.costMp) * (one + mpRate);
    const Fixed epCost = Fixed::fromInt(def.costEp) * skillEpScale * entityEpScale + epPlus;
    return {mpCost, epCost};
}

// 这些条件在准备事件之前判定，避免不存在或禁止的条目触发 Buff。
CastAvailability queryCastEntry(const World& world, Entity entity, int32_t index)
{
    if (index == kNoSkill)
        return CastAvailability::NoSkill;
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto& cast = world.ecs().get<SkillCastComponent>(entity);
    const auto& skill = book.skills[static_cast<size_t>(index)];
    if (slotOf(book, skill) == basicActionKey(conf::EnumBasicAction::Crazy))
    {
        if (cast.crazy)
            return CastAvailability::CrazyActive;
        if (cast.skill != kNoSkill && slotOf(book, book.skills[static_cast<size_t>(cast.skill)]) == basicActionKey(conf::EnumBasicAction::Crazy))
            return CastAvailability::CrazyCasting;
    }
    if (world.setup().pvp && skill.leafId != conf::SkillLeafId::None &&
        conf::Config::instance().getById<conf::SkillLeafConfig>(skill.leafId).pvpForbidden)
        return CastAvailability::PvpForbidden;
    return CastAvailability::Ok;
}
} // namespace detail

using namespace detail;
// 来源叶子是普通技能组的唯一权威，位置、步骤和模式不影响归属。
bool isBaseSkill(const SkillRuntime& skill)
{
    return skill.leafId != conf::SkillLeafId::None && conf::Config::instance().getById<conf::SkillLeafConfig>(skill.leafId).baseSkill;
}

// 受击施放权限由来源条目授予，连段沿用同一权限。
bool canCastWhileHit(const SkillRuntime& skill)
{
    return skill.leafId != conf::SkillLeafId::None && conf::Config::instance().getById<conf::SkillLeafConfig>(skill.leafId).castWhileHit;
}

// 按角色难度查摇杆技能组，难度越界时使用最后一组 AI 配置。
bool isJoystickSkill(const World& world, Entity entity, int32_t configSkillId)
{
    if (configSkillId <= 0 || !conf::Config::instance().find<conf::battle::SkillDef>(configSkillId))
        return false;
    const auto* identity = world.ecs().tryGet<IdentityComponent>(entity);
    if (!identity)
        return false;
    const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(identity->configId);
    if (!role || role->aiId.empty())
        return false;
    const size_t difficulty = identity->aiDifficulty > 0 &&
                                      static_cast<size_t>(identity->aiDifficulty) <= role->aiId.size()
                                  ? static_cast<size_t>(identity->aiDifficulty - 1)
                                  : role->aiId.size() - 1;
    const auto* ai = conf::Config::instance().find<conf::battle::AiDef>(role->aiId[difficulty]);
    if (!ai)
        return false;
    for (const auto& group : ai->joystickSkillIds)
        if (std::find(group.begin(), group.end(), configSkillId) != group.end())
            return true;
    return false;
}

// 施放事件与片段绑定共用首步骤身份，模式必须保留以区分爆气链。
int32_t linkFirstSkillId(const World& world, Entity entity, int32_t skillIndex)
{
    const auto* book = world.ecs().tryGet<SkillBookComponent>(entity);
    if (!book || skillIndex < 0 || static_cast<size_t>(skillIndex) >= book->skills.size())
        return -1;
    const auto& current = book->skills[static_cast<size_t>(skillIndex)];
    const int32_t first = book->find(slotOf(*book, current), 1, current.link, current.mode);
    return first == kNoSkill ? -1 : book->skills[static_cast<size_t>(first)].configId;
}

// 同槽多次技能尚有次数时保留当前步骤，否则先续段再换链。爆气普攻缺少对应招式时查普通模式。
int32_t resolveCastSkill(const World& world, Entity entity, SkillEntryKey slot)
{
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto& cast = world.ecs().get<SkillCastComponent>(entity);
    int32_t link = 1, mode = 1, step = 1;
    if (cast.skill != kNoSkill)
    {
        const auto& current = book.skills[static_cast<size_t>(cast.skill)];
        if (slot == book.entries[static_cast<size_t>(current.slot)])
        {
            link = current.link;
            mode = current.mode;
            step = current.step;
            if (current.releaseMax <= 1 || current.releaseCount == 0)
            {
                if (step < current.stepCount)
                    ++step;
                else
                {
                    ++link;
                    step = 1;
                    mode = 1;
                }
            }
        }
    }
    if (slot == basicActionKey(conf::EnumBasicAction::Attack))
    {
        mode = cast.crazy ? 2 : 1;
        const int32_t selected = book.find(slot, step, link, mode);
        if (selected != kNoSkill || mode == 1)
            return selected;
        return book.find(slot, step, link, 1);
    }
    return book.find(slot, step, link, mode);
}

// 按条目、状态、冷却、禁用、资源和 AI 条件返回首个拒绝原因，不触发准备回调。
CastAvailability queryCastAvailability(const World& world, Entity entity, int32_t index, CastSource source)
{
    const auto entry = queryCastEntry(world, entity, index);
    if (entry != CastAvailability::Ok)
        return entry;
    const auto& book  = world.ecs().get<SkillBookComponent>(entity);
    const auto& skill = book.skills[static_cast<size_t>(index)];
    const auto* def   = conf::Config::instance().find<conf::battle::SkillDef>(skill.configId);
    const auto& state = world.ecs().get<RoleStateComponent>(entity);
    if (def && def->type == -1)
    {
        const bool castWhileHit = canCastWhileHit(skill);
        if (role::isTobeHit(state.state) && !castWhileHit)
            return CastAvailability::HitRestricted;
        if (castWhileHit && !role::isCanBreak(state.state))
            return CastAvailability::CannotBreak;
    }
    if (world.ecs().has<StatusFlagsComponent>(entity))
    {
        const auto& flags = world.ecs().get<StatusFlagsComponent>(entity);
        if (!flags.canControl())
            return CastAvailability::CannotControl;
        if (flags.active(mugen::ExtraState::Silence))
            return CastAvailability::Silenced;
    }
    if (skill.releaseCount == 0 && skill.cd > Fixed{})
        return CastAvailability::Cooldown;
    for (const auto& mod : book.mods)
        if (mod.field == conf::battle::SkillModField::DisableSlot && mod.value > Fixed{} &&
            buff::rules::skillInScope(book, skill, mod, boundSkillForMod(world, entity, mod)))
            return CastAvailability::SlotDisabled;
    const auto& health = world.ecs().get<HealthComponent>(entity);
    if (def)
    {
        const SkillCost cost = skillCost(world, entity, book, skill, *def);
        if (cost.mp > health.mp)
            return CastAvailability::InsufficientMp;
        if (cost.ep > health.ep)
            return CastAvailability::InsufficientEp;
    }
    switch (source)
    {
    case CastSource::PlayerKey:
    case CastSource::Command:
        break;
    case CastSource::AiDirect:
        if (!checkSkillAi(world, entity,
                          world.ecs().tryGet<IntentComponent>(entity) ? world.ecs().get<IntentComponent>(entity).target : Entity{},
                          skill))
            return CastAvailability::SkillAiRejected;
        break;
    }
    return CastAvailability::Ok;
}

namespace
{
// 无当前招或下标越界时不匹配任何条目。
bool isCastingEntryQuery(const World& world, Entity entity, SkillEntryKey slot)
{
    if (!world.ecs().has<SkillCastComponent>(entity) || !world.ecs().has<SkillBookComponent>(entity))
        return false;
    const auto& cast = world.ecs().get<SkillCastComponent>(entity);
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    if (cast.skill == kNoSkill || cast.skill < 0 || static_cast<size_t>(cast.skill) >= book.skills.size())
        return false;
    return slotOf(book, book.skills[static_cast<size_t>(cast.skill)]) == slot;
}

// 比较两项技能的取消优先级。
bool isPriorityQuery(const World& world, Entity entity, int32_t next, int32_t current)
{
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto* a = conf::Config::instance().find<conf::battle::SkillDef>(book.skills[static_cast<size_t>(next)].configId);
    const auto* b = conf::Config::instance().find<conf::battle::SkillDef>(book.skills[static_cast<size_t>(current)].configId);
    const int32_t sa = a ? a->sorder : 0;
    const int32_t sb = b ? b->sorder : 0;
    return sa == -1 || sb == -1 || sa >= sb;
}

// 检查普通窗和至尊窗的取消资格。
bool isSuperPriorityQuery(const World& world, Entity entity, int32_t next, int32_t current)
{
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto& cast = world.ecs().get<SkillCastComponent>(entity);
    const auto* nextDef = conf::Config::instance().find<conf::battle::SkillDef>(book.skills[static_cast<size_t>(next)].configId);
    const auto* curDef = conf::Config::instance().find<conf::battle::SkillDef>(book.skills[static_cast<size_t>(current)].configId);
    return (cast.allowInterrupt && hasSorderControl(curDef, 1)) ||
           (cast.allowExtraInterrupt && hasSorderControl(nextDef, 2));
}

// 合并普通窗与至尊窗的同槽规则。
bool canCancelQuery(const World& world, Entity entity, int32_t next, int32_t current, bool extra)
{
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto& src = book.skills[static_cast<size_t>(current)];
    const auto& dst = book.skills[static_cast<size_t>(next)];
    const bool sameSlot = src.slot == dst.slot;
    if (!extra)
        return sameSlot || isPriorityQuery(world, entity, next, current);
    const auto* def = conf::Config::instance().find<conf::battle::SkillDef>(dst.configId);
    if (sameSlot)
        return next != current && hasSorderControl(def, 2);
    return isSuperPriorityQuery(world, entity, next, current);
}
} // namespace

// 当前施法条目键是否为指定槽。
bool isCastingEntry(World& mutableWorld, Entity entity, SkillEntryKey slot)
{
    const World& world = mutableWorld;
    return isCastingEntryQuery(world, entity, slot);
}

// 目标是否正在施放闪避动作。
bool isDodging(World& mutableWorld, Entity entity)
{
    const World& world = mutableWorld;
    return isCastingEntryQuery(world, entity, basicActionKey(conf::EnumBasicAction::Dodge));
}

// sorder 优先级：任一方为 −1，或 next ≥ current。
bool isPriority(World& mutableWorld, Entity entity, int32_t next, int32_t current)
{
    const World& world = mutableWorld;
    return isPriorityQuery(world, entity, next, current);
}

// 至尊窗：当前技能普通窗已开且含控制 1，或下一招至尊窗已开且含控制 2。
bool isSuperPriority(World& mutableWorld, Entity entity, int32_t next, int32_t current)
{
    const World& world = mutableWorld;
    return isSuperPriorityQuery(world, entity, next, current);
}

// 额外窗口的同槽切招还要求招式不同且下一招带控制 2。
bool canCancel(World& mutableWorld, Entity entity, int32_t next, int32_t current, bool extra)
{
    const World& world = mutableWorld;
    return canCancelQuery(world, entity, next, current, extra);
}
} // namespace mugen::sim::skill::rules
