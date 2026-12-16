#include "doctest.h"
#include "../support/ContentVfs.h"

#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/tables/SkillTables.h"
#include "mugen/sim/input/InputTypes.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <string>

#include <algorithm>

using namespace mugen;

namespace
{
// 校验结果的名字；doctest 会经 ADL 找到 loadout::toString，因此比较名字而不是枚举值。
std::string validateName(const mugen::sim::PlayerSetup& setup)
{
    return std::string(mugen::loadout::toString(mugen::loadout::validate(setup)));
}
// 加载配置。
void loadConfig()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
}

// 剑士默认角色 id。
int32_t swordmanRole()
{
    return *character_class::defaultRoleId(CharacterClass::kSwordman);
}

// 测试期间改写一行 skill_leaf，析构时恢复原值。
struct LeafGuard
{
    // 被改写的行。
    conf::SkillLeafConfig& row;
    // 改写前的副本。
    conf::SkillLeafConfig original;

    explicit LeafGuard(mugen::conf::SkillLeafId leafId)
        : row(const_cast<conf::SkillLeafConfig&>(conf::Config::instance().getById<conf::SkillLeafConfig>(leafId)))
        , original(row)
    {}
    ~LeafGuard() { row = original; }
};
}  // namespace

TEST_CASE("loadout validate accepts the default setup of every class")
{
    loadConfig();
    for (const auto cls : {CharacterClass::kSwordman, CharacterClass::kRanger, CharacterClass::kMage})
    {
        const auto setup = loadout::defaultSetup(*character_class::defaultRoleId(cls));
        CHECK(validateName(setup) == "Ok");
    }
}

TEST_CASE("default setup uses the profession default loadout")
{
    loadConfig();
    const auto first = loadout::defaultSetup(swordmanRole(), conf::ProfessionId{11});
    CHECK(first.professionId == conf::ProfessionId{11});
    CHECK(first.hotbarLeafIds ==
          conf::Config::instance().getById<conf::DefaultLoadoutConfig>(mugen::conf::ProfessionId{11}).hotbarLeafIds);
    CHECK(validateName(first) == "Ok");
    const auto base = loadout::defaultSetup(swordmanRole());
    CHECK(base.professionId == conf::ProfessionId{1});
}

TEST_CASE("all profession defaults preserve four new empty ordinary slots")
{
    loadConfig();
    const auto& config = conf::Config::instance();
    REQUIRE(config.table<conf::HotbarSlotConfig>().size() == sim::kHotbarKeyCount);
    for (const auto& row : config.table<conf::DefaultLoadoutConfig>())
    {
        CAPTURE(static_cast<int32_t>(row.id));
        const auto& profession = config.getById<conf::ProfessionConfig>(row.id);
        const auto setup = loadout::defaultSetup(*character_class::defaultRoleId(profession.baseClassId), row.id);
        REQUIRE(setup.hotbarLeafIds.size() == sim::kHotbarKeyCount);
        CHECK(setup.hotbarLeafIds == row.hotbarLeafIds);
        for (size_t i = 12; i < sim::kHotbarKeyCount; ++i)
            CHECK(setup.hotbarLeafIds[i] == conf::SkillLeafId::None);
        CHECK(validateName(setup) == "Ok");
    }
}

TEST_CASE("loadout validate rejects an unknown profession")
{
    loadConfig();
    auto setup         = loadout::defaultSetup(swordmanRole());
    setup.professionId = static_cast<conf::ProfessionId>(9999);
    CHECK(validateName(setup) == "UnknownProfession");
}

TEST_CASE("loadout validate rejects a profession of another class")
{
    loadConfig();
    auto setup         = loadout::defaultSetup(swordmanRole());
    setup.professionId = profession::baseProfession(CharacterClass::kRanger).id;
    CHECK(validateName(setup) == "ProfessionClassMismatch");
}

TEST_CASE("loadout validate rejects a hotbar of the wrong length")
{
    loadConfig();
    auto setup = loadout::defaultSetup(swordmanRole());
    setup.hotbarLeafIds.pop_back();
    CHECK(validateName(setup) == "HotbarLengthMismatch");
}

TEST_CASE("loadout validate rejects a leaf the profession has not learned")
{
    loadConfig();
    auto setup             = loadout::defaultSetup(swordmanRole());
    const auto mageLeaves  = profession::learnedLeafIds(profession::baseProfession(CharacterClass::kMage).id);
    REQUIRE_FALSE(mageLeaves.empty());
    setup.hotbarLeafIds[7] = mageLeaves.back();
    CHECK(validateName(setup) == "LeafNotLearned");
}

TEST_CASE("loadout validate rejects a passive leaf")
{
    loadConfig();
    auto setup = loadout::defaultSetup(swordmanRole());
    LeafGuard guard(setup.hotbarLeafIds[0]);
    guard.row.activation = conf::EnumSkillActivation::Passive;
    CHECK(validateName(setup) == "LeafNotActive");
}

TEST_CASE("loadout validate rejects a basic-action leaf")
{
    loadConfig();
    auto setup         = loadout::defaultSetup(swordmanRole());
    const auto learned = profession::learnedLeafIds(setup.professionId);
    const auto it      = std::find_if(learned.begin(), learned.end(), [](mugen::conf::SkillLeafId leafId) {
        return conf::Config::instance().getById<conf::SkillLeafConfig>(leafId).basicAction !=
               conf::EnumBasicAction::None;
    });
    REQUIRE(it != learned.end());
    setup.hotbarLeafIds[7] = *it;
    CHECK(validateName(setup) == "LeafIsBasicAction");
}

TEST_CASE("loadout validate rejects a duplicate leaf")
{
    loadConfig();
    auto setup             = loadout::defaultSetup(swordmanRole());
    setup.hotbarLeafIds[7] = setup.hotbarLeafIds[0];
    CHECK(validateName(setup) == "DuplicateLeaf");
}
