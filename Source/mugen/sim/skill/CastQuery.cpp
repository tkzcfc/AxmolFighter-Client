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

// 检查自动施放闸门；未绑定配置时放行。
bool checkSkillAi(const World& world, Entity self, const SkillRuntime& skill)
{
    if (skill.aiConfigId <= 0)
        return true;
    const auto* row = conf::Config::instance().find<conf::battle::SkillAiDef>(skill.aiConfigId);
    if (!row)
        return true;
    if (skill.aiLoadCd > Fixed{})
        return false;
    if (skill.aiUseCount != -1 && skill.aiUseCount <= 0)
        return false;
    if (skill.aiCheckCd > Fixed{})
        return false;

    Entity opp;
    if (const auto* intent = world.ecs().tryGet<IntentComponent>(self))
        opp = intent->target;
    const bool oppValid = skillAiTargetValid(world, self, opp);
    const auto* selfPos = world.ecs().tryGet<TransformComponent>(self);
    const auto* oppPos  = oppValid ? world.ecs().tryGet<TransformComponent>(opp) : nullptr;

    const auto evalCond = [&](int32_t cond) -> bool {
        switch (cond)
        {
        case 1:
        {
            if (!oppValid || !selfPos || !oppPos || row->oppDisX.size() < 2)
                return false;
            const Fixed ox = absFixed(oppPos->position.x - selfPos->position.x);
            return Fixed::fromInt(row->oppDisX[0]) - skill.aiMoveDistanceFrame <= ox &&
                   ox <= Fixed::fromInt(row->oppDisX[1]) + skill.aiMoveDistanceFrame;
        }
        case 2:
        {
            if (!oppValid || !selfPos || !oppPos || row->oppDisZ.size() < 2)
                return false;
            const Fixed oz = absFixed(oppPos->position.z - selfPos->position.z);
            return Fixed::fromInt(row->oppDisZ[0]) - skill.aiMoveDistanceFrame <= oz &&
                   oz <= Fixed::fromInt(row->oppDisZ[1]) + skill.aiMoveDistanceFrame;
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

    for (const int32_t c : row->mustAll)
        if (c != -1 && !evalCond(c))
            return false;
    if (!row->mustAny.empty())
    {
        bool any = false;
        for (const int32_t c : row->mustAny)
            if (c == -1 || evalCond(c))
            {
                any = true;
                break;
            }
        if (!any)
            return false;
    }

    return true;
}
} // namespace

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

// 计算一次技能施放实际消耗的资源，预检与扣费必须共用这条规则。
// MP：技能倍率与实体倍率按增量相加；rate = (技能-1)+(实体-1)+(连携? 连锁倍率-1 : 0)，cost = mp*(1+rate)。
// 连携下标是 SkillRuntime::link（1 起的槽内连携序号）；step 是同链 next 段，不参与此倍率。
// EP：ep * 技能倍率 * 实体倍率 + 范围内 EpPlus（技能附加与全局附加合并为同一 SkillMod 字段）。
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

bool canCastWhileHit(const SkillRuntime& skill)
{
    return skill.leafId != conf::SkillLeafId::None && conf::Config::instance().getById<conf::SkillLeafConfig>(skill.leafId).castWhileHit;
}

// 只读身份、角色难度与已降低的摇杆技能集合。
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

// 由输入槽位解析下一个可施放技能下标。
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

// 检查技能是否可施放。晶体消耗首批不做，不拦、不扣。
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
        if (!checkSkillAi(world, entity, skill))
            return CastAvailability::SkillAiRejected;
        break;
    }
    return CastAvailability::Ok;
}

namespace
{
// 查询当前施法条目；公开入口保留既有可变 World 签名。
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

// 取消判定：普通窗同槽或 isPriority；至尊窗走 isSuperPriority（同槽需控制 2）。
bool canCancel(World& mutableWorld, Entity entity, int32_t next, int32_t current, bool extra)
{
    const World& world = mutableWorld;
    return canCancelQuery(world, entity, next, current, extra);
}
} // namespace mugen::sim::skill::rules
