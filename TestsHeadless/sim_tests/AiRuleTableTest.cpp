#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/ai/AiRules.h"
#include "mugen/sim/ai/AiComponents.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/AiTreeDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include <algorithm>

using namespace mugen;
using namespace mugen::sim;

namespace
{
void loadAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
}

World makeAiWorld()
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed   = 31;
    setup.mode   = WorldMode::Battle;
    setup.roomId = 2010101;
    const auto* room = conf::Config::instance().find<conf::RoomConfig>(2010101);
    REQUIRE(room != nullptr);
    PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level  = 1;
    player.camp   = 2;
    player.slot   = 0;
    player.isAi   = false;
    setup.players.push_back(player);
    setup.aiEnabled = true;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

Entity roleByConfig(World& world, int32_t configId)
{
    Entity found;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.configId == configId && identity.kind == SpawnKind::Role)
            found = entity;
    });
    return found;
}

Entity findMonster(World& world)
{
    Entity found;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.kind != SpawnKind::Role || identity.playerSlot.has_value())
            return;
        const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(identity.configId);
        if (role && !role->aiId.empty() && role->roleType >= 2)
            found = entity;
    });
    return found;
}

void clearSkillAiLoad(World& world, Entity monster)
{
    auto& book = world.ecs().get<SkillBookComponent>(monster);
    for (auto& skill : book.skills)
    {
        skill.aiLoadCd  = {};
        skill.aiCheckCd = {};
    }
}
}  // namespace

TEST_CASE("ai agents in one world follow their own profile tree ids")
{
    using conf::battle::AiDef;
    using conf::battle::AiTreeDef;
    using Kind = conf::battle::AiNodeKind;
    auto world = makeAiWorld();
    const Entity hero = roleByConfig(world, 101);
    const Entity monster = findMonster(world);
    REQUIRE(hero.value != 0);
    REQUIRE(monster.value != 0);
    ai::rules::ensureBrain(world, monster, 1);
    auto& ecs = world.ecs();
    auto& config = conf::Config::instance();
    const int32_t monsterId = ecs.get<AiBrainComponent>(monster).aiId;
    const auto& profiles = config.table<AiDef>();
    REQUIRE(profiles.size() >= 2);
    const int32_t heroId = profiles.front().id == monsterId ? profiles.back().id : profiles.front().id;
    test::ScopedConfigOverride chase(config.getById<AiDef>(monsterId));
    test::ScopedConfigOverride idle(config.getById<AiDef>(heroId));
    chase.value().treeId = 42;
    chase.value().chaseScopeX = {10, 20};
    chase.value().chaseScopeZ = {0, 0};
    idle.value() = chase.value();
    idle.value().id = heroId;
    idle.value().treeId = 1;

    // 两棵树复用节点编号。空闲也收取冷却，区分真实决策和未执行更新。
    test::ScopedConfigOverride trees(config.table<AiTreeDef>());
    trees.value() = {{1, {{10, Kind::Selector, {1}}, {20, Kind::Sequence, {2}}, {30, Kind::Idle, {}, false, 0, 71}}},
                     {42, {{10, Kind::Selector, {1}}, {20, Kind::Sequence, {2}}, {30, Kind::Chase, {}, false, 0, 93}}}};
    std::string error;
    for (const auto& tree : trees.value())
        REQUIRE_MESSAGE(validateAiTree(tree, error), error);

    if (!ecs.has<AiBrainComponent>(hero))
        ecs.add(hero, AiBrainComponent{});
    auto& heroBrain = ecs.get<AiBrainComponent>(hero);
    heroBrain.aiId = heroId;
    heroBrain.alerted = true;
    heroBrain.target = monster;
    auto& monsterBrain = ecs.get<AiBrainComponent>(monster);
    monsterBrain.alerted = true;
    monsterBrain.target = hero;
    ecs.get<TransformComponent>(hero).position = ecs.get<TransformComponent>(monster).position;
    ecs.get<TransformComponent>(hero).position.x += Fixed::fromInt(300);

    ai::rules::updateAgent(world, hero);
    ai::rules::updateAgent(world, monster);
    CHECK(heroBrain.ruleCooldownMs[0] == Fixed::fromInt(71));
    CHECK(heroBrain.lastAction == ai::AiAction::Idle);
    CHECK(ecs.get<IntentComponent>(hero).move.mode == MoveMode::Stop);
    CHECK(monsterBrain.ruleCooldownMs[0] == Fixed::fromInt(93));
    CHECK(monsterBrain.lastAction == ai::AiAction::Chase);
    CHECK(ecs.get<IntentComponent>(monster).move.mode == MoveMode::Walk);
}

