#include "doctest.h"
#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/MotionPlayer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/role/RoleSpawn.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/skill/LoadoutRules.h"

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 单英雄使用真实动作及行走系统，房间导演不参与拾取用例。
World makeGoodsWorld()
{
    buff_test::loadAssets();
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.mode      = WorldMode::Battle;
    setup.roomId    = 2010101;
    setup.seed      = 31;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.slot  = 0;
    player.level = 1;
    player.camp  = static_cast<int32_t>(EntityCamp::Our);
    player.isAi  = false;
    setup.players.push_back(player);
    World world;
    REQUIRE(world.init(setup));
    RoleSpawnParams params;
    params.roleId     = player.roleId;
    params.level      = player.level;
    params.camp       = player.camp;
    params.playerSlot = player.slot;
    params.position   = {Fixed::fromInt(500), {}, Fixed::fromInt(130)};
    role::rules::spawnRole(world, params);
    life::rules::spawnFlush(world, SpawnStage::Room);
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
    return world;
}

// 取测试世界的唯一玩家。
Entity heroIn(World& world)
{
    return world.ecs().singleton<PlayerSlots>().entities.at(0);
}

// 药品实体提供真实的 stand、spurt、death 动作。
const conf::GoodsConfig& goodsConfig()
{
    const auto& config = conf::Config::instance();
    return config.get<conf::GoodsConfig>(config.goodsDropId(conf::GoodsDropRole::HpPotion));
}

// 关闭奖励和出生声音以隔离拾取用例；出生用例单独启用声音。
void disableEffects(conf::GoodsConfig& row)
{
    row.buffId           = -1;
    row.specialabilityId = -1;
    row.summonId         = -1;
    row.soundDrop        = 0;
    row.relativePosition = {0, 0, 0};
}

// 在指定位置生成已经落地的物品。
Entity spawnIdleGoods(World& world, const FixedVec3& position)
{
    TransformComponent transform;
    transform.position = position;
    const Entity goods = room::rules::spawnGoods(world, goodsConfig().id, transform, false);
    REQUIRE(world.ecs().alive(goods));
    return goods;
}

// 只统计指定实体和资源的声音事实。
size_t soundCount(const World& world, Entity entity, int32_t soundId)
{
    const auto& cues = world.ecs().singleton<EventQueue<CueEvent>>().items;
    return std::count_if(cues.begin(), cues.end(), [&](const CueEvent& cue) {
        return cue.entity == entity && cue.kind == CueKind::Sound && cue.id == soundId;
    });
}

// 所有出生入口共享阶段动作和一次性的掉落声音。
void checkGoodsBirth(const World& world, Entity goods, GoodsPhase phase, const char* motionName, int32_t soundId)
{
    REQUIRE(world.ecs().alive(goods));
    const auto& state = world.ecs().get<GoodsStateComponent>(goods);
    CHECK(state.phase == phase);
    CHECK(state.collector.value == 0);
    const auto& motion = world.ecs().get<MotionStateComponent>(goods);
    CHECK(motion.motionName == motionName);
    CHECK(motion.loop);
    CHECK(motion.playing);
    CHECK(motion.entryId.empty());
    CHECK(motion.timeMs == Fixed{});
    CHECK(motion.rate == Fixed::fromInt(1));
    CHECK(motion.completedLoops == 0);
    CHECK_FALSE(motion.completedThisFrame);
    CHECK(soundCount(world, goods, soundId) == 1);
}
}  // namespace

