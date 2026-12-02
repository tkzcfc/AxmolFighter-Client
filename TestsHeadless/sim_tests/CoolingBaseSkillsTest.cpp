#include "BuffTestSupport.h"

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

TEST_CASE("buff cooling expressions count normal base hotbar slots once")
{
    Harness h;
    auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
    book.entries = {
        {SkillEntryKind::Hotbar, 1},
        {SkillEntryKind::Hotbar, 2},
        {SkillEntryKind::Hotbar, 3},
        {SkillEntryKind::Hotbar, 4},
        {SkillEntryKind::Command, 1},
        basicActionKey(conf::EnumBasicAction::Attack),
        {SkillEntryKind::Monster, 0},
        {SkillEntryKind::Hotbar, 5},
        {SkillEntryKind::Hotbar, 6},
        {SkillEntryKind::Hotbar, 7},
    };
    const mugen::conf::SkillLeafId leafId = baseSkillLeafId();
    for (size_t slot = 0; slot < book.entries.size(); ++slot)
    {
        SkillRuntime skill;
        skill.slot = static_cast<int32_t>(slot);
        skill.leafId = leafId;
        skill.timing = true;
        skill.cd = Fixed::fromInt(100);
        book.skills.push_back(skill);
    }
    book.skills[2].mode = 2;
    book.skills[3].link = 2;
    book.skills[7].timing = false;
    book.skills[8].cd = {};
    book.skills[9].leafId = mugen::conf::SkillLeafId{0};
    SkillRuntime continuation = book.skills[0];
    continuation.step = 2;
    continuation.stepCount = 2;
    book.skills.push_back(continuation);

    ValueExpr expr;
    SUBCASE("CoolingSlots")
    {
        expr.kind = ValueKind::CoolingSlots;
        expr.a = Fixed::fromInt(5);
        expr.b = Fixed::fromInt(100);
    }
    SUBCASE("CoolingSlotTable")
    {
        expr.kind = ValueKind::CoolingSlotTable;
        expr.table = {Fixed{}, Fixed::fromInt(5), Fixed::fromInt(10), Fixed::fromInt(15)};
    }
    BuffDef def = makeBuff(nextBuffId());
    def.persistent.push_back(statOp(BuffStat::Atk, expr));
    h.admit(h.add(def));
    CHECK(statSum(h.world, h.self, 5) == Fixed::fromInt(10));
}
