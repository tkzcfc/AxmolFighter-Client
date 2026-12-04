#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/ai/AiRules.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <algorithm>
#include <cstring>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 实际巡逻怪物配合单矩形地图，预期边界可直接计算而无需复制目标点规则。
World makeWanderWorld()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    World world;
    WorldSetup setup;
    setup.seed = 31;
    setup.roomId = 2010101;
    setup.aiEnabled = true;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.slot = 0;
    player.camp = 2;
    setup.players.push_back(player);
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    world.ecs().singleton<MapRegion>().moveRanges = {{Fixed{}, Fixed{}, "1000"_fx, "500"_fx}};
    REQUIRE(world.drawPolicy() == nullptr);
    return world;
}

// 按配置找到第一个角色；测试不依赖创建顺序下标。
Entity findRole(World& world, int32_t configId)
{
    Entity result;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (result.value == 0 && identity.kind == SpawnKind::Role && identity.configId == configId)
            result = entity;
    });
    REQUIRE(result.value != 0);
    return result;
}

// 清除警戒与目标，保留真实半径、技能簿和移动参数。
void preparePatrol(World& world, Entity monster, Entity target)
{
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.kind == SpawnKind::Role && entity != monster && entity != target)
            world.ecs().add(entity, InactiveComponent{});
    });
    ai::rules::ensureBrain(world, monster, world.ecs().get<IdentityComponent>(monster).aiDifficulty);
    auto& brain = world.ecs().get<AiBrainComponent>(monster);
    REQUIRE(brain.aiId == 120000);
    brain.alerted = false;
    brain.target = monster;
    brain.threat.clear();
    brain.movingRule = -1;
    brain.lastAction = ai::AiAction::Idle;
    world.ecs().get<HealthComponent>(target).beHitEnabled = false;
    world.ecs().get<TransformComponent>(monster).position = {"500"_fx, Fixed{}, "250"_fx};
    REQUIRE(world.ecs().get<HitboxesComponent>(monster).radius == "30"_fx);
    const auto& row = conf::Config::instance().getById<conf::battle::AiDef>(brain.aiId);
    REQUIRE(row.patrolScopeX == std::vector<int32_t>{-100, 100});
    REQUIRE(row.patrolScopeZ == std::vector<int32_t>{-50, 50});
    REQUIRE(row.patrolDelayTime == std::vector<int32_t>{2000, 3000});
}

// 独立复制的真实发生器寻找通过或拒绝半径门槛的种子。
uint64_t patrolSeed(bool rejected)
{
    for (uint64_t seed = 1; seed <= 4096; ++seed)
    {
        Random probe(seed);
        const Fixed x = probe.randomF("-100"_fx, "100"_fx);
        const Fixed z = probe.randomF("-50"_fx, "50"_fx);
        if (rejected ? (x > "-30"_fx && x < "30"_fx && z > "-30"_fx && z < "30"_fx) : x < "-30"_fx)
            return seed;
    }
    REQUIRE_MESSAGE(false, "No deterministic patrol seed found");
    return 0;
}

// 比较全部发生器状态字，并在副本上检查后续序列，不推进被测世界。
void checkRandomState(const Random& actual, const Random& expected)
{
    ByteBuffer actualBytes;
    BinaryWriter actualWriter(actualBytes);
    actualWriter.write(actual);
    actualWriter.finish();
    ByteBuffer expectedBytes;
    BinaryWriter expectedWriter(expectedBytes);
    expectedWriter.write(expected);
    expectedWriter.finish();
    REQUIRE(actualBytes.len() == expectedBytes.len());
    CHECK(std::memcmp(actualBytes.data(), expectedBytes.data(), actualBytes.len()) == 0);
    auto actualCopy = actual;
    auto expectedCopy = expected;
    for (int draw = 0; draw < 4; ++draw)
        CHECK(actualCopy.next() == expectedCopy.next());
}