TEST_CASE("goods: room load initializes preset goods with stand and one drop sound each")
{
    World world = makeGoodsWorld();
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    auto& row = goodsOverride.value();
    disableEffects(row);
    row.soundDrop = 78;
    conf::RoomConfig placement;
    placement.goodIds     = {row.id, row.id};
    placement.goodPos     = {{1000, 130}, {1300, 150}};
    placement.goodVectorX = {1, -1};
    auto expectedRandom = world.ecs().singleton<RngState>().random;
    room::rules::load(world, placement);
    std::vector<Entity> goods;
    world.ecs().each<GoodsStateComponent>([&](Entity entity, const GoodsStateComponent&) { goods.push_back(entity); });
    REQUIRE(goods.size() == placement.goodIds.size());
    for (size_t i = 0; i < goods.size(); ++i)
    {
        checkGoodsBirth(world, goods[i], GoodsPhase::Idle, "stand", row.soundDrop);
        const auto& transform = world.ecs().get<TransformComponent>(goods[i]);
        CHECK(transform.position.x == Fixed::fromInt(placement.goodPos[i][0]));
        CHECK(transform.position.z == Fixed::fromInt(placement.goodPos[i][1]));
        CHECK(transform.towardX == placement.goodVectorX[i]);
    }
    life::rules::spawnFlush(world, SpawnStage::Room);
    runInteract(world);
    CHECK(world.ecs().singleton<EventQueue<CueEvent>>().size() == goods.size());
    for (const Entity entity : goods)
        CHECK(soundCount(world, entity, row.soundDrop) == 1);
    auto actualRandom = world.ecs().singleton<RngState>().random;
    CHECK(actualRandom.next() == expectedRandom.next());
}

TEST_CASE("goods: direct common spawn initializes Idle and Spurt once without extra RNG draws")
{
    World world = makeGoodsWorld();
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    auto& row = goodsOverride.value();
    disableEffects(row);
    row.soundDrop = 78;
    bool spurt = false;
    SUBCASE("Idle") {}
    SUBCASE("Spurt") { spurt = true; }
    auto expectedRandom = world.ecs().singleton<RngState>().random;
    FixedVec3 expectedVelocity;
    if (spurt)
        expectedVelocity = {expectedRandom.randomF("-0.3"_fx, "0.3"_fx), "0.8"_fx,
                            expectedRandom.randomF("-0.16"_fx, "0.16"_fx)};
    TransformComponent transform;
    transform.position = {Fixed::fromInt(1000), {}, Fixed::fromInt(130)};
    const Entity goods = room::rules::spawnGoods(world, row.id, transform, spurt);
    checkGoodsBirth(world, goods, spurt ? GoodsPhase::Spurt : GoodsPhase::Idle, spurt ? "spurt" : "stand", row.soundDrop);
    const auto& velocity = world.ecs().get<GoodsStateComponent>(goods).velocity;
    CHECK(velocity.x == expectedVelocity.x);
    CHECK(velocity.y == expectedVelocity.y);
    CHECK(velocity.z == expectedVelocity.z);
    life::rules::spawnFlush(world, SpawnStage::Lifecycle);
    runInteract(world);
    runInteract(world);
    CHECK(world.ecs().singleton<EventQueue<CueEvent>>().size() == 1);
    CHECK(soundCount(world, goods, row.soundDrop) == 1);
    auto actualRandom = world.ecs().singleton<RngState>().random;
    CHECK(actualRandom.next() == expectedRandom.next());
}

TEST_CASE("goods: walking Hero body overlap starts collection without attack contacts")
{
    World world = makeGoodsWorld();
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    disableEffects(goodsOverride.value());
    const Entity hero = heroIn(world);
    // 关闭攻击碰撞掩码，仍走完整行走调度，确保拾取不依赖攻击框。
    world.ecs().get<IdentityComponent>(hero).hostileMask = kNoCamp;
    const auto start = world.ecs().get<TransformComponent>(hero).position;
    auto position = start;
    position.x += Fixed::fromInt(150);
    const Entity goods = spawnIdleGoods(world, position);
    REQUIRE_FALSE(world.ecs().get<HitboxesComponent>(hero).damage.empty());
    runCollision(world);
    REQUIRE(world.ecs().singleton<EventQueue<ContactEvent>>().empty());
    runInteract(world);
    CHECK(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Idle);

    for (int i = 0; i < 120 && world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Idle; ++i)
    {
        PlayerInput walking;
        walking.slot      = 0;
        walking.direction = InputDirection::Right;
        world.tick(FrameInput{world.frame() + 1, {walking}, {}, {}});
    }
    REQUIRE(world.ecs().alive(goods));
    const auto& state = world.ecs().get<GoodsStateComponent>(goods);
    CHECK(state.phase == GoodsPhase::Collect);
    CHECK(state.collector == hero);
    CHECK(world.ecs().get<TransformComponent>(hero).position.x > start.x);
    runCollision(world);
    CHECK(world.ecs().singleton<EventQueue<ContactEvent>>().empty());
    CHECK_FALSE(world.ecs().has<DespawningComponent>(goods));
    CHECK(world.ecs().get<MotionStateComponent>(goods).motionName == "death");
}

