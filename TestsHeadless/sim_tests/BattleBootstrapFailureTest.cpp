#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include <cstring>
#include <limits>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 使用真实资源和两名玩家，使失败前存在实际出生请求或实体。
WorldSetup validSetup()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.seed = 811;
    setup.roomId = 2010101;
    setup.aiEnabled = false;
    for (uint32_t slot = 0; slot < 2; ++slot)
    {
        auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
        player.slot = slot;
        player.level = 1;
        player.camp = static_cast<int32_t>(EntityCamp::Our);
        setup.players.push_back(player);
    }
    return setup;
}

// 比较完整快照而不是只检查房间开关；包含 setup、实体池、队列和随机数。
void sameBytes(const World& actual, const World& expected)
{
    ByteBuffer a, b;
    actual.serialize(a);
    expected.serialize(b);
    REQUIRE(a.len() == b.len());
    CHECK(std::memcmp(a.data(), b.data(), a.len()) == 0);
}

// 在已出生世界中留下显式的非默认持久状态和所有可写瞬态。
void dirty(World& world, const WorldSetup& setup, const DrawPolicy& policy)
{
    REQUIRE(bootstrapBattle(world, setup).size() == 2);
    world.ecs().singleton<WorldClock>().frame = 73;
    world.ecs().singleton<RngState>().random.next();
    world.appendTrace("bootstrap dirty trace");
    world.appendDebug("bootstrap dirty debug");
    world.setDrawPolicy(&policy);
    world.buffChain().depth = 3;
    world.buffChain().seen = {17, 29};
    World empty;
    CHECK(world.hash() != empty.hash());
}

// 非序列化清理也必须成立；输入借用指针没有公开的非 tick 写入口。
void isDefault(World& world)
{
    World empty;
    sameBytes(world, empty);
    CHECK_FALSE(world.initialized());
    CHECK(world.drawPolicy() == nullptr);
    CHECK(world.traceLines().empty());
    CHECK(world.debugLines().empty());
    CHECK(world.buffChain().depth == 0);
    CHECK(world.buffChain().seen.empty());
}

// 失败后同一个对象仍可重新建立完整的有效战斗。
void recover(World& world, const WorldSetup& setup)
{
    REQUIRE(bootstrapBattle(world, setup).size() == 2);
    World control;
    REQUIRE(bootstrapBattle(control, setup).size() == 2);
    sameBytes(world, control);
    CHECK(world.initialized());
}
}  // namespace

TEST_CASE("Battle bootstrap clears an empty final roster from fresh and dirty worlds")
{
    const auto setup = validSetup();
    DrawPolicy policy;
    World world;
    SUBCASE("fresh") {}
    SUBCASE("dirty") { dirty(world, setup, policy); }
    auto emptyRoster = setup;
    emptyRoster.pvp = true;
    emptyRoster.copyId = 0;
    emptyRoster.players.clear();
    std::string error;
    REQUIRE(validateWorldSetup(emptyRoster, error));
    CHECK(bootstrapBattle(world, emptyRoster).empty());
    isDefault(world);
    recover(world, setup);
    World control;
    REQUIRE(bootstrapBattle(control, setup).size() == 2);
    CHECK(world.traceLines() == control.traceLines());
    CHECK(world.debugLines() == control.debugLines());
    CHECK(world.drawPolicy() == nullptr);
    CHECK(world.buffChain().depth == 0);
    CHECK(world.buffChain().seen.empty());
}

TEST_CASE("Battle bootstrap clears a previous world on early rejection")
{
    const auto setup = validSetup();
    DrawPolicy policy;
    World world;
    dirty(world, setup, policy);
    auto invalid = setup;
    SUBCASE("missing room") { invalid.roomId = std::numeric_limits<int32_t>::max(); }
    SUBCASE("World init rejects setup") { invalid.copyId = -1; }
#ifdef NDEBUG
    SUBCASE("wrong mode Release return") { invalid.mode = WorldMode::Town; }
#endif
    CHECK(bootstrapBattle(world, invalid).empty());
    isDefault(world);
    recover(world, setup);
}

// Debug 的断言终止不能证明返回路径；此用例只由 Release 执行。
#ifdef NDEBUG
TEST_CASE("Battle bootstrap clears partial players and pending requests")
{
    const auto setup = validSetup();
    DrawPolicy policy;
    World world;
    dirty(world, setup, policy);
    auto invalid = setup;
    auto& second = invalid.players.back();
    SUBCASE("neutral camp") { second.camp = static_cast<int32_t>(EntityCamp::Neutral); }
    SUBCASE("missing role") { second.roleId = std::numeric_limits<int32_t>::max(); }
    SUBCASE("invalid loadout") { second.professionId = static_cast<conf::ProfessionId>(std::numeric_limits<int32_t>::max()); }
    SUBCASE("unsupported hero level") { second.level = std::numeric_limits<int32_t>::max(); }
    CHECK(bootstrapBattle(world, invalid).empty());
    isDefault(world);
    recover(world, setup);
}
#endif

TEST_CASE("Battle bootstrap clears materialized players after placement rejection")
{
    const auto setup = validSetup();
    DrawPolicy policy;
    World world;
    dirty(world, setup, policy);
    {
        test::ScopedConfigOverride room(conf::Config::instance().get<conf::RoomConfig>(setup.roomId));
        room.value().actorPosX = {134, 700};
        room.value().actorPosZ = {130};
        room.value().actorVectorX = {1};
        CHECK(bootstrapBattle(world, setup).empty());
        isDefault(world);
    }
    recover(world, setup);
}

TEST_CASE("Battle bootstrap supports success failure success on the same world")
{
    const auto setup = validSetup();
    DrawPolicy policy;
    World world;
    dirty(world, setup, policy);
    REQUIRE(bootstrapBattle(world, setup).size() == 2);
    World control;
    control.setDrawPolicy(&policy);
    control.buffChain().depth = 3;
    control.buffChain().seen = {17, 29};
    REQUIRE(bootstrapBattle(control, setup).size() == 2);
    sameBytes(world, control);
    CHECK(world.drawPolicy() == &policy);
    CHECK(world.buffChain().depth == 3);
    REQUIRE(world.buffChain().seen.size() >= 2);
    CHECK(world.buffChain().seen[0] == 17);
    CHECK(world.buffChain().seen[1] == 29);
    CHECK(world.traceLines() == control.traceLines());
    CHECK(world.debugLines() == control.debugLines());
    auto invalid = setup;
    invalid.roomId = std::numeric_limits<int32_t>::max();
    CHECK(bootstrapBattle(world, invalid).empty());
    isDefault(world);
    recover(world, setup);
}
