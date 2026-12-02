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
        skill.leafId = (i == 0 || i == 4 || i == 9) ? baseSkillLeafId() : mugen::conf::SkillLeafId::None;
        skill.cd = Fixed::fromInt(4000);
        skill.coldMaxTime = Fixed::fromInt(8000);
        skill.timing = true;
        book.skills.push_back(skill);
    }
}

// 重置参数使用源表的总冷却秒数，不是当前充能周期的毫秒。
BuffOp resetOp(int32_t count, Fixed threshold, bool random = true)
{
    BuffOp op;
    op.kind = BuffOpKind::Cooldown;
    op.cdTarget = CdTarget::BaseSkills;
    op.cdMode = CdMode::Reset;
    op.resetCount = count;
    op.resetThresholdSeconds = threshold;
    op.random = random;
    return op;
}

// 每次测试用独立实例，避免叠加策略影响瞬时操作次数。
void applyReset(Harness& h, const BuffOp& op)
{
    BuffDef buff = makeBuff(nextBuffId());
    buff.onEnter.push_back(op);
    h.admit(h.add(buff));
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

TEST_CASE("BuffSlotTargetTest ResetSkillCD counts slots and restores all their variants and charges")
{
    Harness h;
    seedTargets(h);
    auto& seeded = h.world.ecs().get<SkillBookComponent>(h.self);
    std::swap(seeded.entries[0], seeded.entries[6]);
    SkillRuntime chain = seeded.skills[0];
    chain.step = 2;
    chain.cd = Fixed::fromInt(1000);
    chain.releaseMax = 3;
    chain.releaseCount = 0;
    seeded.skills.push_back(chain);
    chain.mode = 2;
    seeded.skills.push_back(chain);
    applyReset(h, resetOp(1, "3"_fx));
    const auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
    for (const auto& skill : book.skills)
    {
        const bool selected = skill.slot == 0;
        CHECK(skill.cd == (selected ? Fixed{} : Fixed::fromInt(4000)));
        CHECK(skill.timing == !selected);
        if (selected)
            CHECK(skill.releaseCount == skill.releaseMax);
    }
}

TEST_CASE("BuffSlotTargetTest ResetSkillCD strict signed thresholds use rounded total recharge seconds")
{
    for (const Fixed threshold : {"4"_fx, "-4"_fx, "0"_fx})
    {
        Harness h;
        seedTargets(h);
        auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        book.skills[0].cd = Fixed::fromInt(3001); // 向上取整为 4 秒，等于阈值时不选。
        book.skills[4].cd = Fixed::fromInt(2001); // 向上取整为 3 秒。
        book.skills[9].cd = Fixed::fromInt(1);
        book.skills[9].releaseMax = 3;
        book.skills[9].releaseCount = 0; // 总充能时间为 16001 ms，即 17 秒。
        applyReset(h, resetOp(99, threshold));
        CHECK(book.skills[0].cd == Fixed::fromInt(3001));
        CHECK(book.skills[4].cd == (threshold < Fixed{} ? Fixed{} : Fixed::fromInt(2001)));
        CHECK(book.skills[9].cd == (threshold > Fixed{} ? Fixed{} : Fixed::fromInt(1)));
        CHECK(book.skills[1].cd == Fixed::fromInt(4000));
    }
}

TEST_CASE("BuffSlotTargetTest ResetSkillCD skips ready slots and nonpositive counts")
{
    for (const int32_t count : {0, -1, 9})
    {
        Harness h;
        seedTargets(h);
        auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        book.skills[0].cd = {};
        book.skills[0].timing = false;
        applyReset(h, resetOp(count, "-5"_fx));
        CHECK(book.skills[0].cd == Fixed{});
        CHECK(book.skills[4].cd == (count > 0 ? Fixed{} : Fixed::fromInt(4000)));
        CHECK(book.skills[9].cd == (count > 0 ? Fixed{} : Fixed::fromInt(4000)));
    }
}

TEST_CASE("BuffSlotTargetTest ResetSkillCD samples without replacement and survives snapshot replay")
{
    std::vector<bool> selected(3, false);
    for (uint64_t seed = 1; seed <= 32; ++seed)
    {
        Harness h;
        seedTargets(h);
        h.world.setDrawPolicy(nullptr);
        h.world.ecs().singleton<RngState>().random.seed(seed);
        BuffDef buff = makeBuff(nextBuffId());
        buff.onEnter.push_back(resetOp(2, "1"_fx));
        const int32_t id = h.add(buff);
        ByteBuffer snapshot;
        h.world.serialize(snapshot);
        World restored;
        REQUIRE(restored.deserialize(snapshot));
        h.admit(id);
        buff::rules::admit(restored, h.self, id);
        CHECK(h.world.hash() == restored.hash());
        const auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
        int32_t count = 0;
        const int32_t slots[] = {0, 4, 9};
        for (size_t i = 0; i < selected.size(); ++i)
            if (book.skills[static_cast<size_t>(slots[i])].cd == Fixed{})
            {
                selected[i] = true;
                ++count;
            }
        CHECK(count == 2);
    }
    CHECK(std::all_of(selected.begin(), selected.end(), [](bool value) { return value; }));
}

TEST_CASE("BuffSlotTargetTest ResetSkillCD sequential selection leaves RNG unchanged")
{
    Harness h;
    seedTargets(h);
    h.world.setDrawPolicy(nullptr);
    BuffDef buff = makeBuff(nextBuffId());
    buff.onEnter.push_back(resetOp(2, "1"_fx, false));
    const int32_t id = h.add(buff);
    World expected = h.world.clone();
    // 准入的概率抽样独立于重置选择；两边都经过相同的准入路径。
    BuffDef empty = makeBuff(nextBuffId());
    const int32_t emptyId = h.add(empty);
    buff::rules::admit(expected, h.self, emptyId);
    h.admit(id);
    CHECK(h.world.ecs().singleton<RngState>().random.next() == expected.ecs().singleton<RngState>().random.next());
    const auto& skills = h.world.ecs().get<SkillBookComponent>(h.self).skills;
    CHECK(skills[0].cd == Fixed{});
    CHECK(skills[4].cd == Fixed{});
    CHECK(skills[9].cd == Fixed::fromInt(4000));
}

TEST_CASE("BuffSlotTargetTest SealSkill chooses one listed target or its fixed pair and revokes symmetrically")
{
    bool branches[3] = {};
    std::vector<SkillEntryKey> selectedTargets;
    for (uint64_t seed = 1; seed <= 96; ++seed)
    {
        Harness h;
        seedTargets(h);
        const auto& rows = conf::Config::instance().table<BuffDef>();
        const auto found = std::find_if(rows.begin(), rows.end(), [](const BuffDef& def) {
            return def.admission.ruleId == 21002;
        });
        REQUIRE(found != rows.end());
        BuffDef seal = *found;
        seal.id = nextBuffId();
        seal.admission.ruleId = seal.id;
        seal.activation = makeBuff(seal.id).activation;
        seal.lifecycle = makeBuff(seal.id).lifecycle;
        seal.admission.probability = "100"_fx;
        seal.admission.cd = {};
        seal.admission.cdPvp = {};
        const int32_t id = h.add(seal);
        h.world.setDrawPolicy(nullptr);
        h.world.ecs().singleton<RngState>().random.seed(seed);
        ByteBuffer snapshot;
        h.world.serialize(snapshot);
        World restored;
        REQUIRE(restored.deserialize(snapshot));
        h.admit(id);
        buff::rules::admit(restored, h.self, id);
        CHECK(h.world.hash() == restored.hash());
        const auto* inst = findBuff(h.world, h.self, id);
        REQUIRE(inst != nullptr);
        REQUIRE(inst->choice >= 0);
        REQUIRE(inst->choice < 3);
        branches[inst->choice] = true;
        const auto& mods = h.world.ecs().get<SkillBookComponent>(h.self).mods;
        if (inst->choice == 0)
            CHECK(mods.empty()); // 神器分支仍属于明确的空操作范围。
        else if (inst->choice == 1)
        {
            REQUIRE(mods.size() == 1);
            const auto& targets = seal.choicePool[1].targets;
            CHECK(std::find(targets.begin(), targets.end(), mods[0].target) != targets.end());
            if (std::find(selectedTargets.begin(), selectedTargets.end(), mods[0].target) == selectedTargets.end())
                selectedTargets.push_back(mods[0].target);
        }
        else
        {
            REQUIRE(mods.size() == 2);
            CHECK(mods[0].target == seal.choicePool[2].targets[0]);
            CHECK(mods[1].target == seal.choicePool[2].targets[1]);
        }
        const size_t size = mods.size();
        h.admit(id);
        CHECK(mods.size() == size);
        h.remove(id);
        CHECK(mods.empty());
    }
    CHECK(branches[0]);
    CHECK(branches[1]);
    CHECK(branches[2]);
    CHECK(selectedTargets.size() > 1);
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