TEST_CASE("goods: admission rejects nonHero inactive dead and unavailable entities")
{
    World world = makeGoodsWorld();
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    disableEffects(goodsOverride.value());
    const Entity hero = heroIn(world);
    const Entity goods = spawnIdleGoods(world, world.ecs().get<TransformComponent>(hero).position);
    auto& state = world.ecs().get<GoodsStateComponent>(goods);
    auto& ecs = world.ecs();
    SUBCASE("player slot does not make a monster eligible")
    {
        ecs.get<IdentityComponent>(hero).roleType = EntityRoleType::kMonster;
        REQUIRE(ecs.get<IdentityComponent>(hero).playerSlot.has_value());
    }
    SUBCASE("inactive Hero") { ecs.add(hero, InactiveComponent{}); }
    SUBCASE("despawning Hero") { ecs.add(hero, DespawningComponent{}); }
    SUBCASE("dead Hero health flag") { ecs.get<HealthComponent>(hero).dead = true; }
    SUBCASE("zero HP Hero with an explicit death fact")
    {
        ecs.get<HealthComponent>(hero).hp = {};
        ecs.get<HealthComponent>(hero).dead = true;
    }
    SUBCASE("Hero death state") { ecs.get<RoleStateComponent>(hero).state = RoleStateId::Death; }
    SUBCASE("Hero pending death") { ecs.get<RoleStateComponent>(hero).deathRequested = true; }
    SUBCASE("inactive goods") { ecs.add(goods, InactiveComponent{}); }
    SUBCASE("despawning goods") { ecs.add(goods, DespawningComponent{}); }
    SUBCASE("Spurt goods")
    {
        state.phase = GoodsPhase::Spurt;
        state.velocity.y = "0.8"_fx;
    }
    SUBCASE("Collect goods") { state.phase = GoodsPhase::Collect; }
    const auto phase = state.phase;
    ecs.singleton<EventQueue<ContactEvent>>().push({hero, goods, ContactPhase::Began, {}});
    runInteract(world);
    CHECK(state.phase == phase);
    CHECK(state.collector.value == 0);
    CHECK(soundCount(world, goods, goodsConfig().soundPick) == 0);
    CHECK(ecs.singleton<EventQueue<DespawnRequest>>().empty());
}

TEST_CASE("S5a death facts: goods admit living zero HP and reject dead positive HP")
{
    bool dead = false;
    bool zeroHp = true;
    SUBCASE("zero HP living collector") {}
    SUBCASE("positive HP dead collector") { dead = true; zeroHp = false; }
    SUBCASE("healthy collector control") { zeroHp = false; }
    World world = makeGoodsWorld();
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    disableEffects(goodsOverride.value());
    goodsOverride.value().soundPick = 77;
    const Entity hero = heroIn(world);
    auto& health = world.ecs().get<HealthComponent>(hero);
    health.hp = zeroHp ? Fixed{} : health.maxHp;
    health.dead = dead;
    const Entity goods = spawnIdleGoods(world, world.ecs().get<TransformComponent>(hero).position);
    runInteract(world);
    const auto& state = world.ecs().get<GoodsStateComponent>(goods);
    CHECK(state.phase == (dead ? GoodsPhase::Idle : GoodsPhase::Collect));
    CHECK(state.collector == (dead ? Entity{} : hero));
    CHECK(soundCount(world, goods, goodsConfig().soundPick) == (dead ? 0u : 1u));
    CHECK(world.ecs().singleton<EventQueue<DespawnRequest>>().empty());
    runInteract(world);
    CHECK(state.phase == (dead ? GoodsPhase::Idle : GoodsPhase::Collect));
    CHECK(soundCount(world, goods, goodsConfig().soundPick) == (dead ? 0u : 1u));
}

