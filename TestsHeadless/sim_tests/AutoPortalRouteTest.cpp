#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/view/AutoPortalView.h"
#include "mugen/sim/view/HudView.h"
#include "ui/battle/LocalAutoFightController.h"

#include <algorithm>
#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
using Room = mugen::sim::RoomState;

// 只加速战斗，移动、拾取、接触和换房都由完整帧完成。
void clearWave(World& world, Entity hero)
{
    auto& ecs = world.ecs();
    const auto mask = ecs.get<IdentityComponent>(hero).hostileMask;
    std::vector<Entity> targets;
    ecs.each<IdentityComponent, HealthComponent>([&](Entity entity, const IdentityComponent& id, const HealthComponent& hp) {
        if (id.kind == SpawnKind::Role && hasAny(mask, id.camp) && !hp.dead && !ecs.has<InactiveComponent>(entity) &&
            !ecs.has<DespawningComponent>(entity))
            targets.push_back(entity);
    });
    for (Entity enemy : targets)
        health::rules::applyDelta(world, enemy, -ecs.get<HealthComponent>(enemy).hp, HpCause::Hit, hero, {});
}

struct Visit
{
    int32_t id;
    int32_t pickup = 0;
    int32_t exitCost = 0;
    bool leaveKey = false;
    int32_t exitPortal = 0;
    int32_t expectedWaves = 0;
};

// 每次重访也占一项，回程走错或多走一步即失败。
void followRoute(int32_t copyId, const std::vector<Visit>& route, bool lockExit = false)
{
    CAPTURE(copyId);
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.seed = 314159;
    setup.aiEnabled = false;
    setup.copyId = copyId;
    setup.roomId = config.get<conf::StageConfig>(config.get<conf::CopyConfig>(copyId).stageId).roomId;
    auto player = loadout::defaultSetup(101);
    player.slot = 0;
    player.level = 1;
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    auto& ecs = world.ecs();
    const Entity hero = ecs.singleton<PlayerSlots>().entities.at(0);
    const auto& state = ecs.singleton<Room>();
    const auto& run = ecs.singleton<CopyRunState>();
    if (lockExit)
    {
        int doors = 0;
        ecs.each<PortalStateComponent>([&](Entity, PortalStateComponent& gate) {
            gate.limit = PortalLimitType::Key;
            gate.limitValue = 1;
            ++doors;
        });
        REQUIRE(doors == 1);
    }
    InputSampler sampler;
    gameui::LocalAutoFightController controller;
    controller.reset();
    int32_t balance = 0;
    for (size_t i = 0; i < route.size(); ++i)
    {
        const Visit visit = route[i];
        CAPTURE(i);
        CAPTURE(visit.id);
        REQUIRE(state.roomId == visit.id);
        if (i > 0 && route[i - 1].leaveKey)
        {
            REQUIRE_FALSE(room::rules::isPlacementReleased(world, {route[i - 1].id, RoomPlacementKind::Goods, 0}));
            controller.reset();
        }
        const bool last = i + 1 == route.size();
        const auto entered = ecs.singleton<MapRegion>().enteredFrame;
        bool collected = false;
        bool checkedTarget = false;
        bool transferred = false;
        int idle = 0;
        int32_t waves = 0;
        for (int frame = 0; frame < 1800; ++frame)
        {
            CAPTURE(frame);
            REQUIRE_FALSE(state.failure);
            REQUIRE(run.portalKeys == balance);
            REQUIRE(ecs.singleton<MapRegion>().enteredFrame == entered);
            if (visit.expectedWaves && state.wave != waves)
            {
                REQUIRE(state.wave == waves + 1);
                REQUIRE_FALSE(state.victory);
                waves = state.wave;
            }
            if (state.state == mugen::RoomState::Process)
                clearWave(world, hero);
            const auto pending = state.transferRoom;
            if (state.victory && !pending && (!checkedTarget || last))
            {
                const auto hash = world.hash();
                const auto target = view::readAutoPortal(world, hero);
                REQUIRE(world.hash() == hash);
                if (last)
                {
                    REQUIRE_FALSE(target.has_value());
                    REQUIRE(view::readBattleRoom(world, hero).hasNextRoom == lockExit);
                }
                checkedTarget = target.has_value();
            }
            const bool manual = visit.leaveKey && state.victory;
            if (manual && controller.isActive())
                controller.stop();
            auto input = controller.sample(world, hero, sampler);
            REQUIRE(input.has_value());
            if (manual)
            {
                // 入口和返回门同一纵深，手动向左离开，保留右侧的钥匙。
                input->direction = InputDirection::Left;
            }
            else if (last && state.victory)
            {
                REQUIRE(controller.isActive() == lockExit);
                REQUIRE(input->direction == InputDirection::Neutral);
                REQUIRE(input->pressed == InputKey::None);
                ++idle;
            }
            else
                REQUIRE(controller.isActive());
            REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
            if (pending)
            {
                REQUIRE_FALSE(last);
                REQUIRE(state.roomId == pending);
                REQUIRE(state.transferRoom == 0);
                REQUIRE(state.transferKeyCost == 0);
                balance -= visit.exitCost;
                REQUIRE(run.portalKeys == balance);
                REQUIRE(ecs.singleton<MapRegion>().enteredFrame == world.frame());
                transferred = true;
                break;
            }
            REQUIRE(state.roomId == visit.id);
            if (run.portalKeys != balance)
            {
                REQUIRE_FALSE(collected);
                REQUIRE(visit.pickup == 1);
                REQUIRE(run.portalKeys == balance + visit.pickup);
                REQUIRE(room::rules::isPlacementReleased(world, {visit.id, RoomPlacementKind::Goods, 0}));
                bool accepted = false;
                ecs.each<GoodsStateComponent>([&](Entity, const GoodsStateComponent& goods) {
                    if (goods.phase == GoodsPhase::Collect && goods.collector == hero &&
                        config.get<conf::GoodsConfig>(goods.configId).portalKey == visit.pickup)
                        accepted = true;
                });
                REQUIRE(accepted);
                collected = true;
                balance += visit.pickup;
            }
            if (state.transferRoom != 0)
            {
                REQUIRE_FALSE(last);
                REQUIRE(checkedTarget);
                REQUIRE(state.transferRoom == route[i + 1].id);
                REQUIRE(state.transferKeyCost == visit.exitCost);
                REQUIRE(run.portalKeys == balance);
                bool contacted = false;
                ecs.each<PortalStateComponent, ContactMemoryComponent>(
                    [&](Entity, const PortalStateComponent& gate, const ContactMemoryComponent& memory) {
                        if (gate.roomId == state.transferRoom && gate.phase == PortalPhase::Transfer &&
                            std::find(memory.contacts.begin(), memory.contacts.end(), hero) != memory.contacts.end())
                        {
                            if (visit.exitPortal)
                                REQUIRE(gate.configId == visit.exitPortal);
                            contacted = true;
                        }
                    });
                REQUIRE(contacted);
            }
            if (idle == 120)
                break;
        }
        REQUIRE(collected == (visit.pickup > 0));
        REQUIRE(transferred == !last);
        if (visit.expectedWaves)
            REQUIRE(waves == visit.expectedWaves);
        if (last)
        {
            REQUIRE(idle == 120);
            REQUIRE(state.victory);
            REQUIRE(ecs.singleton<MapRegion>().enteredFrame == entered);
            REQUIRE(run.portalKeys == 0);
        }
    }
}
}  // namespace

