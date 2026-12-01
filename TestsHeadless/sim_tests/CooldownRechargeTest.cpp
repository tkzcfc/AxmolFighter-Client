#include "doctest.h"
#include "BuffTestSupport.h"
#include "mugen/sim/Systems.h"

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;

namespace
{
void addSkill(SkillBookComponent& book, int32_t releaseMax, int32_t releaseCount, Fixed cd, Fixed coldMaxTime,
              bool timing)
{
    SkillRuntime skill;
    skill.configId     = 11;
    skill.releaseMax   = releaseMax;
    skill.releaseCount = releaseCount;
    skill.cd           = cd;
    skill.coldMaxTime  = coldMaxTime;
    skill.timing       = timing;
    book.skills.push_back(skill);
}
}  // namespace

TEST_CASE("cooldown restarts while multi-charge skill is below max charges")
{
    Harness h;
    auto& book           = h.world.ecs().get<SkillBookComponent>(h.self);
    const Fixed period   = Fixed::fromInt(1000);
    const Fixed dt       = h.world.ecs().singleton<WorldClock>().dtMs;
    addSkill(book, 3, 1, dt, period, true);

    runCooldown(h.world);
    const auto& skill = book.skills.back();
    CHECK(skill.releaseCount == 2);
    CHECK(skill.timing);
    CHECK(skill.cd == period);
}

TEST_CASE("cooldown stops after the last missing charge is restored")
{
    Harness h;
    auto& book         = h.world.ecs().get<SkillBookComponent>(h.self);
    const Fixed period = Fixed::fromInt(1000);
    const Fixed dt     = h.world.ecs().singleton<WorldClock>().dtMs;
    addSkill(book, 3, 2, dt, period, true);

    runCooldown(h.world);
    const auto& skill = book.skills.back();
    CHECK(skill.releaseCount == 3);
    CHECK_FALSE(skill.timing);
    CHECK(skill.cd == Fixed{});
}

TEST_CASE("single-charge cooldown still ends when the timer hits zero")
{
    Harness h;
    auto& book         = h.world.ecs().get<SkillBookComponent>(h.self);
    const Fixed period = Fixed::fromInt(800);
    const Fixed dt     = h.world.ecs().singleton<WorldClock>().dtMs;
    addSkill(book, 1, 0, dt, period, true);

    runCooldown(h.world);
    const auto& skill = book.skills.back();
    CHECK(skill.releaseCount == 1);
    CHECK_FALSE(skill.timing);
    CHECK(skill.cd == Fixed{});
}