TEST_CASE("goods: destroyed handles cannot collect through stale contacts")
{
    World world = makeGoodsWorld();
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    disableEffects(goodsOverride.value());
    const Entity hero = heroIn(world);
    const Entity goods = spawnIdleGoods(world, world.ecs().get<TransformComponent>(hero).position);
    SUBCASE("destroyed Hero") { world.ecs().destroy(hero); }
    SUBCASE("destroyed goods") { world.ecs().destroy(goods); }
    world.ecs().flushDestroyed();
    world.ecs().singleton<EventQueue<ContactEvent>>().push({hero, goods, ContactPhase::Began, {}});
    runInteract(world);
    if (world.ecs().alive(goods))
        CHECK(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Idle);
    CHECK(soundCount(world, goods, goodsConfig().soundPick) == 0);
    CHECK(world.ecs().singleton<EventQueue<DespawnRequest>>().empty());
}

TEST_CASE("goods: pickup volume requires positive overlap on all three world axes")
{
    World world = makeGoodsWorld();
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    disableEffects(goodsOverride.value());
    const Entity hero = heroIn(world);
    auto& heroBoxes = world.ecs().get<HitboxesComponent>(hero);
    REQUIRE_FALSE(heroBoxes.damage.empty());
    const WorldBox body = heroBoxes.damage.front();
    heroBoxes.damage = {body};
    heroBoxes.radius = {};
    const Fixed radius = Fixed::fromInt(goodsConfig().radius);
    REQUIRE(radius > Fixed{});
    FixedVec3 position{body.pos.x + body.size.x / Fixed::fromInt(2), body.pos.z,
                       body.pos.y + body.size.y / Fixed::fromInt(2)};
    const Entity goods = spawnIdleGoods(world, position);
    auto& transform = world.ecs().get<TransformComponent>(goods);
    transform.position = position;
    transform.scale = Fixed::fromInt(3);
    Fixed* boundary = nullptr;
    SUBCASE("horizontal edge")
    {
        transform.position.x = body.pos.x + body.size.x + radius;
        boundary = &transform.position.x;
    }
    SUBCASE("depth edge")
    {
        transform.position.z = body.pos.y + body.size.y + radius;
        boundary = &transform.position.z;
    }
    SUBCASE("height edge")
    {
        transform.position.y = body.pos.z + body.size.z;
        boundary = &transform.position.y;
    }
    REQUIRE(boundary != nullptr);
    world.ecs().singleton<EventQueue<ContactEvent>>().push({hero, goods, ContactPhase::Began, {}});
    runInteract(world);
    CHECK(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Idle);
    *boundary -= Fixed::fromRaw(1);
    runInteract(world);
    CHECK(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Collect);
}