TEST_CASE("AutoPortalRoute: unreachable first door yields to the reachable door with the same destination")
{
    SUBCASE("802") { followRoute(802, {{2050201, 0, 0, false, 101}, {2050202}, {2050203}}); }
    SUBCASE("907") { followRoute(907, {{2051701, 0, 0, false, 101}, {2051702}, {2051703}, {2051704}}); }
}

TEST_CASE("AutoPortalRoute: 808 resumes after manually leaving the key and pays once after recovering it")
{
    followRoute(808, {{2050801}, {2050804}, {2050806}, {2050805}, {2050802}, {2050803, 0, 0, true},
                      {2050802}, {2050803, 1}, {2050802}, {2050805}, {2050806, 0, 1}, {2050808}, {2050809}});
}

TEST_CASE("AutoPortalRoute: 408 finishes all four defense waves without transferring into a wave template")
{
    followRoute(408, {{2030801, 0, 0, false, 0, 4}});
}

TEST_CASE("AutoPortalRoute: 808 and 2808 collect the key and return through three visited rooms before paying once")
{
    SUBCASE("808")
    {
        followRoute(808, {{2050801}, {2050804}, {2050806}, {2050805}, {2050802}, {2050803, 1},
                          {2050802}, {2050805}, {2050806, 0, 1}, {2050808}, {2050809}});
    }
    SUBCASE("2808")
    {
        followRoute(2808, {{2150801}, {2150806}, {2150805}, {2150802}, {2150803, 1}, {2150802},
                           {2150805}, {2150806}, {2150804}, {2150807}, {2150804}, {2150806, 0, 1},
                           {2150808}, {2150809}});
    }
}

TEST_CASE("AutoPortalRoute: optional branches backtrack only when needed")
{
    SUBCASE("2105 leaves the unaffordable branch")
    {
        followRoute(2105, {{2111501}, {2111504}, {2111501}, {2111502}, {2111503}, {2111508}, {2111509}});
    }
    SUBCASE("306 takes the first open forward door")
    {
        followRoute(306, {{2021401}, {2021403}, {2021405}, {2021406}});
    }
    SUBCASE("1405 pays one and then two without charging for revisits")
    {
        followRoute(1405, {{2080501}, {2080502}, {2080504, 1}, {2080502, 0, 1}, {2080506}, {2080507, 1},
                           {2080506}, {2080508, 1}, {2080506}, {2080502}, {2080503, 0, 2}, {2080505},
                           {2080503}, {2080509}});
    }
}

TEST_CASE("AutoPortalRoute: unavailable doors distinguish a locked exit from a terminal self-loop")
{
    SUBCASE("101 waits at the only exit with insufficient keys") { followRoute(101, {{2010101}}, true); }
    SUBCASE("906 stops at the self-loop without entering the same map again")
    {
        followRoute(906, {{2051601}, {2051602}, {2051603}});
    }
}
