#include "doctest.h"
#include "../support/AdmittedTransfer.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/MotionPlayer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/anim/HitboxRules.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <algorithm>
#include <string>
#include <variant>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using Room = mugen::sim::RoomState;

namespace
{
void loadAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
}

WorldSetup setupFor(int32_t copyId = 101)
{
    loadAssets();
    const auto& config = conf::Config::instance();
    WorldSetup setup;
    setup.seed = 314159;
    setup.copyId = copyId;
    setup.roomId = config.get<conf::StageConfig>(config.get<conf::CopyConfig>(copyId).stageId).roomId;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.slot = 0;
    player.level = 1;
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    return setup;
}

World makeWorld(const WorldSetup& setup)
{
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    REQUIRE(world.drawPolicy() == nullptr);
    return world;
}

Entity hero(const World& world)
{
    return world.ecs().singleton<PlayerSlots>().entities.at(0);
}

void tick(World& world, int count = 1)
{
    for (int frame = 0; frame < count; ++frame)
        world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

std::vector<uint8_t> bytes(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    return {buffer.data(), buffer.data() + buffer.len()};
}

World restore(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    REQUIRE(restored.hash() == world.hash());
    REQUIRE(bytes(restored) == bytes(world));
    return restored;
}

void matchedStep(World& world, World& cloned, World& restored, const FrameInput& input)
{
    world.tick(input);
    cloned.tick(input);
    restored.tick(input);
    for (const World* branch : {&cloned, &restored})
    {
        CHECK(branch->frame() == world.frame());
        CHECK(branch->hash() == world.hash());
        CHECK(bytes(*branch) == bytes(world));
        CHECK(hashCanonical(branch->ecs().singleton<RngState>()) == hashCanonical(world.ecs().singleton<RngState>()));
        CHECK(branch->traceLines() == world.traceLines());
    }
}

void matchedTick(World& world, World& cloned, World& restored)
{
    matchedStep(world, cloned, restored, FrameInput{world.frame() + 1, {}, {}, {}});
}

void setSlowMotion(World& world, Fixed scale, uint32_t frames)
{
    auto& slow = world.ecs().singleton<SlowMotion>();
    slow.scale = scale;
    slow.remainingFrames = frames;
}

void process(World& world)
{
    for (int frame = 0; frame < 600 && world.ecs().singleton<Room>().state != mugen::RoomState::Process; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
}

void away(World& world)
{
    world.ecs().get<TransformComponent>(hero(world)).position = {"950"_fx, {}, "600"_fx};
}

bool recorded(const World& world, mugen::RoomState state)
{
    const auto& states = world.ecs().singleton<Room>().recorded;
    return std::find(states.begin(), states.end(), state) != states.end();
}

std::string key(const World& world, Entity entity)
{
    const auto& identity = world.ecs().get<IdentityComponent>(entity);
    return "role:" + std::to_string(identity.configId) + '#' + std::to_string(identity.ordinal);
}

int traceCount(const World& world, const std::string& exact)
{
    return static_cast<int>(std::count(world.traceLines().begin(), world.traceLines().end(), exact));
}

int revivePrompts(const World& world)
{
    const auto& events = world.ecs().singleton<PresentationEvents>().events;
    return static_cast<int>(std::count_if(events.begin(), events.end(), [](const PresentationEvent& event) {
        const auto* state = std::get_if<RoomStateChanged>(&event.payload);
        return state && state->state == static_cast<int32_t>(mugen::RoomState::FightRevive);
    }));
}

// 致命变化走统一生命规则；不填充 DeathEvent 或完成队列。
void kill(World& world, Entity entity)
{
    REQUIRE(world.ecs().alive(entity));
    health::rules::applyDelta(world, entity, -world.ecs().get<HealthComponent>(entity).hp, HpCause::Hit, hero(world), {});
    REQUIRE(world.ecs().get<HealthComponent>(entity).dead);
}

std::vector<Entity> enemies(const World& world)
{
    const auto hostile = world.ecs().get<IdentityComponent>(hero(world)).hostileMask;
    std::vector<Entity> result;
    world.ecs().each<IdentityComponent, HealthComponent>(
        [&](Entity entity, const IdentityComponent& identity, const HealthComponent& health) {
            if (identity.kind == SpawnKind::Role && hasAny(hostile, identity.camp) && !health.dead &&
                !world.ecs().has<InactiveComponent>(entity) && !world.ecs().has<DespawningComponent>(entity))
                result.push_back(entity);
        });
    return result;
}

void killEnemies(World& world)
{
    const auto targets = enemies(world);
    REQUIRE_FALSE(targets.empty());
    for (Entity entity : targets)
        kill(world, entity);
}

// 必须观察真实 FightVictory 入口事实；不直接赋 victory 或计时器来建立主张。
void victoryEntry(World& world)
{
    bool entered = false;
    for (int frame = 0; frame < 1200 && !entered; ++frame)
    {
        tick(world);
        for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
            if (const auto* victory = std::get_if<Victory>(&event.payload))
                entered = victory->roomId == world.ecs().singleton<Room>().roomId;
    }
    REQUIRE(entered);
    REQUIRE(world.ecs().singleton<Room>().victory);
    REQUIRE_FALSE(world.ecs().singleton<Room>().failure);
}

void finish(World& world)
{
    for (int frame = 0; frame < 900 && world.ecs().singleton<Room>().state != mugen::RoomState::End; ++frame)
        tick(world);
    REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::End);
}

World finalBossWorld(bool direct = false)
{
    auto setup = setupFor(306);
    if (direct)
    {
        setup.copyId = 0;
        setup.roomId = 2021406;
    }
    World world = makeWorld(setup);
    process(world);
    if (!direct)
    {
        // 准入传送边界夹具，不声称自然选路到达；目标人口、死亡和胜利仍是实际房间流程。
        test::admitTransferRequest(world, 2021406);
        tick(world);
        REQUIRE(world.ecs().singleton<Room>().roomId == 2021406);
        process(world);
    }
    REQUIRE(world.ecs().singleton<Room>().roomType == EnumRoomType::FinalBoss);
    // 配置保留 {0} 占位；出生规则跳过非正 id，不代表有实际物品。
    const auto& config = world.ecs().singleton<Room>().config;
    REQUIRE(config.goodIds == std::vector<int32_t>{0});
    REQUIRE(config.goodIds == conf::Config::instance().get<conf::RoomConfig>(2021406).goodIds);
    int goodsBorn = 0;
    world.ecs().each<GoodsStateComponent>([&](Entity, const GoodsStateComponent&) { ++goodsBorn; });
    REQUIRE(goodsBorn == 0);
    REQUIRE(world.ecs().singleton<Room>().autoPickRemainingMs == "-1"_fx);
    away(world);
    return world;
}

// 受控物品出生；配置记录与抛射 RNG 不变，动作可用性由具体尾段夹具另行要求。
Entity goods(World& world, int32_t id, bool spurt = false, bool remote = true)
{
    TransformComponent transform;
    transform.position = remote ? FixedVec3{"10000"_fx, {}, "10000"_fx}
                                : world.ecs().get<TransformComponent>(hero(world)).position;
    const auto random = world.ecs().singleton<RngState>().random;
    auto expected = random;
    FixedVec3 velocity;
    if (spurt)
        velocity = {expected.randomF("-0.3"_fx, "0.3"_fx), "0.8"_fx, expected.randomF("-0.16"_fx, "0.16"_fx)};
    const Entity entity = room::rules::spawnGoods(world, id, transform, spurt);
    REQUIRE(world.ecs().alive(entity));
    CHECK(hashCanonical(world.ecs().singleton<RngState>().random) == hashCanonical(expected));
    if (spurt)
    {
        CHECK(world.ecs().get<GoodsStateComponent>(entity).phase == GoodsPhase::Spurt);
        CHECK(world.ecs().get<GoodsStateComponent>(entity).velocity.x == velocity.x);
        CHECK(world.ecs().get<GoodsStateComponent>(entity).velocity.z == velocity.z);
    }
    return entity;
}

void requireCollectMotion(const World& world, Entity entity)
{
    const auto& motion = world.ecs().get<MotionStateComponent>(entity);
    MotionPlayer player;
    REQUIRE(player.bind(motion.motionFile));
    REQUIRE(player.play("death", {}, false));
    REQUIRE(player.getDurationMs() > 0);
}

bool physicalOverlap(const World& world, Entity item, Entity role)
{
    const auto& hitboxes = world.ecs().get<HitboxesComponent>(item);
    const auto& position = world.ecs().get<TransformComponent>(item).position;
    const auto radius = hitboxes.radius;
    const auto span = radius * "2"_fx;
    const WorldBox volume{{position.x - radius, position.z - radius, position.y}, {span, span, span}};
    const auto& body = world.ecs().get<HitboxesComponent>(role).damage;
    REQUIRE_FALSE(body.empty());
    return std::any_of(body.begin(), body.end(), [&](const WorldBox& box) { return worldBoxesOverlap(volume, box, nullptr); });
}

std::vector<Entity> pickSounds(const World& world, const std::vector<Entity>& candidates)
{
    std::vector<Entity> result;
    for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
        if (std::find(candidates.begin(), candidates.end(), event.entity) != candidates.end())
            if (const auto* sound = std::get_if<Sound>(&event.payload))
            {
                const auto& state = world.ecs().get<GoodsStateComponent>(event.entity);
                const auto& row = conf::Config::instance().get<conf::GoodsConfig>(state.configId);
                if (sound->id == row.soundPick)
                    result.push_back(event.entity);
            }
    return result;
}

int summonCount(const World& world)
{
    int count = 0;
    world.ecs().each<SummonComponent>([&](Entity, const SummonComponent&) { ++count; });
    return count;
}
}  // namespace