TEST_CASE("goods: buff ability sound and friendly summon apply once across repeated overlaps and contacts")
{
    using namespace conf::battle;
    World world = makeGoodsWorld();
    buff_test::BuffDefGuard buffs;
    buff_test::AbilityDefGuard abilities;
    auto buff = buff_test::makeBuff(buff_test::nextBuffId());
    buff.onEnter.push_back(buff_test::resourceOp(ResourceId::Hp, buff_test::constVal(Fixed::fromInt(7))));
    const int32_t buffId = buffs.add(buff);
    AbilityDef ability;
    ability.id          = buff_test::nextAbilityId();
    ability.events      = {TriggerPoint::InitAbility};
    ability.probability = Fixed::fromInt(100);
    ability.intervalSec = Fixed::fromInt(-1);
    ability.subType     = -1;
    BuffOp abilitySound;
    abilitySound.kind = BuffOpKind::Sound;
    abilitySound.i0   = 79;
    ability.ops.push_back(abilitySound);
    const int32_t abilityId = abilities.add(ability);
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    auto& row = goodsOverride.value();
    disableEffects(row);
    row.buffId           = buffId;
    row.specialabilityId = abilityId;
    row.soundPick        = 77;
    const auto& roles = conf::Config::instance().table<RoleDef>();
    const auto summon = std::find_if(roles.begin(), roles.end(), [](const RoleDef& role) {
        return static_cast<EntityRoleType>(role.roleType) == EntityRoleType::kSummon;
    });
    REQUIRE(summon != roles.end());
    row.summonId = summon->id;
    const Entity hero = heroIn(world);
    auto& health = world.ecs().get<HealthComponent>(hero);
    health.hp = health.maxHp / Fixed::fromInt(2);
    const Fixed initialHp = health.hp;
    const auto buffSerial = world.ecs().get<BuffListComponent>(hero).nextSerial;
    const auto abilitySerial = world.ecs().get<AbilityListComponent>(hero).nextSerial;
    auto& boxes = world.ecs().get<HitboxesComponent>(hero);
    REQUIRE_FALSE(boxes.damage.empty());
    boxes.damage.push_back(boxes.damage.front());
    const Entity goods = spawnIdleGoods(world, world.ecs().get<TransformComponent>(hero).position);
    auto& contacts = world.ecs().singleton<EventQueue<ContactEvent>>();
    contacts.push({hero, goods, ContactPhase::Began, {}});
    contacts.push({goods, hero, ContactPhase::Continue, {}});
    runInteract(world);
    REQUIRE(world.ecs().get<GoodsStateComponent>(goods).collector == hero);
    CHECK(health.hp == initialHp + Fixed::fromInt(7));
    auto& motion = world.ecs().get<MotionStateComponent>(goods);
    motion.timeMs = Fixed::fromInt(10);
    runInteract(world);
    runInteract(world);
    CHECK(motion.timeMs == Fixed::fromInt(10));
    CHECK(health.hp == initialHp + Fixed::fromInt(7));
    CHECK(buff_test::stackOf(world, hero, buffId) == 1);
    CHECK(world.ecs().get<BuffListComponent>(hero).nextSerial == buffSerial + 1);
    CHECK(world.ecs().get<AbilityListComponent>(hero).nextSerial == abilitySerial + 1);
    CHECK(soundCount(world, hero, abilitySound.i0) == 1);
    CHECK(soundCount(world, goods, row.soundPick) == 1);
    const auto& spawns = world.ecs().singleton<EventQueue<SpawnRequest>>().items;
    REQUIRE(spawns.size() == 1);
    CHECK(spawns.front().configId == row.summonId);
    CHECK(spawns.front().owner == hero);
    CHECK(spawns.front().camp == static_cast<int32_t>(world.ecs().get<IdentityComponent>(hero).camp));
    CHECK(spawns.front().level == world.ecs().get<IdentityComponent>(hero).level);
    CHECK(spawns.front().towardX == world.ecs().get<TransformComponent>(hero).towardX);
    const auto& position = world.ecs().get<TransformComponent>(goods).position;
    CHECK(spawns.front().position.x == position.x);
    CHECK(spawns.front().position.y == position.y);
    CHECK(spawns.front().position.z == position.z);
}

TEST_CASE("goods: overlapping Heroes admit in deterministic creation order")
{
    World world = makeGoodsWorld();
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    disableEffects(goodsOverride.value());
    const Entity first = heroIn(world);
    const Entity second = buff_test::spawnActor(world, static_cast<int32_t>(EntityRoleType::kHero),
                                               static_cast<int32_t>(EntityCamp::Our), 0);
    world.ecs().add(second, world.ecs().get<HitboxesComponent>(first));
    const Entity goods = spawnIdleGoods(world, world.ecs().get<TransformComponent>(first).position);
    runInteract(world);
    CHECK(world.ecs().get<GoodsStateComponent>(goods).collector == first);
}

