#include "doctest.h"
#include "../support/ContentVfs.h"

#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/ReflectedConfig.h"

#include <algorithm>

using namespace mugen;
using conf::EnumTreeCategory;
using conf::ProfessionId;

namespace
{
void loadConfig()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
}

bool contains(const std::vector<conf::SkillLeafId>& ids, int32_t id)
{
    return std::find(ids.begin(), ids.end(), conf::SkillLeafId{id}) != ids.end();
}
}  // namespace

TEST_CASE("Profession base profession per character class")
{
    loadConfig();
    CHECK(profession::baseProfession(CharacterClass::kSwordman).id == ProfessionId{1});
    CHECK(profession::baseProfession(CharacterClass::kRanger).id == ProfessionId{2});
    CHECK(profession::baseProfession(CharacterClass::kMage).id == ProfessionId{4});
    CHECK(profession::baseProfession(CharacterClass::kMage).parentProfessionId == ProfessionId::None);
}

TEST_CASE("Profession chain ancestry")
{
    loadConfig();
    CHECK(profession::isSameOrDescendant(ProfessionId{1}, ProfessionId{1}));
    CHECK(profession::isSameOrDescendant(ProfessionId{11}, ProfessionId{1}));
    CHECK(profession::isSameOrDescendant(ProfessionId{42}, ProfessionId{4}));
    CHECK_FALSE(profession::isSameOrDescendant(ProfessionId{1}, ProfessionId{11}));
    CHECK_FALSE(profession::isSameOrDescendant(ProfessionId{21}, ProfessionId{1}));
    CHECK_FALSE(profession::isSameOrDescendant(ProfessionId{11}, ProfessionId{12}));
}

TEST_CASE("Profession skill tree lookup is exact")
{
    loadConfig();
    const auto* base = profession::findSkillTree(ProfessionId{1}, EnumTreeCategory::BaseProfession);
    REQUIRE(base != nullptr);
    CHECK(base->id == 1);
    const auto* first = profession::findSkillTree(ProfessionId{21}, EnumTreeCategory::FirstProfession);
    REQUIRE(first != nullptr);
    CHECK(first->id == 21);

    CHECK(profession::findSkillTree(ProfessionId{1}, EnumTreeCategory::FirstProfession) == nullptr);
    CHECK(profession::findSkillTree(ProfessionId{11}, EnumTreeCategory::BaseProfession) == nullptr);
}

TEST_CASE("Profession learned leaves follow the chain")
{
    loadConfig();
    const auto base = profession::learnedLeafIds(ProfessionId{1});
    // 树 1 的 leafIds 含 12 个非 0 条目（含并入的 10090、10110）。
    CHECK(base.size() == 12);
    CHECK(contains(base, 10010));
    CHECK(contains(base, 10090));
    CHECK(contains(base, 10110));
    CHECK_FALSE(contains(base, 0));
    CHECK_FALSE(contains(base, 11010));

    const auto first = profession::learnedLeafIds(ProfessionId{11});
    const auto* tree11 = profession::findSkillTree(ProfessionId{11}, EnumTreeCategory::FirstProfession);
    REQUIRE(tree11 != nullptr);
    CHECK(first.size() == base.size() + profession::treeLeafIds(*tree11).size());
    // 基础树条目在前，一次转职树条目在后。
    CHECK(std::equal(base.begin(), base.end(), first.begin()));
    CHECK(contains(first, 11010));
    CHECK_FALSE(contains(first, 12010));
}