TEST_CASE("S6 room rules: natural Hero completion precedes one revive or failure through post-result phases")
{
    int mode = 0;
    SUBCASE("Process with copy budget") {}
    SUBCASE("natural victory End preserves result during revive") { mode = 1; }
    SUBCASE("controlled failure End preserves result during revive") { mode = 2; }
    SUBCASE("direct-room completion has no revive budget") { mode = 3; }
    SUBCASE("ReturnToTown wins over earlier ReviveCommand") { mode = 4; }
    SUBCASE("ReturnToTown wins over later ReviveCommand") { mode = 5; }
    auto setup = setupFor();
    if (mode == 3)
        setup.copyId = 0;
    World world = makeWorld(setup);
    process(world);
    away(world);
    if (mode == 1)
    {
        killEnemies(world);
        victoryEntry(world);
        finish(world);
    }
    if (mode == 2)
    {
        // 结算相位边界夹具，不伪造死亡事实或自然失败原因。
        auto& room = world.ecs().singleton<Room>();
        room.state = mugen::RoomState::End;
        room.pending.clear();
        room.failure = true;
        room.recorded.push_back(mugen::RoomState::FightFailure);
    }
    const Entity own = hero(world);
    REQUIRE(world.ecs().get<IdentityComponent>(own).roleType == EntityRoleType::kHero);
    const std::string semantic = key(world, own);
    const bool victory = world.ecs().singleton<Room>().victory;
    const bool failure = world.ecs().singleton<Room>().failure;
    kill(world, own);
    REQUIRE_FALSE(world.ecs().get<RoleStateComponent>(own).deathCompleted);
    World cloned = world.clone();
    World restored = restore(world);
    int logical = 0;
    int completed = 0;
    int prompts = 0;
    bool premature = false;
    for (int frame = 0; frame < 360 && !world.ecs().get<RoleStateComponent>(own).deathCompleted; ++frame)
    {
        matchedTick(world, cloned, restored);
        logical += traceCount(world, "death " + semantic);
        completed += traceCount(world, "deathcompleted " + semantic);
        const int emitted = revivePrompts(world);
        prompts += emitted;
        const auto& state = world.ecs().get<RoleStateComponent>(own);
        const auto& room = world.ecs().singleton<Room>();
        if (!state.deathCompleted)
        {
            premature = premature || room.reviving || (!failure && recorded(world, mugen::RoomState::FightFailure));
            if (traceCount(world, "death " + semantic) != 0)
            {
                CHECK_FALSE(room.reviving);
                CHECK(emitted == 0);
            }
        }
        else
        {
            CHECK(state.state == RoleStateId::Death);
            CHECK(state.stateMs > Fixed::fromInt(conf::kRoleDeathTime));
            const auto& hit = world.ecs().get<HitStateComponent>(own);
            CHECK(hit.animationEnd);
            CHECK((hit.displacementId == -1 || hit.displacementId == 0 || hit.displacementEnd));
            CHECK(emitted == (mode == 3 ? 0 : 1));
            CHECK(room.reviving == (mode != 3));
        }
    }
    REQUIRE(world.ecs().get<RoleStateComponent>(own).deathCompleted);
    CHECK_FALSE(premature);
    CHECK(logical == 1);
    CHECK(completed == 1);
    CHECK(prompts == (mode == 3 ? 0 : 1));
    for (int frame = 0; frame < 4; ++frame)
    {
        matchedTick(world, cloned, restored);
        CHECK(traceCount(world, "deathcompleted " + semantic) == 0);
        CHECK(revivePrompts(world) == 0);
    }
    if (mode == 3)
    {
        CHECK(world.ecs().singleton<Room>().failure);
        CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 0);
        return;
    }
    CHECK(world.ecs().singleton<Room>().victory == victory);
    CHECK(world.ecs().singleton<Room>().failure == failure);
    // 完成后等待复活的持久状态也必须能独立恢复。
    cloned = world.clone();
    restored = restore(world);
    FrameInput command{world.frame() + 1, {}, {}, {}};
    if (mode == 5)
        command.systemCommands.push_back(ReturnToTownCommand{0});
    command.systemCommands.push_back(ReviveCommand{0});
    if (mode == 4)
        command.systemCommands.push_back(ReturnToTownCommand{0});
    matchedStep(world, cloned, restored, command);
    if (mode >= 4)
    {
        CHECK(world.ecs().singleton<Room>().returnToTown);
        CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 0);
        CHECK_FALSE(world.ecs().get<RoleStateComponent>(own).reviveRequested);
        CHECK(world.ecs().get<RoleStateComponent>(own).deathCompleted);
        return;
    }
    CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 1);
    CHECK_FALSE(world.ecs().singleton<Room>().reviving);
    // 从真实复活请求已受理、FSM 尚未清理死亡体的边界再独立保存。
    cloned = world.clone();
    restored = restore(world);
    matchedTick(world, cloned, restored);
    CHECK(world.ecs().get<RoleStateComponent>(own).state == RoleStateId::Idle);
    CHECK_FALSE(world.ecs().get<RoleStateComponent>(own).deathCompleted);
    CHECK_FALSE(world.ecs().get<RoleStateComponent>(own).deathAnnounced);
    CHECK_FALSE(world.ecs().get<HealthComponent>(own).dead);
    CHECK(world.ecs().get<HealthComponent>(own).hp == world.ecs().get<HealthComponent>(own).maxHp);
    CHECK(world.ecs().singleton<Room>().victory == victory);
    CHECK(world.ecs().singleton<Room>().failure == failure);
}

