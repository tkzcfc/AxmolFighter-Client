#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <algorithm>

using namespace mugen;
using namespace mugen::sim;
using Room = mugen::sim::RoomState;

namespace
{
// 共用现有真实配置、动作资源和出生入口。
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

// 非 AI 队员均为友方；可在首槽位放一个敌方 AI 验证成员来源。
World makeParty(uint32_t members, int32_t copyId = 0, bool leadingAi = false)
{
    loadAssets();
    WorldSetup setup;
    setup.seed = 319;
    setup.roomId = 2010101;
    setup.copyId = copyId;
    setup.aiEnabled = false;
    const uint32_t count = members + (leadingAi ? 1u : 0u);
    for (uint32_t slot = 0; slot < count; ++slot)
    {
        auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
        player.slot = slot;
        player.level = 1;
        player.isAi = leadingAi && slot == 0;
        player.camp = static_cast<int32_t>(player.isAi ? EntityCamp::Enemy : EntityCamp::Our);
        setup.players.push_back(player);
    }
    World world;
    REQUIRE(bootstrapBattle(world, setup).size() == count);
    for (const auto& [slot, entity] : world.ecs().singleton<PlayerSlots>().entities)
    {
        // 避免配置接触拾取与受击干扰死亡及队伍时钟断言。
        world.ecs().get<TransformComponent>(entity).position = {"950"_fx, {}, "600"_fx};
        (void)slot;
    }
    for (int frame = 0; frame < 120 && world.ecs().singleton<Room>().state != mugen::RoomState::Process; ++frame)
        world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
    REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
    return world;
}

// 通过真实帧序推进所有系统。
void tick(World& world, int count = 1)
{
    for (int frame = 0; frame < count; ++frame)
        world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

// 按槽位取得当前受控形态。
Entity member(const World& world, uint32_t slot)
{
    return world.ecs().singleton<PlayerSlots>().entities.at(slot);
}

// 房间排队时即登记失败事实。
bool failed(const World& world)
{
    const auto& room = world.ecs().singleton<Room>();
    return room.failure || std::find(room.recorded.begin(), room.recorded.end(), mugen::RoomState::FightFailure) !=
                               room.recorded.end();
}

// 致死走唯一生命入口，死亡演出与完成事件由真实 FSM 产生。
void kill(World& world, uint32_t slot)
{
    const Entity entity = member(world, slot);
    health::rules::applyDelta(world, entity, -world.ecs().get<HealthComponent>(entity).hp, HpCause::Hit, entity, {});
    REQUIRE(world.ecs().get<HealthComponent>(entity).dead);
}

// 只有完成死亡演出之后才允许死亡相关房间结算。
void completeDeath(World& world, uint32_t slot)
{
    const Entity entity = member(world, slot);
    for (int frame = 0; frame < 360 && !world.ecs().get<RoleStateComponent>(entity).deathCompleted; ++frame)
        tick(world);
    REQUIRE(world.ecs().get<RoleStateComponent>(entity).deathCompleted);
}

// 验证已完成减员在快照恢复后仍可确定性处理。
World restored(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    buffer.resetPosition();
    World result;
    REQUIRE(result.deserialize(buffer));
    REQUIRE(result.hash() == world.hash());
    return result;
}
}  // namespace

TEST_CASE("party PvE: two heroes continue after slot zero dies and fail only on wipe")
{
    World world = makeParty(2);
    kill(world, 0);
    completeDeath(world, 0);
    CHECK_FALSE(failed(world));
    CHECK_FALSE(world.ecs().singleton<Room>().reviving);
    const Fixed before = world.ecs().singleton<CopyRunState>().elapsedSeconds;
    tick(world, 4);
    CHECK(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
    CHECK(world.ecs().singleton<CopyRunState>().elapsedSeconds > before);
    CHECK_FALSE(world.ecs().get<HealthComponent>(member(world, 1)).dead);
    kill(world, 1);
    completeDeath(world, 1);
    tick(world, 4);
    CHECK(failed(world));
    CHECK(world.ecs().singleton<Room>().failure);
    CHECK_FALSE(world.ecs().singleton<Room>().victory);
}

TEST_CASE("party PvE: four heroes keep fighting until the last allied hero dies")
{
    World world = makeParty(4);
    for (uint32_t slot = 0; slot < 3; ++slot)
    {
        kill(world, slot);
        completeDeath(world, slot);
        CHECK_FALSE(failed(world));
        CHECK_FALSE(world.ecs().singleton<Room>().reviving);
        CHECK(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
    }
    kill(world, 3);
    completeDeath(world, 3);
    tick(world, 4);
    CHECK(world.ecs().singleton<Room>().failure);
    CHECK_FALSE(world.ecs().singleton<Room>().victory);
}

TEST_CASE("party PvE: nonzero member revives while allies continue and survives snapshot restore")
{
    loadAssets();
    test::ScopedConfigOverride copy(conf::Config::instance().get<conf::CopyConfig>(101));
    copy.value().maxRevive = 1;
    World world = makeParty(4, 101);
    kill(world, 2);
    completeDeath(world, 2);
    CHECK_FALSE(failed(world));
    CHECK_FALSE(world.ecs().singleton<Room>().reviving);
    World branch = restored(world);
    FrameInput input{world.frame() + 1, {}, {}, {}};
    input.systemCommands.push_back(ReviveCommand{2});
    world.tick(input);
    branch.tick(input);
    CHECK(world.hash() == branch.hash());
    CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 1);
    CHECK(world.ecs().get<RoleStateComponent>(member(world, 2)).reviveRequested);
    tick(world);
    tick(branch);
    CHECK(world.hash() == branch.hash());
    const auto& health = world.ecs().get<HealthComponent>(member(world, 2));
    CHECK_FALSE(health.dead);
    CHECK(health.hp == health.maxHp);
    CHECK(world.ecs().get<RoleStateComponent>(member(world, 2)).state == RoleStateId::Idle);
    CHECK_FALSE(failed(world));
    tick(world);
    CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 1);
}

TEST_CASE("party PvE: partial death with revive budget keeps the clock running and wipe waits for revive")
{
    loadAssets();
    test::ScopedConfigOverride copy(conf::Config::instance().get<conf::CopyConfig>(101));
    copy.value().maxRevive = 1;
    World world = makeParty(2, 101);
    kill(world, 0);
    completeDeath(world, 0);
    const Fixed before = world.ecs().singleton<CopyRunState>().elapsedSeconds;
    tick(world, 3);
    CHECK(world.ecs().singleton<CopyRunState>().elapsedSeconds > before);
    CHECK_FALSE(world.ecs().singleton<Room>().reviving);
    CHECK_FALSE(failed(world));
    kill(world, 1);
    completeDeath(world, 1);
    CHECK(world.ecs().singleton<Room>().reviving);
    CHECK_FALSE(failed(world));
    const Fixed waiting = world.ecs().singleton<CopyRunState>().elapsedSeconds;
    tick(world, 3);
    CHECK(world.ecs().singleton<CopyRunState>().elapsedSeconds == waiting);
    FrameInput input{world.frame() + 1, {}, {}, {}};
    input.systemCommands.push_back(ReviveCommand{1});
    world.tick(input);
    tick(world);
    CHECK_FALSE(world.ecs().singleton<Room>().reviving);
    CHECK(world.ecs().singleton<CopyRunState>().usedRevives == 1);
    for (uint32_t slot = 0; slot < 2; ++slot)
        CHECK_FALSE(world.ecs().get<HealthComponent>(member(world, slot)).dead);
}

TEST_CASE("party PvE: AI lead slot cannot supply the party hostility or prevent its wipe")
{
    World world = makeParty(2, 0, true);
    CHECK_FALSE(room::rules::isPartyMember(world, member(world, 0)));
    CHECK(room::rules::isPartyMember(world, member(world, 1)));
    CHECK(room::rules::isPartyMember(world, member(world, 2)));
    tick(world, 3);
    CHECK_FALSE(world.ecs().singleton<Room>().victory);
    kill(world, 1);
    completeDeath(world, 1);
    CHECK_FALSE(failed(world));
    kill(world, 2);
    completeDeath(world, 2);
    tick(world, 4);
    CHECK(world.ecs().singleton<Room>().failure);
    CHECK_FALSE(world.ecs().get<HealthComponent>(member(world, 0)).dead);
}

TEST_CASE("party PvE: solo death still fails without revives and waits with revive budget")
{
    loadAssets();
    test::ScopedConfigOverride copy(conf::Config::instance().get<conf::CopyConfig>(101));
    copy.value().maxRevive = 1;
    bool budget = false;
    SUBCASE("direct room fails") {}
    SUBCASE("selected copy waits") { budget = true; }
    World world = makeParty(1, budget ? 101 : 0);
    kill(world, 0);
    completeDeath(world, 0);
    tick(world, 4);
    CHECK(world.ecs().singleton<Room>().reviving == budget);
    CHECK(world.ecs().singleton<Room>().failure == !budget);
    CHECK_FALSE(world.ecs().singleton<Room>().victory);
}

TEST_CASE("party PvE: final boss auto pickup uses first living human slot deterministically")
{
    World world = makeParty(3, 101, true);
    kill(world, 1);
    completeDeath(world, 1);
    auto& room = world.ecs().singleton<Room>();
    // 胜利入口边界夹具：不伪造掉落准入或死亡完成事件。
    room.state = mugen::RoomState::Check;
    room.pending = {mugen::RoomState::FightVictory};
    room.waitMs = {};
    room.roomType = EnumRoomType::FinalBoss;
    TransformComponent transform;
    transform.position = {"1600"_fx, {}, "100"_fx};
    const int32_t goodsId = conf::Config::instance().goodsDropId(conf::GoodsDropRole::HpPotion);
    const Entity goods = room::rules::spawnGoods(world, goodsId, transform, false);
    tick(world);
    REQUIRE(room.victory);
    REQUIRE(room.autoPickRemainingMs == room::rules::kPlotSceneAutoPickMs);
    World branch = restored(world);
    for (int frame = 0; frame < 120 && world.ecs().get<GoodsStateComponent>(goods).phase != GoodsPhase::Collect; ++frame)
    {
        tick(world);
        tick(branch);
    }
    CHECK(world.hash() == branch.hash());
    CHECK(world.ecs().get<GoodsStateComponent>(goods).phase == GoodsPhase::Collect);
    CHECK(world.ecs().get<GoodsStateComponent>(goods).collector == member(world, 2));
    CHECK(branch.ecs().get<GoodsStateComponent>(goods).collector == member(branch, 2));
}