// FixedVec3 没有 operator==；按 x/y/z 原始定点值比较全部轴。
void checkFixedVec3(const FixedVec3& actual, const FixedVec3& expected)
{
    CHECK(actual.x.raw == expected.x.raw);
    CHECK(actual.y.raw == expected.y.raw);
    CHECK(actual.z.raw == expected.z.raw);
}
}  // namespace

TEST_SUITE("AiWanderRng")
{
TEST_CASE("ai patrol reuses the gated wander pair and consumes three draws")
{
    auto world = makeWanderWorld();
    const Entity monster = findRole(world, 21881);
    const Entity target = findRole(world, 101);
    preparePatrol(world, monster, target);
    auto& origin = world.ecs().get<TransformComponent>(monster).position;
    SUBCASE("interior destination uses the first X and Z") {}
    SUBCASE("the same pair is clamped at the map edge") { origin.x = "30"_fx; }
    const FixedVec3 start = origin;
    const uint64_t seed = patrolSeed(false);
    CAPTURE(seed);
    auto& random = world.ecs().singleton<RngState>().random;
    random.seed(seed);
    Random expected = random;
    const Fixed x = expected.randomF("-100"_fx, "100"_fx);
    const Fixed z = expected.randomF("-50"_fx, "50"_fx);
    const Fixed delay = expected.randomF("2000"_fx, "3000"_fx);
    REQUIRE(x < "-30"_fx);
    const FixedVec3 goal{std::clamp(start.x + x, "30"_fx, "970"_fx), Fixed{},
                         std::clamp(start.z + z, "30"_fx, "470"_fx)};

    ai::rules::updateAgent(world, monster);
    const auto& brain = world.ecs().get<AiBrainComponent>(monster);
    CHECK(brain.lastAction == ai::AiAction::Patrol);
    CHECK(brain.movingRule == 3);
    checkFixedVec3(brain.moveGoal, goal);
    CHECK(brain.moveDelayMs == delay);
    CHECK(brain.target == monster);
    checkRandomState(random, expected);
    Random threeDraws(seed);
    for (int draw = 0; draw < 3; ++draw)
        threeDraws.next();
    checkRandomState(random, threeDraws);

    World cloned = world.clone();
    for (int frame = 0; frame < 30; ++frame)
    {
        const FrameInput input{world.frame() + 1, {}, {}, {}};
        world.tick(input);
        cloned.tick(input);
        REQUIRE(cloned.hash() == world.hash());
    }
}

TEST_CASE("ai patrol rejects the first pair without drawing delay or another goal")
{
    auto world = makeWanderWorld();
    const Entity monster = findRole(world, 21881);
    const Entity target = findRole(world, 101);
    preparePatrol(world, monster, target);
    const uint64_t seed = patrolSeed(true);
    CAPTURE(seed);
    auto& random = world.ecs().singleton<RngState>().random;
    random.seed(seed);
    Random expected = random;
    const Fixed x = expected.randomF("-100"_fx, "100"_fx);
    const Fixed z = expected.randomF("-50"_fx, "50"_fx);
    REQUIRE(x > "-30"_fx);
    REQUIRE(x < "30"_fx);
    REQUIRE(z > "-30"_fx);
    REQUIRE(z < "30"_fx);
    auto& brain = world.ecs().get<AiBrainComponent>(monster);
    const auto goal = brain.moveGoal;
    const auto position = world.ecs().get<TransformComponent>(monster).position;

    ai::rules::updateAgent(world, monster);
    CHECK(brain.movingRule == -1);
    CHECK(brain.lastAction == ai::AiAction::Idle);
    checkFixedVec3(brain.moveGoal, goal);
    CHECK(brain.moveDelayMs == Fixed{});
    checkFixedVec3(world.ecs().get<TransformComponent>(monster).position, position);
    CHECK(world.ecs().get<IntentComponent>(monster).move.mode == MoveMode::Stop);
    checkRandomState(random, expected);
    Random twoDraws(seed);
    twoDraws.next();
    twoDraws.next();
    checkRandomState(random, twoDraws);
}

TEST_CASE("ai alert wander uses the first pair around its target before the delay draw")
{
    auto world = makeWanderWorld();
    const Entity monster = findRole(world, 21881);
    const Entity target = findRole(world, 101);
    preparePatrol(world, monster, target);
    auto& brain = world.ecs().get<AiBrainComponent>(monster);
    brain.alerted = true;
    brain.target = target;
    brain.skillIntervalMs = {"60000"_fx};
    world.ecs().get<HealthComponent>(target).beHitEnabled = true;
    const FixedVec3 targetPosition{"580"_fx, Fixed{}, "260"_fx};
    world.ecs().get<TransformComponent>(target).position = targetPosition;
    const auto& row = conf::Config::instance().getById<conf::battle::AiDef>(120000);
    REQUIRE(row.chaseScopeX == std::vector<int32_t>{0, 170});
    REQUIRE(row.chaseScopeZ == std::vector<int32_t>{-20, 20});
    REQUIRE(row.alertDelayTime == std::vector<int32_t>{500, 2000});
    uint64_t seed = 1;
    for (; seed <= 4096; ++seed)
    {
        Random probe(seed);
        if (probe.randomF(Fixed{}, "170"_fx) > "30"_fx)
            break;
    }
    REQUIRE(seed <= 4096);
    auto& random = world.ecs().singleton<RngState>().random;
    random.seed(seed);
    Random expected = random;
    const Fixed x = expected.randomF(Fixed{}, "170"_fx);
    const Fixed z = expected.randomF("-20"_fx, "20"_fx);
    const Fixed delay = expected.randomF("500"_fx, "2000"_fx);

    ai::rules::updateAgent(world, monster);
    CHECK(brain.lastAction == ai::AiAction::Wander);
    CHECK(brain.movingRule == 6);
    checkFixedVec3(brain.moveGoal, FixedVec3{targetPosition.x - x, Fixed{}, targetPosition.z - z});
    CHECK(brain.moveDelayMs == delay);
    checkRandomState(random, expected);
}

TEST_CASE("ai chase draws only its delay and recomputes the goal without RNG")
{
    auto world = makeWanderWorld();
    const Entity monster = findRole(world, 21881);
    const Entity target = findRole(world, 101);
    preparePatrol(world, monster, target);
    auto& brain = world.ecs().get<AiBrainComponent>(monster);
    brain.alerted = true;
    brain.target = target;
    brain.skillIntervalMs = {"60000"_fx};
    world.ecs().get<HealthComponent>(target).beHitEnabled = true;
    world.ecs().get<TransformComponent>(target).position = {"850"_fx, Fixed{}, "250"_fx};
    const auto& row = conf::Config::instance().getById<conf::battle::AiDef>(120000);
    REQUIRE(row.chaseDelayTime == std::vector<int32_t>{200, 2000});
    auto& random = world.ecs().singleton<RngState>().random;
    random.seed(113);
    Random expected = random;
    const Fixed delay = expected.randomF("200"_fx, "2000"_fx);

    ai::rules::updateAgent(world, monster);
    REQUIRE(brain.movingRule == 5);
    CHECK(brain.lastAction == ai::AiAction::Chase);
    checkFixedVec3(brain.moveGoal, FixedVec3{"680"_fx, Fixed{}, "270"_fx});
    CHECK(brain.moveDelayMs == delay);
    checkRandomState(random, expected);
    world.ecs().get<TransformComponent>(target).position = {"900"_fx, Fixed{}, "350"_fx};
    ai::rules::updateAgent(world, monster);
    CHECK(brain.movingRule == 5);
    checkFixedVec3(brain.moveGoal, FixedVec3{"730"_fx, Fixed{}, "330"_fx});
    CHECK(brain.moveDelayMs == delay);
    checkRandomState(random, expected);
}
}