TEST_CASE("ai branch 31 starts chase and retains its cooldown and movement across restore")
{
    using namespace conf::battle;
    using Kind = AiNodeKind;
    auto world = makeAiWorld();
    const Entity hero = roleByConfig(world, 101);
    const Entity monster = findMonster(world);
    REQUIRE(hero.value != 0);
    REQUIRE(monster.value != 0);
    ai::rules::ensureBrain(world, monster, 1);
    auto& ecs = world.ecs();
    auto& brain = ecs.get<AiBrainComponent>(monster);
    auto& config = conf::Config::instance();
    test::ScopedConfigOverride profile(config.getById<AiDef>(brain.aiId));
    profile.value().chaseScopeX = {10, 20};
    profile.value().chaseScopeZ = {0, 0};
    test::ScopedConfigOverride tree(config.getById<AiTreeDef>(profile.value().treeId));
    auto& nodes = tree.value().nodes;
    nodes = {{1, Kind::Selector, {}}};
    for (int i = 0; i < 32; ++i)
    {
        const auto index = static_cast<uint16_t>(nodes.size());
        nodes.front().children.push_back(index);
        nodes.push_back({100 + i, Kind::Sequence, {static_cast<uint16_t>(index + 1)}});
        nodes.push_back({200 + i, i == 31 ? Kind::Chase : Kind::Idle, {}, false, 0, 500});
    }
    std::string error;
    REQUIRE_MESSAGE(validateAiTree(tree.value(), error), error);
    REQUIRE(brain.ruleCooldownMs.size() == 32);
    brain.ruleCooldownMs.fill(Fixed::fromInt(1000));
    brain.ruleCooldownMs[31] = {};
    brain.alerted = true;
    brain.target = hero;
    ecs.singleton<WorldClock>().dtMs = Fixed::fromInt(20);
    ecs.get<TransformComponent>(hero).position = ecs.get<TransformComponent>(monster).position;
    ecs.get<TransformComponent>(hero).position.x += Fixed::fromInt(300);
    ai::rules::updateAgent(world, monster);
    CHECK(brain.movingRule == 31);
    CHECK(brain.lastAction == ai::AiAction::Chase);
    CHECK(ecs.get<IntentComponent>(monster).move.mode == MoveMode::Walk);
    CHECK(brain.ruleCooldownMs[30] == Fixed::fromInt(980));
    CHECK(brain.ruleCooldownMs[31] == Fixed::fromInt(500));

    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    auto& saved = restored.ecs().get<AiBrainComponent>(monster);
    CHECK(saved.movingRule == 31);
    CHECK(saved.ruleCooldownMs[31] == Fixed::fromInt(500));
    CHECK(restored.hash() == world.hash());
    saved.ruleCooldownMs[31] = {};
    CHECK(restored.hash() != world.hash());
    saved.ruleCooldownMs[31] = Fixed::fromInt(500);
    ai::rules::updateAgent(world, monster);
    ai::rules::updateAgent(restored, monster);
    CHECK(saved.ruleCooldownMs[31] == Fixed::fromInt(480));
    CHECK(saved.movingRule == 31);
    CHECK(restored.hash() == world.hash());
}