TEST_CASE("goods: dropped goods play spurt and one drop sound then stand after bouncing")
{
    World world = makeGoodsWorld();
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    auto& row = goodsOverride.value();
    disableEffects(row);
    row.soundDrop = 78;
    SpawnRequest request;
    request.kind     = SpawnKind::Goods;
    request.configId = row.id;
    request.position = {Fixed::fromInt(1000), {}, Fixed::fromInt(130)};
    auto expectedRandom = world.ecs().singleton<RngState>().random;
    const Fixed velocityX = expectedRandom.randomF("-0.3"_fx, "0.3"_fx);
    const Fixed velocityZ = expectedRandom.randomF("-0.16"_fx, "0.16"_fx);
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(request);
    life::rules::spawnFlush(world, SpawnStage::Lifecycle);
    life::rules::spawnFlush(world, SpawnStage::Lifecycle);
    const auto& spawned = world.ecs().singleton<EventQueue<SpawnEvent>>().items;
    REQUIRE(spawned.size() == 1);
    const Entity goods = spawned.front().entity;
    checkGoodsBirth(world, goods, GoodsPhase::Spurt, "spurt", row.soundDrop);
    auto& state = world.ecs().get<GoodsStateComponent>(goods);
    auto& motion = world.ecs().get<MotionStateComponent>(goods);
    CHECK(state.velocity.x == velocityX);
    CHECK(state.velocity.y == "0.8"_fx);
    CHECK(state.velocity.z == velocityZ);
    CHECK(world.ecs().singleton<EventQueue<CueEvent>>().size() == 1);
    auto actualRandom = world.ecs().singleton<RngState>().random;
    CHECK(actualRandom.next() == expectedRandom.next());
    motion.entryId            = "stale";
    motion.timeMs             = Fixed::fromInt(9999);
    motion.rate               = Fixed::fromInt(3);
    motion.playing            = false;
    motion.completedLoops     = 5;
    motion.completedThisFrame = true;
    bool airborne = false;
    bool bounced = false;
    for (int i = 0; i < 120 && state.phase == GoodsPhase::Spurt; ++i)
    {
        const Fixed falling = state.velocity.y;
        runInteract(world);
        const auto& position = world.ecs().get<TransformComponent>(goods).position;
        airborne |= position.y > Fixed{};
        bounced |= falling < Fixed{} && state.velocity.y > Fixed{};
    }
    CHECK(airborne);
    CHECK(bounced);
    CHECK(state.phase == GoodsPhase::Idle);
    CHECK(state.velocity.x == Fixed{});
    CHECK(state.velocity.y == Fixed{});
    CHECK(state.velocity.z == Fixed{});
    CHECK(world.ecs().get<TransformComponent>(goods).position.y == Fixed{});
    CHECK(motion.motionName == "stand");
    CHECK(motion.loop);
    CHECK(motion.entryId.empty());
    CHECK(motion.timeMs == Fixed{});
    CHECK(motion.rate == Fixed::fromInt(1));
    CHECK(motion.playing);
    CHECK(motion.completedLoops == 0);
    CHECK_FALSE(motion.completedThisFrame);
    runInteract(world);
    CHECK(soundCount(world, goods, row.soundDrop) == 1);
}

TEST_CASE("goods: collection resets motion and despawns once after logical death completion")
{
    World world = makeGoodsWorld();
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    disableEffects(goodsOverride.value());
    const Entity hero = heroIn(world);
    auto position = world.ecs().get<TransformComponent>(hero).position;
    position.x += Fixed::fromInt(400);
    const Entity goods = spawnIdleGoods(world, position);
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
    REQUIRE(world.ecs().alive(goods));
    auto& motion = world.ecs().get<MotionStateComponent>(goods);
    REQUIRE(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Idle);
    world.ecs().get<TransformComponent>(goods).position = world.ecs().get<TransformComponent>(hero).position;
    motion.entryId            = "stale";
    motion.timeMs             = Fixed::fromInt(9999);
    motion.rate               = Fixed::fromInt(3);
    motion.playing            = false;
    motion.completedLoops     = 4;
    motion.completedThisFrame = true;
    runInteract(world);
    REQUIRE(motion.motionName == "death");
    CHECK(motion.entryId.empty());
    CHECK(motion.timeMs == Fixed{});
    CHECK(motion.rate == Fixed::fromInt(1));
    CHECK_FALSE(motion.loop);
    CHECK(motion.playing);
    CHECK(motion.completedLoops == 0);
    CHECK_FALSE(motion.completedThisFrame);
    CHECK_FALSE(world.ecs().has<DespawningComponent>(goods));
    MotionPlayer player;
    REQUIRE(player.bind(motion.motionFile));
    REQUIRE(player.play("death", "", false));
    const Fixed duration = Fixed::fromInt(player.getDurationMs());
    REQUIRE(duration > world.ecs().singleton<WorldClock>().dtMs);
    int steps = 0;
    while (motion.completedLoops == 0 && steps++ < 120)
    {
        runAnimation(world);
        const bool completed = motion.completedLoops > 0;
        runInteract(world);
        CHECK(world.ecs().alive(goods));
        CHECK(world.ecs().has<DespawningComponent>(goods) == completed);
        CHECK(world.ecs().singleton<EventQueue<DespawnRequest>>().size() == (completed ? 1 : 0));
    }
    REQUIRE(motion.completedLoops == 1);
    CHECK(motion.timeMs == duration);
    runInteract(world);
    runInteract(world);
    REQUIRE(world.ecs().singleton<EventQueue<DespawnRequest>>().size() == 1);
    CHECK(world.ecs().singleton<EventQueue<DespawnRequest>>().items.front().reason == DespawnReason::ClipEnd);
    runDespawn(world);
    const auto& despawns = world.ecs().singleton<EventQueue<DespawnEvent>>().items;
    CHECK(std::count_if(despawns.begin(), despawns.end(), [goods](const auto& event) { return event.entity == goods; }) == 1);
    runFlush(world);
    CHECK_FALSE(world.ecs().alive(goods));
}