TEST_CASE("S6 room rules: natural completion buffers below Process and stale revived handles cannot prompt")
{
    World world = makeWorld(setupFor());
    process(world);
    away(world);
    const Entity own = hero(world);
    const std::string semantic = key(world, own);
    // 明确的相位夹具：保持 Check 而让真实死亡动画、位移和时间继续推进。
    auto& room = world.ecs().singleton<Room>();
    room.state = mugen::RoomState::Check;
    room.pending.clear();
    kill(world, own);
    World queued = world.clone();
    for (int frame = 0; frame < 360 && !world.ecs().get<RoleStateComponent>(own).deathCompleted; ++frame)
    {
        tick(world);
        CHECK_FALSE(room.reviving);
        CHECK_FALSE(recorded(world, mugen::RoomState::FightFailure));
        if (!world.ecs().get<RoleStateComponent>(own).deathCompleted)
            CHECK(room.roleDeaths.empty());
    }
    REQUIRE(world.ecs().get<RoleStateComponent>(own).deathCompleted);
    CHECK(traceCount(world, "deathcompleted " + semantic) == 1);
    CHECK(room.roleDeaths == std::vector<Entity>{own});
    // 用自然完成帧定位队列切换，不依赖死亡动作时长。消费资格取自切换前的 Check。
    tick(queued, static_cast<int>(world.frame() - queued.frame()) - 1);
    auto& entering = queued.ecs().singleton<Room>();
    REQUIRE(entering.state == mugen::RoomState::Check);
    REQUIRE(entering.roleDeaths.empty());
    entering.pending = {mugen::RoomState::Process};
    entering.waitMs = {};
    tick(queued);
    REQUIRE(entering.state == mugen::RoomState::Process);
    CHECK(entering.roleDeaths == std::vector<Entity>{own});
    CHECK_FALSE(entering.reviving);
    CHECK(revivePrompts(queued) == 0);
    tick(queued);
    CHECK(entering.roleDeaths.empty());
    CHECK(entering.reviving);
    CHECK(revivePrompts(queued) == 1);

    tick(world, 2);
    CHECK(room.roleDeaths == std::vector<Entity>{own});
    CHECK_FALSE(room.reviving);
    World cloned = world.clone();
    World restored = restore(world);
    for (World* branch : {&world, &cloned, &restored})
        branch->ecs().singleton<Room>().state = mugen::RoomState::Process;
    matchedTick(world, cloned, restored);
    CHECK(room.reviving);
    CHECK(revivePrompts(world) == 1);
    CHECK(room.roleDeaths.empty());
    FrameInput command{world.frame() + 1, {}, {}, {}};
    command.systemCommands.push_back(ReviveCommand{0});
    matchedStep(world, cloned, restored, command);
    matchedTick(world, cloned, restored);
    REQUIRE_FALSE(world.ecs().get<HealthComponent>(own).dead);
    REQUIRE_FALSE(world.ecs().get<RoleStateComponent>(own).deathCompleted);
    // 受控陈旧缓存边界；当前 Hero 已由真实 FSM 复活，不能靠残留实体引用再触发。
    for (World* branch : {&world, &cloned, &restored})
        branch->ecs().singleton<Room>().roleDeaths.push_back(own);
    matchedTick(world, cloned, restored);
    CHECK_FALSE(room.reviving);
    CHECK(room.roleDeaths.empty());
    CHECK(revivePrompts(world) == 0);
    CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 1);
}

