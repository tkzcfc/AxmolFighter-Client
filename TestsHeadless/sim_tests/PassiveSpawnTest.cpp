#include "BuffTestSupport.h"

#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/tables/SkillTables.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <string>

using namespace buff_test;

namespace
{
// 校验结果的名字；doctest 会经 ADL 找到 loadout::toString，因此比较名字而不是枚举值。
std::string validateName(const mugen::sim::PlayerSetup& setup)
{
    return std::string(mugen::loadout::toString(mugen::loadout::validate(setup)));
}
// 测试期间改写一行 skill_leaf，析构时恢复原值。
struct LeafGuard
{
    // 被改写的行。
    mugen::conf::SkillLeafConfig& row;
    // 改写前的副本。
    mugen::conf::SkillLeafConfig original;

    explicit LeafGuard(mugen::conf::SkillLeafId leafId)
        : row(const_cast<mugen::conf::SkillLeafConfig&>(
              mugen::conf::Config::instance().getById<mugen::conf::SkillLeafConfig>(leafId)))
        , original(row)
    {}
    ~LeafGuard() { row = original; }
};
}  // namespace

TEST_CASE("learned passive leaf admits its buffs at spawn")
{
    loadAssets();
    auto& avatar = *mugen::AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));

    BuffDefGuard buffs;
    const int32_t buffId = buffs.add(makeBuff(nextBuffId()));

    PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level       = 1;
    player.camp        = 2;
    // 把第一个装配栏条目改为被动并移出装配栏：它仍是已学会条目，出生时应接入其被动 buff。
    const mugen::conf::SkillLeafId leafId = player.hotbarLeafIds[0];
    REQUIRE(leafId != mugen::conf::SkillLeafId::None);
    player.hotbarLeafIds[0] = mugen::conf::SkillLeafId{0};
    LeafGuard guard(leafId);
    guard.row.activation     = conf::EnumSkillActivation::Passive;
    guard.row.passiveBuffIds = {buffId};
    REQUIRE(validateName(player) == "Ok");

    World world;
    WorldSetup setup;
    setup.seed      = 31;
    setup.mode      = WorldMode::Battle;
    setup.roomId    = 2071501;
    setup.mapKey    = conf::Config::instance().getById<conf::RoomConfig>(2071501).mapKey;
    setup.aiEnabled = false;
    setup.players.push_back(player);
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    Entity hero;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.configId == player.roleId)
            hero = entity;
    });
    REQUIRE(world.ecs().alive(hero));
    CHECK(findBuff(world, hero, buffId) != nullptr);
    const auto& book = world.ecs().get<SkillBookComponent>(hero);
    CHECK(book.hotbar[0] == kNoSkill);
    for (const auto& skill : book.skills)
        CHECK(skill.leafId != leafId);
}