TEST_CASE("goods: collection clone and snapshot continue identically through removal")
{
    using namespace conf::battle;
    World world = makeGoodsWorld();
    buff_test::BuffDefGuard buffs;
    buff_test::AbilityDefGuard abilities;
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    auto& row = goodsOverride.value();
    disableEffects(row);
    row.buffId = buffs.add(buff_test::makeBuff(buff_test::nextBuffId()));
    AbilityDef ability;
    ability.id           = buff_test::nextAbilityId();
    ability.subType      = -1;
    ability.intervalSec  = Fixed::fromInt(-1);
    row.specialabilityId = abilities.add(ability);
    const Entity hero = heroIn(world);
    const Entity goods = spawnIdleGoods(world, world.ecs().get<TransformComponent>(hero).position);
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
    REQUIRE(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Collect);
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
    REQUIRE(world.ecs().alive(goods));
    REQUIRE(world.ecs().get<MotionStateComponent>(goods).timeMs > Fixed{});
    const auto buffSerial = world.ecs().get<BuffListComponent>(hero).nextSerial;
    const auto abilitySerial = world.ecs().get<AbilityListComponent>(hero).nextSerial;
    World cloned = world.clone();
    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    REQUIRE(cloned.hash() == world.hash());
    REQUIRE(restored.hash() == world.hash());
    for (int i = 0; i < 120 && world.ecs().alive(goods); ++i)
    {
        const FrameInput input{world.frame() + 1, {}, {}, {}};
        world.tick(input);
        cloned.tick(input);
        restored.tick(input);
        CHECK(cloned.hash() == world.hash());
        CHECK(restored.hash() == world.hash());
        CHECK(cloned.ecs().alive(goods) == world.ecs().alive(goods));
        CHECK(restored.ecs().alive(goods) == world.ecs().alive(goods));
        if (world.ecs().alive(goods))
        {
            CHECK(world.ecs().get<GoodsStateComponent>(goods).collector == hero);
            CHECK_FALSE(world.ecs().has<DespawningComponent>(goods));
        }
    }
    CHECK_FALSE(world.ecs().alive(goods));
    CHECK(world.ecs().get<BuffListComponent>(hero).nextSerial == buffSerial);
    CHECK(world.ecs().get<AbilityListComponent>(hero).nextSerial == abilitySerial);
    CHECK(cloned.ecs().get<BuffListComponent>(hero).nextSerial == buffSerial);
    CHECK(cloned.ecs().get<AbilityListComponent>(hero).nextSerial == abilitySerial);
    CHECK(restored.ecs().get<BuffListComponent>(hero).nextSerial == buffSerial);
    CHECK(restored.ecs().get<AbilityListComponent>(hero).nextSerial == abilitySerial);
}

TEST_CASE("goods: completed collection queues removal once even after the completion pulse is missed")
{
    World world = makeGoodsWorld();
    test::ScopedConfigOverride goodsOverride(goodsConfig());
    disableEffects(goodsOverride.value());
    const Entity hero = heroIn(world);
    const Entity goods = spawnIdleGoods(world, world.ecs().get<TransformComponent>(hero).position);
    runInteract(world);
    REQUIRE(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Collect);
    auto& motion = world.ecs().get<MotionStateComponent>(goods);
    motion.completedLoops = 1;
    motion.completedThisFrame = false;
    runInteract(world);
    runInteract(world);
    CHECK(world.ecs().has<DespawningComponent>(goods));
    const auto& requests = world.ecs().singleton<EventQueue<DespawnRequest>>().items;
    REQUIRE(requests.size() == 1);
    CHECK(requests.front().entity == goods);
    CHECK(requests.front().reason == DespawnReason::ClipEnd);
}