TEST_CASE("S6 room rules: Defense waits for any completed role and applies the living allied objective gate")
{
    int mode = 0;
    SUBCASE("living Athena survives an unrelated completion") {}
    SUBCASE("another role completes while dying Athena is frozen") { mode = 1; }
    SUBCASE("completion is buffered below Process") { mode = 2; }
    SUBCASE("controlled missing-objective identity") { mode = 3; }
    World world = makeWorld(setupFor(305));
    process(world);
    away(world);
    Entity athena;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.configId == 5004 && identity.roleType == EntityRoleType::kAthena)
            athena = entity;
    });
    REQUIRE(world.ecs().alive(athena));
    for (int frame = 0; frame < 150 && enemies(world).empty(); ++frame)
        tick(world);
    const auto targets = enemies(world);
    REQUIRE_FALSE(targets.empty());
    const Entity other = targets.front();
    const std::string otherKey = key(world, other);
    if (mode == 1 || mode == 2)
    {
        kill(world, athena);
        world.ecs().get<PauseComponent>(athena).freezeMs = "100000"_fx;
    }
    if (mode == 3)
        world.ecs().get<IdentityComponent>(athena).roleType = EntityRoleType::kMonster;
    auto& room = world.ecs().singleton<Room>();
    if (mode == 2)
    {
        room.state = mugen::RoomState::Check;
        room.pending.clear();
    }
    kill(world, other);
    bool completed = false;
    for (int frame = 0; frame < 360 && !completed; ++frame)
    {
        tick(world);
        completed = traceCount(world, "deathcompleted " + otherKey) != 0;
        if (!completed || mode == 2)
            CHECK_FALSE(recorded(world, mugen::RoomState::FightFailure));
    }
    REQUIRE(completed);
    if (mode == 2)
    {
        CHECK(room.roleDeaths == std::vector<Entity>{other});
        CHECK_FALSE(room.failure);
        room.state = mugen::RoomState::Process;
        room.pending.clear();
        tick(world);
    }
    CHECK(recorded(world, mugen::RoomState::FightFailure) == (mode != 0));
    if (mode == 1 || mode == 2)
    {
        REQUIRE(world.ecs().alive(athena));
        CHECK(world.ecs().get<HealthComponent>(athena).dead);
        CHECK_FALSE(world.ecs().get<RoleStateComponent>(athena).deathCompleted);
    }
    else if (mode == 0)
        CHECK_FALSE(world.ecs().get<HealthComponent>(athena).dead);
}

