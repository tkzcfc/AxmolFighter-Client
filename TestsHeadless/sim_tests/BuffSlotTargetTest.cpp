#include "BuffTestSupport.h"
#include "mugen/sim/skill/SkillRules.h"

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 故意打乱运行下标，保证目标选择只看条目身份。
void seedTargets(Harness& h)
{
    auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
    book.entries = {{SkillEntryKind::Hotbar, 8}, basicActionKey(conf::EnumBasicAction::Sprint),
                    {SkillEntryKind::Hotbar, 3}, basicActionKey(conf::EnumBasicAction::Crazy),
                    {SkillEntryKind::Hotbar, 1}, basicActionKey(conf::EnumBasicAction::Dodge),
                    {SkillEntryKind::Hotbar, 2}, {SkillEntryKind::Hotbar, 6}, {SkillEntryKind::Hotbar, 7},
                    {SkillEntryKind::Command, 11012}, {SkillEntryKind::Command, 99999}};
    for (size_t i = 0; i < book.entries.size(); ++i)
    {
        SkillRuntime skill;
        skill.slot = static_cast<int32_t>(i);
        skill.configId = 920000 + static_cast<int32_t>(i);
        skill.leafId = (i == 0 || i == 4 || i == 9) ? baseSkillLeafId() : 0;
        skill.cd = Fixed::fromInt(4000);
        skill.coldMaxTime = Fixed::fromInt(8000);
        skill.timing = true;
        book.skills.push_back(skill);
    }
}
}  // namespace

TEST_CASE("BuffSlotTargetTest ModifyCDSkillNew codes 2 3 4 target hotbar positions")
{
    Harness h;
    seedTargets(h);
    auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
    BuffDef buff = makeBuff(nextBuffId());
    BuffOp op;
    op.kind = BuffOpKind::Cooldown;
    op.cdTarget = CdTarget::Slots;
    op.cdMode = CdMode::PerSlot;
    op.targets = std::vector<SkillEntryKey>{{SkillEntryKind::Hotbar, 1}, {SkillEntryKind::Hotbar, 2}, {SkillEntryKind::Hotbar, 3}};
    op.i0 = 3;
    op.pick = PickMode::Sequential;
    op.table = {"1"_fx, "1"_fx, "1"_fx};
    op.ids2 = {2, 2, 2};
    op.extra = {"-0.5"_fx, "-0.5"_fx, "-0.5"_fx};
    buff.onEnter.push_back(op);
    h.admit(h.add(buff));
    for (const auto& skill : book.skills)
    {
        const auto key = book.entries[static_cast<size_t>(skill.slot)];
        const bool selected = std::find(op.targets.begin(), op.targets.end(), key) != op.targets.end();
        CHECK(skill.cd == Fixed::fromInt(selected ? 2000 : 4000));
    }
    // 换位后 Buff 仍修改原装配位置，而不追踪移动的技能。
    std::swap(book.skills[1].configId, book.skills[4].configId);
    BuffDef moved = makeBuff(nextBuffId());
    moved.onEnter.push_back(op);
    h.admit(h.add(moved));
    CHECK(book.skills[1].cd == Fixed::fromInt(4000));
    CHECK(book.skills[4].cd == Fixed::fromInt(1000));
}

TEST_CASE("BuffSlotTargetTest ResetSkillCD follows baseSkill leaves and all variants")
{
    Harness h;
    seedTargets(h);
    BuffDef buff = makeBuff(nextBuffId());
    BuffOp op;
    op.kind = BuffOpKind::Cooldown;
    op.cdTarget = CdTarget::BaseSkills;
    op.cdMode = CdMode::Reset;
    auto& seeded = h.world.ecs().get<SkillBookComponent>(h.self);
    std::swap(seeded.entries[0], seeded.entries[6]);
    SkillRuntime chain = seeded.skills[0];
    chain.step = 2;
    seeded.skills.push_back(chain);
    chain.mode = 2;
    seeded.skills.push_back(chain);
    buff.onEnter.push_back(op);
    h.admit(h.add(buff));
    const auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
    for (const auto& skill : book.skills)
    {
        const bool selected = skill::rules::isBaseSkill(skill);
        CHECK(skill.cd == Fixed::fromInt(selected ? 0 : 4000));
    }
}

TEST_CASE("BuffSlotTargetTest DisableSlots codes 13 14 15 disable hotbar 6 7 8")
{
    Harness h;
    seedTargets(h);
    BuffDef buff = makeBuff(nextBuffId());
    BuffOp op;
    op.kind = BuffOpKind::SkillMod;
    op.field = SkillModField::DisableSlot;
    op.scope = SkillScope::Slots;
    op.targets = std::vector<SkillEntryKey>{{SkillEntryKind::Hotbar, 6}, {SkillEntryKind::Hotbar, 7}, {SkillEntryKind::Hotbar, 8}};
    op.value = constVal("1"_fx);
    buff.persistent.push_back(op);
    const int32_t id = h.add(buff);
    h.admit(id);
    const auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
    for (size_t i = 0; i < book.skills.size(); ++i)
    {
        const auto key = book.entries[static_cast<size_t>(book.skills[i].slot)];
        const bool selected = std::find(op.targets.begin(), op.targets.end(), key) != op.targets.end();
        const auto result = skill::rules::queryCastAvailability(h.world, h.self, static_cast<int32_t>(i), CastSource::PlayerKey);
        CHECK((result == skill::rules::CastAvailability::SlotDisabled) == selected);
    }
    h.remove(id);
    CHECK(book.mods.empty());
}

TEST_CASE("BuffSlotTargetTest SkillList command wildcard matches every command entry only")
{
    Harness h;
    seedTargets(h);
    auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
    for (size_t i = 0; i < book.skills.size(); ++i)
    {
        h.world.ecs().get<SkillCastComponent>(h.self).skill = static_cast<int32_t>(i);
        BuffDef buff = makeBuff(nextBuffId());
        buff.lifecycle.executeType = 3;
        buff.activation.beginOn = TriggerPoint::AfterHit;
        Predicate pred;
        pred.kind = PredKind::Skill;
        pred.subKind = static_cast<int32_t>(SkillCheck::SlotList);
        pred.targets = std::vector<SkillEntryKey>{{SkillEntryKind::Command, 0}};
        buff.activation.conditions.push_back(pred);
        buff.onBegin.push_back(resourceOp(ResourceId::Mp, constVal("1"_fx)));
        const int32_t id = h.add(buff);
        h.admit(id);
        auto& hp = h.world.ecs().get<HealthComponent>(h.self);
        hp.mp = {};
        h.fire(TriggerPoint::AfterHit);
        const bool command = book.entries[static_cast<size_t>(book.skills[i].slot)].kind == SkillEntryKind::Command;
        CHECK(hp.mp == Fixed::fromInt(command ? 1 : 0));
        h.remove(id);
    }
}