TEST_CASE("ai prepares ordered candidates before same-frame movement fallback")
{
    auto world = makeAiWorld();
    const Entity hero = roleByConfig(world, 101);
    const Entity monster = findMonster(world);
    REQUIRE(hero.value != 0);
    REQUIRE(monster.value != 0);
    ai::rules::ensureBrain(world, monster, 1);
    auto& brain = world.ecs().get<AiBrainComponent>(monster);
    brain.alerted = true;
    brain.target = hero;
    brain.skillIntervalMs = {{}, {}};
    auto& book = world.ecs().get<SkillBookComponent>(monster);
    const int32_t normal = book.find({SkillEntryKind::Monster, 0}, 1);
    REQUIRE(normal != kNoSkill);
    const auto original = book.skills[static_cast<size_t>(normal)];
    const auto& gates = conf::Config::instance().table<conf::battle::SkillAiDef>();
    REQUIRE_FALSE(gates.empty());
    test::ScopedConfigOverride gateOverride(gates.front());
    auto& gate = gateOverride.value();
    gate.mustAll = {-1};
    gate.mustAny = {-1};
    gate.checkCd = 123;
    gate.prob = 0;
    test::ScopedConfigOverride aiOverride(conf::Config::instance().getById<conf::battle::AiDef>(brain.aiId));
    auto& row = aiOverride.value();
    row.skillIds = {{original.configId}, {original.configId}};
    row.skillPriorityLevel = {{1}, {2}};
    row.skillPriorityLevelCd = {{77}, {88}};
    row.chaseScopeX = {10, 20};
    row.chaseScopeZ = {0, 0};
    book.entries = {{SkillEntryKind::Monster, 0}, {SkillEntryKind::Monster, 1}};
    book.skills = {original, original};
    for (size_t index = 0; index < book.skills.size(); ++index)
    {
        auto& skill = book.skills[index];
        skill.slot = static_cast<int32_t>(index);
        skill.aiConfigId = gate.id;
        skill.aiLoadCd = {};
        skill.aiCheckCd = {};
        skill.aiUseCount = 2;
    }
    world.ecs().get<TransformComponent>(hero).position = world.ecs().get<TransformComponent>(monster).position;
    world.ecs().get<TransformComponent>(hero).position.x += Fixed::fromInt(300);
    auto& intent = world.ecs().get<IntentComponent>(monster);

    SUBCASE("all zero-probability candidates fall through to chase in the same frame")
    {
        ai::rules::updateAgent(world, monster);
        CHECK(intent.aiCastCandidateCount == 0);
        CHECK(intent.move.mode == MoveMode::Walk);
        CHECK(brain.lastAction == ai::AiAction::Chase);
        for (const auto& skill : book.skills)
        {
            CHECK(skill.aiCheckCd == Fixed::fromInt(gate.checkCd));
            CHECK(skill.aiUseCount == 2);
        }
        CHECK(brain.skillIntervalMs[0] == Fixed{});
        CHECK(brain.skillIntervalMs[1] == Fixed{});
    }
    SUBCASE("unavailable candidates fall through without consuming attempts")
    {
        for (auto& skill : book.skills)
        {
            skill.releaseCount = 0;
            skill.cd = Fixed::fromInt(1000);
        }
        ai::rules::updateAgent(world, monster);
        CHECK(intent.aiCastCandidateCount == 0);
        CHECK(brain.lastAction == ai::AiAction::Chase);
        for (const auto& skill : book.skills)
            CHECK(skill.aiCheckCd == Fixed{});
    }
    SUBCASE("a castable candidate is prepared once in priority order and then committed")
    {
        gate.prob = 100;
        ai::rules::updateAgent(world, monster);
        REQUIRE(intent.aiCastCandidateCount == 1);
        CHECK(intent.aiCastCandidates[0] == 1);
        CHECK(book.skills[1].aiUseCount == 1);
        CHECK(book.skills[0].aiUseCount == 2);
        CHECK(brain.skillIntervalMs[1] == Fixed::fromInt(88));
        runSkillRequest(world);
        CHECK(world.ecs().get<SkillCastComponent>(monster).skill == 1);
        CHECK(book.skills[1].aiUseCount == 1);
        CHECK(intent.aiCastCandidateCount == 0);
    }
    SUBCASE("a pending hit blocks commit but does not skip the AI attempt")
    {
        gate.prob = 100;
        world.ecs().get<HitStateComponent>(monster).pendingHitDefId = 1;
        ai::rules::updateAgent(world, monster);
        REQUIRE(intent.aiCastCandidateCount == 1);
        CHECK(book.skills[1].aiUseCount == 1);
        CHECK(book.skills[1].aiCheckCd == Fixed::fromInt(gate.checkCd));
        runSkillRequest(world);
        CHECK(world.ecs().get<SkillCastComponent>(monster).skill == kNoSkill);
        CHECK(book.skills[1].aiUseCount == 1);
        CHECK(intent.aiCastCandidateCount == 0);
    }
}