TEST_CASE("S6 room rules: FinalBoss Victory arms an unscaled one-shot collecting remote Idle and Spurt goods in order")
{
    World world = finalBossWorld();
    const Entity own = hero(world);
    killEnemies(world);
    victoryEntry(world);
    CHECK(world.ecs().singleton<Room>().autoPickRemainingMs == "2000"_fx);
    REQUIRE_FALSE(world.ecs().singleton<SlowMotion>().ko.active);
    const auto& config = conf::Config::instance();
    const int32_t potion = config.goodsDropId(conf::GoodsDropRole::HpPotion);
    REQUIRE(config.get<conf::GoodsConfig>(24).portalKey == 1);
    REQUIRE(config.get<conf::GoodsConfig>(potion).buffId > 0);
    REQUIRE(config.get<conf::GoodsConfig>(10001).specialabilityId > 0);
    REQUIRE(config.get<conf::GoodsConfig>(10003).summonId > 0);
    // 配置物品仅有 {0} 占位；以下是明确的远端物品/放置夹具，不主张自然掉落可达。
    std::vector<Entity> accepted{goods(world, 24), goods(world, 24), goods(world, potion)};
    std::vector<Entity> nativeTails = accepted;
    for (Entity item : nativeTails)
        requireCollectMotion(world, item);
    // 这两条奖励记录的 goods 动作图在当前内容中缺失；只证明自动准入不执行奖励，不声称其动画回收。
    accepted.push_back(goods(world, 10001));
    accepted.push_back(goods(world, 10003));
    const RoomPlacement first{2021406, RoomPlacementKind::Goods, 900};
    const RoomPlacement second{2021406, RoomPlacementKind::Goods, 901};
    world.ecs().add(accepted[0], RoomPlacementComponent{first});
    world.ecs().add(accepted[1], RoomPlacementComponent{second});
    for (Entity item : accepted)
        REQUIRE_FALSE(physicalOverlap(world, item, own));
    World cloned = world.clone();
    World restored = restore(world);
    for (World* branch : {&world, &cloned, &restored})
        setSlowMotion(*branch, "0.1"_fx, 200);
    Fixed elapsed;
    matchedTick(world, cloned, restored);
    elapsed += kLogicDtMs;
    while (elapsed + kLogicDtMs < "2000"_fx)
    {
        matchedTick(world, cloned, restored);
        elapsed += kLogicDtMs;
        CHECK(world.ecs().singleton<Room>().autoPickRemainingMs == "2000"_fx - elapsed);
        CHECK(world.ecs().singleton<WorldClock>().dtMs < kLogicDtMs);
        for (Entity item : accepted)
            CHECK(world.ecs().get<GoodsStateComponent>(item).phase == GoodsPhase::Idle);
        CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 0);
        CHECK(world.ecs().singleton<CopyRunState>().releasedPlacements.empty());
    }
    REQUIRE(elapsed < "2000"_fx);
    REQUIRE(elapsed + kLogicDtMs >= "2000"_fx);
    // 临界帧才原生抛射，保证自动事务确实接纳尚未落地的 Spurt。
    const Entity spurt = goods(world, 24, true);
    requireCollectMotion(world, spurt);
    accepted.push_back(spurt);
    nativeTails.push_back(spurt);
    const Entity collecting = goods(world, 24);
    world.ecs().get<GoodsStateComponent>(collecting).phase = GoodsPhase::Collect;
    const Entity inactive = goods(world, 24);
    world.ecs().add(inactive, InactiveComponent{});
    const Entity despawning = goods(world, 24);
    world.ecs().add(despawning, DespawningComponent{});
    std::vector<Entity> all = accepted;
    all.insert(all.end(), {collecting, inactive, despawning});
    const auto buffSerial = world.ecs().get<BuffListComponent>(own).nextSerial;
    const auto abilitySerial = world.ecs().get<AbilityListComponent>(own).nextSerial;
    const int summons = summonCount(world);
    const auto rng = hashCanonical(world.ecs().singleton<RngState>());
    cloned = world.clone();
    restored = restore(world);
    matchedTick(world, cloned, restored);
    CHECK(world.ecs().singleton<Room>().autoPickRemainingMs == "-1"_fx);
    CHECK(pickSounds(world, all) == accepted);
    for (Entity item : accepted)
    {
        REQUIRE(world.ecs().alive(item));
        CHECK(world.ecs().get<GoodsStateComponent>(item).phase == GoodsPhase::Collect);
        CHECK(world.ecs().get<GoodsStateComponent>(item).collector == own);
        const auto& motion = world.ecs().get<MotionStateComponent>(item);
        CHECK(motion.motionName == "death");
        CHECK(motion.timeMs == Fixed{});
        CHECK(motion.completedLoops == 0);
        CHECK_FALSE(motion.loop);
        CHECK_FALSE(physicalOverlap(world, item, own));
    }
    CHECK(world.ecs().get<GoodsStateComponent>(collecting).collector.value == 0);
    CHECK(world.ecs().get<GoodsStateComponent>(inactive).phase == GoodsPhase::Idle);
    CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 3);
    CHECK(world.ecs().singleton<CopyRunState>().releasedPlacements == std::vector<RoomPlacement>{first, second});
    CHECK(world.ecs().get<BuffListComponent>(own).nextSerial == buffSerial);
    CHECK(world.ecs().get<AbilityListComponent>(own).nextSerial == abilitySerial);
    CHECK(summonCount(world) == summons);
    CHECK(hashCanonical(world.ecs().singleton<RngState>()) == rng);
    if (std::any_of(nativeTails.begin(), nativeTails.end(), [&](Entity item) {
            return world.ecs().get<GoodsStateComponent>(item).phase != GoodsPhase::Collect;
        }))
        return;
    // 收集尾段使用正常速度以检查原生动画回收；新晚到物品不能重新武装。
    for (World* branch : {&world, &cloned, &restored})
        setSlowMotion(*branch, Fixed::fromInt(1), 1);
    matchedTick(world, cloned, restored);
    const Entity late = goods(world, 24);
    bool removed = false;
    for (int frame = 0; frame < 300 && !removed; ++frame)
    {
        tick(world);
        removed = std::all_of(nativeTails.begin(), nativeTails.end(), [&](Entity item) { return !world.ecs().alive(item); });
        CHECK(world.ecs().singleton<Room>().autoPickRemainingMs == "-1"_fx);
        CHECK(world.ecs().get<GoodsStateComponent>(late).phase == GoodsPhase::Idle);
        CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 3);
    }
    CHECK(removed);
}

TEST_CASE("S6 room rules: timer launch eligibility cancellation transfer and exit preserve their ownership boundaries")
{
    int mode = 0;
    SUBCASE("canceled transfer preserves armed timer") {}
    SUBCASE("successful physical transfer resets timer") { mode = 1; }
    SUBCASE("ReturnToTown resets timer") { mode = 2; }
    SUBCASE("RoomRules enter explicitly resets timer") { mode = 3; }
    SUBCASE("World reinitialization resets timer") { mode = 4; }
    SUBCASE("direct FinalBoss launch does not arm") { mode = 5; }
    SUBCASE("controlled Normal room kind does not arm") { mode = 6; }
    SUBCASE("controlled StageBoss room kind does not arm") { mode = 7; }
    SUBCASE("no current control Hero does not arm") { mode = 8; }
    SUBCASE("PvP setup and actual timeout do not arm") { mode = 9; }
    if (mode == 9)
    {
        auto setup = setupFor();
        setup.copyId = 0;
        setup.roomId = 30002;
        setup.pvp = true;
        setup.pvpTimeLimit = "1"_fx;
        auto other = setup.players.front();
        other.slot = 1;
        other.camp = static_cast<int32_t>(EntityCamp::Enemy);
        setup.players.push_back(other);
        World world = makeWorld(setup);
        process(world);
        finish(world);
        CHECK(world.ecs().singleton<Room>().autoPickRemainingMs == "-1"_fx);
        CHECK(world.ecs().singleton<CopyRunState>().elapsedSeconds == Fixed{});
        CHECK(world.ecs().singleton<CopyRunState>().visitedRooms.empty());
        return;
    }
    World world = finalBossWorld(mode == 5);
    killEnemies(world);
    if (mode == 6)
        world.ecs().singleton<Room>().roomType = EnumRoomType::Normal;
    if (mode == 7)
        world.ecs().singleton<Room>().roomType = EnumRoomType::StageBoss;
    if (mode == 8)
    {
        world.ecs().singleton<PlayerSlots>().entities.clear();
        World cloned = world.clone();
        World restored = restore(world);
        const auto visited = world.ecs().singleton<CopyRunState>().visitedRooms;
        const auto elapsed = world.ecs().singleton<CopyRunState>().elapsedSeconds;
        for (int frame = 0; frame < 65; ++frame)
        {
            matchedTick(world, cloned, restored);
            const auto& room = world.ecs().singleton<Room>();
            CHECK(room.state == mugen::RoomState::Process);
            CHECK_FALSE(room.victory);
            CHECK_FALSE(room.failure);
            CHECK_FALSE(recorded(world, mugen::RoomState::FightVictory));
            CHECK_FALSE(recorded(world, mugen::RoomState::FightFailure));
            CHECK(room.autoPickRemainingMs == "-1"_fx);
            CHECK(room.pending.empty());
            CHECK(world.ecs().singleton<CopyRunState>().visitedRooms == visited);
        }
        CHECK(world.ecs().singleton<CopyRunState>().elapsedSeconds > elapsed);
        CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 0);
        CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 0);
        return;
    }
    victoryEntry(world);
    if (mode >= 5)
    {
        CHECK(world.ecs().singleton<Room>().autoPickRemainingMs == "-1"_fx);
        tick(world, 65);
        CHECK(world.ecs().singleton<Room>().autoPickRemainingMs == "-1"_fx);
        return;
    }
    CHECK(world.ecs().singleton<Room>().autoPickRemainingMs == "2000"_fx);
    if (mode == 0)
    {
        // 现有导演门控的受控边界；暂停或禁用不能消耗已经武装的自动拾取期限。
        auto& room = world.ecs().singleton<Room>();
        const Fixed before = room.autoPickRemainingMs;
        room.paused = true;
        tick(world);
        CHECK(room.autoPickRemainingMs == before);
        room.paused = false;
        room.enabled = false;
        tick(world);
        CHECK(room.autoPickRemainingMs == before);
        room.enabled = true;
    }
    if (mode == 2)
    {
        FrameInput back{world.frame() + 1, {}, {}, {}};
        back.systemCommands.push_back(ReturnToTownCommand{0});
        world.tick(back);
        CHECK(world.ecs().singleton<Room>().returnToTown);
        CHECK(world.ecs().singleton<Room>().autoPickRemainingMs == "-1"_fx);
        return;
    }
    if (mode == 3)
    {
        // enter 的独立重入边界，不冒充实际传送；计时器来自刚才的真实胜利入口。
        const auto config = world.ecs().singleton<Room>().config;
        world.ecs().singleton<Room>().enabled = false;
        room::rules::enter(world, config);
        CHECK(world.ecs().singleton<Room>().autoPickRemainingMs == "-1"_fx);
        return;
    }
    if (mode == 4)
    {
        const auto setup = world.setup();
        REQUIRE(world.init(setup));
        CHECK(world.ecs().singleton<Room>().autoPickRemainingMs == "-1"_fx);
        return;
    }
    // FinalBoss 没有此处所需的出口；用实际 PortalConfig 播种明确的出口边界夹具。
    TransformComponent transform;
    transform.position = {"500"_fx, {}, "130"_fx};
    const Entity portal = room::rules::spawnPortal(world, 151, transform, 2021405, 1, PortalLimitType::None, 0,
                                                   {"300"_fx, {}, "130"_fx});
    world.ecs().get<PortalStateComponent>(portal).phase = PortalPhase::Active;
    if (mode == 1)
    {
        world.ecs().get<TransformComponent>(hero(world)).position = transform.position;
        tick(world);
        REQUIRE(world.ecs().singleton<Room>().transferRoom == 2021405);
        World cloned = world.clone();
        World restored = restore(world);
        matchedTick(world, cloned, restored);
        REQUIRE(world.ecs().singleton<Room>().roomId == 2021405);
        CHECK(world.ecs().singleton<Room>().autoPickRemainingMs == "-1"_fx);
        CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 0);
    }
    else
    {
        // 匹配请求捕获后改变门落点，验证取消发生在拆房前且不重置计时器。
        const auto destination = world.ecs().get<PortalStateComponent>(portal).destination;
        auto& room = world.ecs().singleton<Room>();
        world.ecs().get<PortalStateComponent>(portal).phase = PortalPhase::Transfer;
        room.transferRoom = 2021405;
        room.transferPosition = destination;
        room.transferToward = 1;
        room.transferKeyCost = 0;
        world.ecs().get<PortalStateComponent>(portal).destination.x += "1"_fx;
        const Fixed before = room.autoPickRemainingMs;
        const auto visited = world.ecs().singleton<CopyRunState>().visitedRooms;
        World cloned = world.clone();
        World restored = restore(world);
        matchedTick(world, cloned, restored);
        CHECK(room.roomId == 2021406);
        CHECK(room.transferRoom == 0);
        CHECK(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Active);
        CHECK(room.autoPickRemainingMs == before - kLogicDtMs);
        CHECK(world.ecs().singleton<CopyRunState>().visitedRooms == visited);
        CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 0);
    }
}