TEST_CASE("ai monster facing stays on the player while chasing and backing up")
{
    World world          = makeAiWorld();
    const Entity hero    = roleByConfig(world, 101);
    const Entity monster = findMonster(world);
    REQUIRE(hero.value != 0);
    REQUIRE(monster.value != 0);
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
    REQUIRE(world.ecs().has<AiBrainComponent>(monster));

    auto& brain = world.ecs().get<AiBrainComponent>(monster);
    brain.alerted         = true;
    brain.target          = hero;
    brain.skillIntervalMs = {Fixed::fromInt(60000)};
    clearSkillAiLoad(world, monster);

    const auto* ai = conf::Config::instance().find<conf::battle::AiDef>(brain.aiId);
    REQUIRE(ai != nullptr);
    const int32_t chaseMin = ai->chaseScopeX.size() >= 1 ? ai->chaseScopeX[0] : 80;
    const int32_t chaseMax = ai->chaseScopeX.size() >= 2 ? ai->chaseScopeX[1] : 200;

    auto runFacing = [&](int32_t offsetX) {
        auto& monsterPos = world.ecs().get<TransformComponent>(monster).position;
        world.ecs().get<TransformComponent>(hero).position = monsterPos;
        world.ecs().get<TransformComponent>(hero).position.x += Fixed::fromInt(offsetX);
        int32_t lastToward = 0;
        bool flipped       = false;
        for (int frame = 0; frame < 120; ++frame)
        {
            world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
            const auto& transform = world.ecs().get<TransformComponent>(monster);
            const auto& heroPos   = world.ecs().get<TransformComponent>(hero).position;
            const Fixed dx        = heroPos.x - transform.position.x;
            if (dx == Fixed{})
                continue;
            const int32_t expected = dx > Fixed{} ? 1 : -1;
            CHECK(transform.towardX == expected);
            if (lastToward != 0 && transform.towardX != lastToward)
                flipped = true;
            lastToward = transform.towardX;
        }
        CHECK_FALSE(flipped);
    };

    runFacing(chaseMax + 80);
    runFacing((chaseMin + chaseMax) / 2);
    runFacing(std::max(20, chaseMin / 2));
}

TEST_CASE("ai SkillAi oppDisX blocks out-of-range attacks and allows in-range ones")
{
    World world          = makeAiWorld();
    const Entity hero    = roleByConfig(world, 101);
    const Entity monster = findMonster(world);
    REQUIRE(hero.value != 0);
    REQUIRE(monster.value != 0);
    ai::rules::ensureBrain(world, monster, 1);
    auto& brain = world.ecs().get<AiBrainComponent>(monster);
    brain.alerted = true;
    brain.target  = hero;
    for (auto& interval : brain.skillIntervalMs)
        interval = {};
    if (brain.skillIntervalMs.empty())
        brain.skillIntervalMs.push_back({});

    auto& book = world.ecs().get<SkillBookComponent>(monster);
    REQUIRE_FALSE(book.skills.empty());
    const conf::battle::SkillAiDef* row = nullptr;
    for (const auto& item : conf::Config::instance().table<conf::battle::SkillAiDef>())
    {
        if (item.oppDisX.size() < 2 || item.prob <= 0)
            continue;
        bool hasDisX = false;
        bool extra   = false;
        for (const int32_t cond : item.mustAll)
        {
            hasDisX |= cond == 1;
            extra |= cond != -1 && cond != 1;
        }
        for (const int32_t cond : item.mustAny)
        {
            hasDisX |= cond == 1;
            extra |= cond != -1 && cond != 1;
        }
        if (hasDisX && !extra)
        {
            row = &item;
            break;
        }
        if (hasDisX && row == nullptr)
            row = &item;
    }
    REQUIRE(row != nullptr);
    REQUIRE(row->oppDisX.size() >= 2);
    for (auto& skill : book.skills)
    {
        skill::rules::initSkillAiRuntime(world, monster, skill, row->id, true);
        skill.aiLoadCd  = {};
        skill.aiCheckCd = {};
    }

    DrawPolicy policy;
    world.setDrawPolicy(&policy);
    auto& monsterTransform = world.ecs().get<TransformComponent>(monster);
    auto& heroTransform    = world.ecs().get<TransformComponent>(hero);
    world.ecs().get<IntentComponent>(monster).target = hero;

    const int32_t far = row->oppDisX[1] + 400;
    heroTransform.position = monsterTransform.position;
    heroTransform.position.x += Fixed::fromInt(far);
    CHECK(skill::rules::queryCastAvailability(world, monster, 0, CastSource::AiDirect) == skill::rules::CastAvailability::SkillAiRejected);
    clearSkillAiLoad(world, monster);
    ai::rules::updateAgent(world, monster);
    CHECK(world.ecs().get<IntentComponent>(monster).aiCastCandidateCount == 0);

    const int32_t mid = (row->oppDisX[0] + row->oppDisX[1]) / 2;
    heroTransform.position = monsterTransform.position;
    heroTransform.position.x += Fixed::fromInt(std::max(1, mid));
    for (auto& interval : brain.skillIntervalMs)
        interval = {};
    clearSkillAiLoad(world, monster);
    CHECK(skill::rules::queryCastAvailability(world, monster, 0, CastSource::AiDirect) == skill::rules::CastAvailability::Ok);
    clearSkillAiLoad(world, monster);
    ai::rules::updateAgent(world, monster);
    CHECK(world.ecs().get<IntentComponent>(monster).aiCastCandidateCount > 0);
}