TEST_CASE("S6 room rules: physical Idle-only rewards Process-only progression and ordinary PvP remain intact")
{
    int mode = 0;
    SUBCASE("physical Spurt rejection then actual Idle potion reward") {}
    SUBCASE("post-result wave and KO gates retain logical Machine placement release") { mode = 1; }
    SUBCASE("ordinary PvP logical KO remains earlier than corpse completion") { mode = 2; }
    if (mode == 2)
    {
        auto setup = setupFor();
        setup.copyId = 0;
        setup.roomId = 30002;
        setup.pvp = true;
        setup.pvpTimeLimit = "20"_fx;
        auto opponent = setup.players.front();
        opponent.slot = 1;
        opponent.camp = static_cast<int32_t>(EntityCamp::Enemy);
        setup.players.push_back(opponent);
        World world = makeWorld(setup);
        process(world);
        const auto clock = world.ecs().singleton<Room>().gameSeconds;
        tick(world, 3);
        CHECK(world.ecs().singleton<Room>().gameSeconds == clock + kLogicDtSec * "3"_fx);
        const Entity other = world.ecs().singleton<PlayerSlots>().entities.at(1);
        REQUIRE(buff::rules::hasBuff(world, other, 40010));
        buff::rules::remove(world, other, 40010);
        kill(world, other);
        tick(world);
        bool sawKo = false;
        for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
            if (const auto* outcome = std::get_if<PvpRoundEnd>(&event.payload))
            {
                sawKo = true;
                CHECK(outcome->reason == PvpRoundEndReason::Ko);
                CHECK(outcome->winnerCamp == static_cast<int32_t>(EntityCamp::Our));
            }
        CHECK(sawKo);
        CHECK_FALSE(world.ecs().get<RoleStateComponent>(other).deathCompleted);
        CHECK_FALSE(world.ecs().singleton<Room>().reviving);
        CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 0);
        CHECK(world.ecs().singleton<CopyRunState>().elapsedSeconds == Fixed{});
        return;
    }
    World world = makeWorld(setupFor(mode == 1 ? 305 : 101));
    process(world);
    away(world);
    if (mode == 1)
    {
        // 明确的相位/放置边界；机械来自真实配置与工厂，有限次数在下方显式控制。
        auto& room = world.ecs().singleton<Room>();
        room.state = mugen::RoomState::End;
        room.pending.clear();
        room.victory = true;
        room.waveReady = true;
        room.pendingKo = true;
        const auto wave = room.wave;
        const auto elapsed = world.ecs().singleton<CopyRunState>().elapsedSeconds;
        const auto& rows = conf::Config::instance().table<conf::battle::RoleDef>();
        const auto row = std::find_if(rows.begin(), rows.end(), [](const auto& candidate) {
            return candidate.roleType == static_cast<int32_t>(EntityRoleType::kMachine);
        });
        REQUIRE(row != rows.end());
        REQUIRE(row->hitCount == -1);
        SpawnRequest request;
        request.kind = SpawnKind::Role;
        request.configId = row->id;
        request.level = 1;
        request.camp = static_cast<int32_t>(EntityCamp::Enemy);
        const Entity machine = life::rules::materialize(world, request, SpawnStage::Room);
        REQUIRE(world.ecs().alive(machine));
        REQUIRE(world.ecs().get<IdentityComponent>(machine).roleType == EntityRoleType::kMachine);
        const RoomPlacement placement{room.roomId, RoomPlacementKind::Machine, 900};
        world.ecs().add(machine, RoomPlacementComponent{placement});
        auto& machineHealth = world.ecs().get<HealthComponent>(machine);
        REQUIRE(machineHealth.machineHitsRemaining == row->hitCount);
        // 受控运行时有限次数夹具；不声称存在自然配置或召唤可达的有限次数机械。
        machineHealth.machineHitsRemaining = 1;
        CHECK(health::rules::applyMachineHit(world, machine, hero(world)));
        REQUIRE_FALSE(room::rules::isPlacementReleased(world, placement));
        tick(world);
        CHECK(world.ecs().get<RoleStateComponent>(machine).deathAnnounced);
        CHECK_FALSE(world.ecs().get<RoleStateComponent>(machine).deathCompleted);
        CHECK(room::rules::isPlacementReleased(world, placement));
        CHECK(room.wave == wave);
        CHECK(room.waveReady);
        CHECK(room.pendingKo);
        CHECK_FALSE(room.ko);
        const Fixed expected = room.roomType == EnumRoomType::Normal ? elapsed + kLogicDtSec : elapsed;
        CHECK(world.ecs().singleton<CopyRunState>().elapsedSeconds == expected);
        return;
    }
    const Entity own = hero(world);
    const auto& config = conf::Config::instance();
    const int32_t potion = config.goodsDropId(conf::GoodsDropRole::HpPotion);
    const auto& row = config.get<conf::GoodsConfig>(potion);
    REQUIRE(row.buffId > 0);
    health::rules::applyDelta(world, own, -world.ecs().get<HealthComponent>(own).hp / "2"_fx,
                             HpCause::Cost, own, {}, true);
    const Entity spurt = goods(world, potion, true, false);
    requireCollectMotion(world, spurt);
    const auto serial = world.ecs().get<BuffListComponent>(own).nextSerial;
    tick(world);
    CHECK(world.ecs().get<GoodsStateComponent>(spurt).phase == GoodsPhase::Spurt);
    CHECK(world.ecs().get<GoodsStateComponent>(spurt).collector.value == 0);
    CHECK(world.ecs().get<BuffListComponent>(own).nextSerial == serial);
    const Entity idle = goods(world, potion, false, false);
    requireCollectMotion(world, idle);
    tick(world);
    REQUIRE(physicalOverlap(world, idle, own));
    CHECK(world.ecs().get<GoodsStateComponent>(idle).phase == GoodsPhase::Collect);
    CHECK(world.ecs().get<GoodsStateComponent>(idle).collector == own);
    CHECK(world.ecs().get<MotionStateComponent>(idle).motionName == "death");
    CHECK(pickSounds(world, {idle}) == std::vector<Entity>{idle});
    CHECK(world.ecs().get<BuffListComponent>(own).nextSerial > serial);
}
