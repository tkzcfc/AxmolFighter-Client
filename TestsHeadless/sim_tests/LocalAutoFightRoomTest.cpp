#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/conf/battle/SkillDef.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/view/AutoFightSkillView.h"
#include "mugen/sim/view/AutoFightView.h"
#include "mugen/sim/view/HudView.h"
#include "ui/battle/LocalAutoFightController.h"

#include <algorithm>

using namespace mugen;
using namespace mugen::sim;

namespace
{
using Room = mugen::sim::RoomState;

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

Entity bootRoom(World& world, int32_t copyId, bool aiEnabled, PlayerSetup hero)
{
    WorldSetup setup;
    setup.seed = 31;
    setup.copyId = copyId;
    setup.roomId = 2010101;
    setup.aiEnabled = aiEnabled;
    hero.slot = 0;
    hero.level = 1;
    hero.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(hero);
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world.ecs().singleton<PlayerSlots>().entities.at(0);
}

Entity startRoom(World& world, PlayerSetup player = loadout::defaultSetup(101))
{
    const Entity hero = bootRoom(world, 101, false, player);
    for (int i = 0; i < 600 && world.ecs().singleton<Room>().state != mugen::RoomState::Process; ++i)
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {}, {}, {}}));
    REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
    return hero;
}

std::vector<Entity> enemies(const World& world, Entity hero)
{
    std::vector<Entity> result;
    const auto mask = world.ecs().get<IdentityComponent>(hero).hostileMask;
    world.ecs().each<IdentityComponent, HealthComponent>(
        [&](Entity entity, const IdentityComponent& identity, const HealthComponent& health) {
            if (identity.kind == SpawnKind::Role && hasAny(mask, identity.camp) && !health.dead &&
                !world.ecs().has<InactiveComponent>(entity) && !world.ecs().has<DespawningComponent>(entity))
                result.push_back(entity);
        });
    return result;
}
}  // namespace

TEST_CASE("LocalAutoFight: practice opponent closes from 200 before attacking in the fallback band")
{
    loadAssets();
    WorldSetup setup;
    setup.seed = 31;
    setup.roomId = 30002;
    setup.pvp = true;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(101);
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    player.slot = 1;
    player.camp = static_cast<int32_t>(EntityCamp::Enemy);
    setup.players.push_back(player);
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    for (int i = 0; i < 600 && world.ecs().singleton<Room>().state != mugen::RoomState::Process; ++i)
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {}, {}, {}}));
    REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
    const auto& slots = world.ecs().singleton<PlayerSlots>().entities;
    const Entity opponent = slots.at(1);
    const auto origin = world.ecs().get<TransformComponent>(slots.at(0)).position;
    auto position = origin;
    position.x += Fixed::fromInt(200);
    world.ecs().get<TransformComponent>(opponent).position = position;
    InputSampler sampler;
    gameui::LocalAutoFightController controller;
    controller.reset();
    for (int i = 0; i < 60; ++i)
    {
        const auto gap = world.ecs().get<TransformComponent>(opponent).position.x - origin.x;
        auto input = controller.sample(world, opponent, sampler);
        REQUIRE(input.has_value());
        input->slot = 1;
        if (input->pressed != InputKey::None)
        {
            // 两名 101 的半径之和为 40，练习对手保留一至三步跑动余量。
            REQUIRE(gap >= Fixed::fromInt(58));
            REQUIRE(gap <= Fixed::fromInt(95));
            REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
            CHECK(world.ecs().get<SkillCastComponent>(opponent).skill != kNoSkill);
            return;
        }
        REQUIRE(input->direction == InputDirection::Left);
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
    }
    FAIL("Practice opponent did not attack within 60 frames");
}

TEST_CASE("LocalAutoFight: approach and fight one configured monster")
{
    loadAssets();
    test::ScopedConfigOverride origin(conf::Config::instance().get<conf::RoomConfig>(2010101));
    auto& room = origin.value();
    room.monsterIds.resize(1);
    room.monsterPosX.resize(1);
    room.monsterPosZ = {room.actorPosZ.at(0)};
    room.monsterVectorX.resize(1);
    World world;
    InputSampler sampler;
    gameui::LocalAutoFightController controller;
    controller.reset();

    SUBCASE("out-of-scope patrol respects map edges and never transfers a live room")
    {
        room.actorPosX = {400};
        room.monsterPosX = {1000};
        const Entity hero = startRoom(world);
        const auto& config = conf::Config::instance();
        const auto& role = config.get<conf::battle::RoleDef>(101);
        test::ScopedConfigOverride ai(config.get<conf::battle::AiDef>(role.aiId.at(0)));
        ai.value().targetScopeX = {300, 400};
        ai.value().targetScopeZ = {-50, 50};
        ai.value().patrolScopeX = {500, 500};
        ai.value().patrolScopeZ = {0, 0};
        auto& state = world.ecs().singleton<Room>();
        const auto z = world.ecs().get<TransformComponent>(hero).position.z;
        world.ecs().singleton<MapRegion>().moveRanges = {
            {Fixed::fromInt(200), z - Fixed::fromInt(100), Fixed::fromInt(400), Fixed::fromInt(200)}};
        REQUIRE_FALSE(view::readAutoFightTarget(world, hero, {}).has_value());
        const auto hash = world.hash();
        const auto goal = view::readAutoFightIdleTarget(world, hero, {}, {});
        REQUIRE(goal.hasEnemy);
        REQUIRE_FALSE(goal.waiting);
        CHECK(goal.goal.x == Fixed::fromInt(580));
        CHECK(goal.goal.z == z);
        CHECK(world.hash() == hash);
        SUBCASE("opposite horizontal and depth limits include the player radius")
        {
            ai.value().patrolScopeX = {-500, 500};
            ai.value().patrolScopeZ = {-500, 500};
            for (int end : {0, 1})
            {
                const auto fraction = Fixed::fromInt(end);
                const auto edge = view::readAutoFightIdleTarget(world, hero, fraction, fraction);
                CHECK_FALSE(edge.waiting);
                CHECK(edge.goal.x == Fixed::fromInt(end ? 580 : 220));
                CHECK(edge.goal.z == z + Fixed::fromInt(end ? 80 : -80));
            }
        }
        SUBCASE("pending spawn suspends an existing patrol")
        {
            const auto first = controller.sample(world, hero, sampler);
            REQUIRE(first.has_value());
            REQUIRE(first->direction == InputDirection::Right);
            SUBCASE("wave ready") { state.waveReady = true; }
            SUBCASE("wave timer") { state.waveTimerMs = Fixed::fromInt(100); }
            REQUIRE(view::readAutoFightIdleTarget(world, hero, {}, {}).waiting);
            const auto wait = controller.sample(world, hero, sampler);
            REQUIRE(wait.has_value());
            CHECK(wait->direction == InputDirection::Neutral);
            CHECK(wait->pressed == InputKey::None);
            CHECK(controller.isActive());
        }
        SUBCASE("movement reaches the edge and waits in the original room")
        {
            bool walked = false;
            for (int i = 0; i < 120; ++i)
            {
                const auto input = controller.sample(world, hero, sampler);
                REQUIRE(input.has_value());
                REQUIRE(input->pressed == InputKey::None);
                walked |= input->direction == InputDirection::Right;
                REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
                REQUIRE(world.ecs().singleton<Room>().roomId == 2010101);
                REQUIRE(world.ecs().singleton<Room>().state == mugen::RoomState::Process);
                REQUIRE(world.ecs().get<TransformComponent>(hero).position.x <= Fixed::fromInt(580));
                if (i >= 110)
                    CHECK(input->direction == InputDirection::Neutral);
            }
            CHECK(walked);
            CHECK(controller.isActive());
        }
    }

    SUBCASE("movement alone settles at the near chase boundary for thirty frames")
    {
        int roleId = 101;
        SUBCASE("role 101") { roleId = 101; }
        SUBCASE("role 102") { roleId = 102; }
        SUBCASE("role 104") { roleId = 104; }
        const Entity hero = startRoom(world, loadout::defaultSetup(roleId));
        // 真实技能全在冷却，不能靠忽略按键伪造只移动的场景。
        for (auto& skill : world.ecs().get<SkillBookComponent>(hero).skills)
        {
            skill.releaseCount = 0;
            skill.cd = Fixed::fromInt(60000);
        }
        const auto targets = enemies(world, hero);
        REQUIRE(targets.size() == 1);
        const auto gap = [&] {
            return world.ecs().get<TransformComponent>(targets.front()).position.x -
                   world.ecs().get<TransformComponent>(hero).position.x;
        };
        REQUIRE(gap() > Fixed::fromInt(400));
        int settled = 0;
        const auto boundary = Fixed::fromInt(roleId == 104 ? 300 : 250);
        Fixed stoppedGap;
        for (int i = 0; i < 360 && settled < 30; ++i)
        {
            const auto input = controller.sample(world, hero, sampler);
            REQUIRE(input.has_value());
            REQUIRE(input->pressed == InputKey::None);
            if (input->direction == InputDirection::Neutral)
            {
                if (settled == 0)
                    stoppedGap = gap();
                REQUIRE(gap() == stoppedGap);
                REQUIRE(gap() >= boundary - Fixed::fromInt(20));
                REQUIRE(gap() <= boundary + Fixed::fromInt(20));
                ++settled;
            }
            else
            {
                REQUIRE(settled == 0);
                REQUIRE(input->direction == InputDirection::Right);
            }
            REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
        }
        CHECK(settled == 30);
    }

    SUBCASE("one active opponent takes damage from unmodified samples")
    {
        const Entity hero = bootRoom(world, 0, true, loadout::defaultSetup(101));
        Entity target{};
        Fixed initialHp;
        bool hit = false;
        for (int i = 0; i < 600 && !hit; ++i)
        {
            if (!target.value)
            {
                const auto targets = enemies(world, hero);
                if (!targets.empty())
                {
                    REQUIRE(targets.size() == 1);
                    target = targets.front();
                    initialHp = world.ecs().get<HealthComponent>(target).hp;
                }
            }
            const auto input = controller.sample(world, hero, sampler);
            REQUIRE(input.has_value());
            if (!target.value)
                REQUIRE(input->pressed == InputKey::None);
            REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
            if (target.value)
                hit = world.ecs().get<HealthComponent>(target).hp < initialHp;
        }
        CHECK(hit);
    }

    SUBCASE("920100 actually begins from rest at gap 400")
    {
        auto setup = loadout::defaultSetup(101);
        std::fill(setup.hotbarLeafIds.begin() + 1, setup.hotbarLeafIds.end(), conf::SkillLeafId::None);
        room.monsterPosX = {room.actorPosX.at(0) + 400};
        const Entity hero = startRoom(world, setup);
        const auto targets = enemies(world, hero);
        REQUIRE(targets.size() == 1);
        const auto startX = world.ecs().get<TransformComponent>(hero).position.x;
        REQUIRE(world.ecs().get<TransformComponent>(targets.front()).position.x - startX == Fixed::fromInt(400));
        const auto input = controller.sample(world, hero, sampler);
        REQUIRE(input.has_value());
        REQUIRE(input->direction == InputDirection::Neutral);
        REQUIRE(input->pressed == InputKey::Hotbar1);
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
        const auto cast = world.ecs().get<SkillCastComponent>(hero).skill;
        REQUIRE(cast != kNoSkill);
        CHECK(world.ecs().get<SkillBookComponent>(hero).skills.at(cast).configId == 920100);
    }

    SUBCASE("920100 leaves the queue empty until its animation ends")
    {
        auto setup = loadout::defaultSetup(101);
        SUBCASE("another hotbar is ready") { REQUIRE(setup.hotbarLeafIds.at(1) != conf::SkillLeafId::None); }
        SUBCASE("only a non-continuation basic attack is ready")
        {
            std::fill(setup.hotbarLeafIds.begin() + 1, setup.hotbarLeafIds.end(), conf::SkillLeafId::None);
        }
        room.monsterPosX = {room.actorPosX.at(0) + 200};
        const Entity hero = startRoom(world, setup);
        // 确保首招结束后仍有活靶可供下一次选招。
        const auto targets = enemies(world, hero);
        REQUIRE(targets.size() == 1);
        auto& targetHp = world.ecs().get<HealthComponent>(targets.front());
        targetHp.prevHp = targetHp.hp = targetHp.maxHp = Fixed::fromInt(1000000);
        const auto first = controller.sample(world, hero, sampler);
        REQUIRE(first.has_value());
        REQUIRE(first->pressed == InputKey::Hotbar1);
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {*first}, {}, {}}));
        const auto opening = world.ecs().get<SkillCastComponent>(hero).skill;
        REQUIRE(opening != kNoSkill);
        REQUIRE(world.ecs().get<SkillBookComponent>(hero).skills.at(opening).configId == 920100);

        bool resumed = false;
        for (int i = 0; i < 300 && !resumed; ++i)
        {
            const auto cast = world.ecs().get<SkillCastComponent>(hero);
            REQUIRE(cast.nextSkill == kNoSkill);
            const auto input = controller.sample(world, hero, sampler);
            REQUIRE(input.has_value());
            if (cast.skill != kNoSkill)
            {
                REQUIRE(cast.skill == opening);
                if (i == 0)
                    CHECK(input->direction == InputDirection::Neutral);
                REQUIRE(input->pressed == InputKey::None);
                REQUIRE(input->held == InputKey::None);
                REQUIRE(input->released == InputKey::None);
            }
            REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
            if (cast.skill == kNoSkill && input->pressed != InputKey::None)
                resumed = world.ecs().get<SkillCastComponent>(hero).skill != kNoSkill;
        }
        CHECK(resumed);
    }

    SUBCASE("SkillAi gates the first hotbar before basic attack fallback")
    {
        auto setup = loadout::defaultSetup(101);
        std::fill(setup.hotbarLeafIds.begin() + 1, setup.hotbarLeafIds.end(), conf::SkillLeafId::None);
        room.monsterPosX = {room.actorPosX.at(0) + 200};
        const Entity hero = startRoom(world, setup);
        const auto targets = enemies(world, hero);
        REQUIRE(targets.size() == 1);
        const Entity enemy = targets.front();
        const auto& config = conf::Config::instance();
        test::ScopedConfigOverride skill(config.get<conf::battle::SkillDef>(920100));
        const auto& rows = config.table<conf::battle::SkillAiDef>();
        const auto row = std::find_if(rows.begin(), rows.end(), [](const auto& r) { return r.id > 100; });
        REQUIRE(row != rows.end());
        test::ScopedConfigOverride gate(*row);
        auto& ai = gate.value();
        ai.mustAll = {1};
        ai.mustAny = {2, 6};
        ai.oppDisX = {0, 300};
        ai.oppDisZ = {100, 200};
        ai.selfHp = {90, 100};
        ai.prob = 100;
        ai.loadCd = ai.checkCd = 0;
        ai.useCount = -1;
        auto& book = world.ecs().get<SkillBookComponent>(hero);
        const auto it = std::find_if(book.skills.begin(), book.skills.end(), [](const auto& runtime) {
            return runtime.configId == 920100;
        });
        REQUIRE(it != book.skills.end());
        it->aiConfigId = ai.id;
        auto sample = [&] {
            const auto input = controller.sample(world, hero, sampler);
            REQUIRE(input.has_value());
            CHECK(input->held == InputKey::None);
            CHECK(input->released == input->pressed);
            return *input;
        };
        SUBCASE("aiGate supplies both spatial and HP conditions when runtime has no row")
        {
            it->aiConfigId = -1;
            skill.value().aiGate = ai.id;
            CHECK(sample().pressed == InputKey::Hotbar1);
            ai.selfHp = {0, 20};
            CHECK(sample().pressed == InputKey::Attack);
            ai.oppDisZ = {0, 30};
            CHECK(sample().pressed == InputKey::Hotbar1);
            ai.oppDisX = {0, 50};
            CHECK(sample().pressed == InputKey::Attack);
        }
        SUBCASE("mustAll HP veto survives a passing mustAny distance")
        {
            ai.mustAll = {6};
            ai.mustAny = {1, 2};
            ai.selfHp = {0, 20};
            CHECK(sample().pressed == InputKey::Attack);
            ai.selfHp = {90, 100};
            CHECK(sample().pressed == InputKey::Hotbar1);
        }
        SUBCASE("zero probability falls through and 100 always emits without touching shared RNG")
        {
            ai.prob = 0;
            const auto hash = world.hash();
            auto rng = world.ecs().singleton<RngState>().random;
            CHECK(sample().pressed == InputKey::Attack);
            ai.prob = 100;
            for (int i = 0; i < 512; ++i)
                REQUIRE(sample().pressed == InputKey::Hotbar1);
            auto after = world.ecs().singleton<RngState>().random;
            CHECK(after.next() == rng.next());
            CHECK(world.hash() == hash);
        }
        SUBCASE("duplicate option queries do not roll or advance load, check or uses")
        {
            ai.loadCd = 50;
            ai.checkCd = 80;
            ai.useCount = 1;
            const auto hash = world.hash();
            for (int i = 0; i < 2; ++i)
            {
                const auto options = view::readAutoFightSkillOptions(world, hero, enemy);
                REQUIRE_FALSE(options.empty());
                const auto& first = options.front();
                REQUIRE(first.key == InputKey::Hotbar1);
                CHECK(first.inRange);
                CHECK(first.loadCdMs == 50);
                CHECK(first.checkCdMs == 80);
                CHECK(first.useCount == 1);
                CHECK(world.hash() == hash);
            }
            // 0、33、66 ms：只推进世界，避免回退普攻的动画影响下一次检查。
            const auto advance = [&] { REQUIRE(world.tick(FrameInput{world.frame() + 1, {}, {}, {}})); };
            CHECK(sample().pressed == InputKey::Attack);
            advance();
            CHECK(sample().pressed == InputKey::Attack);
            advance();
            REQUIRE(sample().pressed == InputKey::Hotbar1);
            // 丢弃终键仍触发 80 ms 检查间隔，未进入施放则保留最后一次使用机会。
            advance();
            CHECK(sample().pressed == InputKey::Attack);
            advance();
            CHECK(sample().pressed == InputKey::Attack);
            advance();
            CHECK(sample().pressed == InputKey::Hotbar1);
        }
        SUBCASE("a confirmed cast consumes the last use even after check cooldown expires")
        {
            ai.checkCd = 80;
            ai.useCount = 1;
            auto ready = world.clone();
            const auto input = sample();
            REQUIRE(input.pressed == InputKey::Hotbar1);
            REQUIRE(world.tick(FrameInput{world.frame() + 1, {input}, {}, {}}));
            const auto cast = world.ecs().get<SkillCastComponent>(hero).skill;
            REQUIRE(cast != kNoSkill);
            REQUIRE(world.ecs().get<SkillBookComponent>(hero).skills.at(cast).configId == 920100);
            sample();
            // 使用同一房间的就绪快照隔离施放动画和技能自身冷却。
            for (int elapsed = 1; elapsed <= 4; ++elapsed)
            {
                ready.ecs().singleton<WorldClock>().frame = world.frame() + elapsed;
                const auto next = controller.sample(ready, hero, sampler);
                REQUIRE(next.has_value());
                CHECK(next->pressed == InputKey::Attack);
            }
        }
    }

    SUBCASE("11012 uses actual command history and cancels on manual input or target loss")
    {
        auto setup = loadout::defaultSetup(101, static_cast<conf::ProfessionId>(11));
        std::fill(setup.hotbarLeafIds.begin(), setup.hotbarLeafIds.end(), conf::SkillLeafId::None);
        room.monsterPosX = {room.actorPosX.at(0) + 200};
        const Entity hero = startRoom(world, setup);
        const auto targets = enemies(world, hero);
        REQUIRE(targets.size() == 1);
        REQUIRE(world.ecs().get<SkillBookComponent>(hero).commands.size() == 1);
        const auto leaf = static_cast<conf::SkillLeafId>(11012);
        test::ScopedConfigOverride command(conf::Config::instance().getById<conf::battle::CommandDef>(leaf));
        auto replay = world.clone();
        auto step = [&] {
            const auto input = controller.sample(world, hero, sampler);
            REQUIRE(input.has_value());
            REQUIRE(input->lateSteps.empty());
            REQUIRE(input->held == InputKey::None);
            REQUIRE(input->released == input->pressed);
            const FrameInput frame{world.frame() + 1, {*input}, {}, {}};
            REQUIRE(world.tick(frame));
            REQUIRE(replay.tick(frame));
            REQUIRE(replay.hash() == world.hash());
            return *input;
        };
        auto begin = [&] {
            const auto first = step();
            REQUIRE(first.direction == InputDirection::Left);
            REQUIRE(first.pressed == InputKey::None);
        };
        auto restart = [&] {
            // 中断前的后退可能已改变朝向，恢复时先转回目标再重新输入首步。
            if (world.ecs().get<TransformComponent>(hero).towardX < 0)
            {
                const auto turn = step();
                REQUIRE(turn.direction == InputDirection::Right);
                REQUIRE(turn.pressed == InputKey::None);
            }
            begin();
        };
        SUBCASE("two down steps require separate history entries")
        {
            auto& steps = command.value().steps;
            REQUIRE(steps.size() == 4);
            const auto down = steps.at(1);
            REQUIRE(down.direction == conf::battle::CommandDirection::Down);
            steps.insert(steps.begin() + 2, down);
            begin();
            for (const auto expected : {InputDirection::Down, InputDirection::Neutral, InputDirection::Down})
            {
                const auto input = step();
                REQUIRE(input.direction == expected);
                REQUIRE(input.pressed == InputKey::None);
            }
            const auto finish = step();
            REQUIRE(finish.direction == InputDirection::Right);
            REQUIRE(finish.pressed == InputKey::Skill);
            const auto cast = world.ecs().get<SkillCastComponent>(hero).skill;
            REQUIRE(cast != kNoSkill);
            CHECK(world.ecs().get<SkillBookComponent>(hero).skills.at(cast).leafId == leaf);
        }
        SUBCASE("off-bar command actually casts the configured leaf")
        {
            begin();
            const auto down = step();
            REQUIRE(down.direction == InputDirection::Down);
            REQUIRE(down.pressed == InputKey::None);
            const auto finish = step();
            REQUIRE(finish.direction == InputDirection::Right);
            REQUIRE(finish.pressed == InputKey::Skill);
            const auto& book = world.ecs().get<SkillBookComponent>(hero);
            const auto cast = world.ecs().get<SkillCastComponent>(hero).skill;
            REQUIRE(cast != kNoSkill);
            CHECK(book.skills.at(cast).leafId == static_cast<conf::SkillLeafId>(11012));
            CHECK(book.commandHistoryFloor > 0);
            CHECK(world.ecs().get<TransformComponent>(hero).towardX == 1);
        }
        SUBCASE("back-facing command turns before recording its first relative step on either side")
        {
            int side = 1;
            SUBCASE("enemy to the left") { side = -1; }
            SUBCASE("enemy to the right") { side = 1; }
            auto& actor = world.ecs().get<TransformComponent>(hero);
            actor.position.x = Fixed::fromInt(750);
            actor.towardX = -side;
            auto& enemy = world.ecs().get<TransformComponent>(targets.front());
            enemy.position = actor.position;
            enemy.position.x += Fixed::fromInt(200 * side);
            replay = world.clone();
            REQUIRE(replay.hash() == world.hash());
            const auto forward = side > 0 ? InputDirection::Right : InputDirection::Left;
            const auto back = side > 0 ? InputDirection::Left : InputDirection::Right;
            // 起步到实际转身可能需要两个逻辑帧，首步必须使用转身后的朝向。
            for (int i = 0; i < 2 && world.ecs().get<TransformComponent>(hero).towardX != side; ++i)
            {
                const auto turn = step();
                REQUIRE(turn.direction == forward);
                REQUIRE(turn.pressed == InputKey::None);
            }
            REQUIRE(world.ecs().get<TransformComponent>(hero).towardX == side);
            for (const auto expected : {back, InputDirection::Down})
            {
                const auto input = step();
                REQUIRE(input.direction == expected);
                REQUIRE(input.pressed == InputKey::None);
            }
            const auto finish = step();
            REQUIRE(finish.direction == forward);
            REQUIRE(finish.pressed == InputKey::Skill);
            const auto cast = world.ecs().get<SkillCastComponent>(hero).skill;
            REQUIRE(cast != kNoSkill);
            const auto& book = world.ecs().get<SkillBookComponent>(hero);
            CHECK(book.skills.at(cast).leafId == leaf);
            CHECK(book.commandHistoryFloor > 0);
            CHECK(world.ecs().get<TransformComponent>(hero).towardX == side);
        }
        SUBCASE("manual Skill alone on f3 cannot complete the automatic prefix")
        {
            const auto startFrame = world.frame();
            begin();
            const auto down = step();
            REQUIRE(down.direction == InputDirection::Down);
            REQUIRE(down.pressed == InputKey::None);
            sampler.setKey(InputKey::Skill, true);
            sampler.setKey(InputKey::Skill, false);
            const auto manual = step();
            REQUIRE(world.frame() == startFrame + 3);
            REQUIRE(manual.direction == InputDirection::Neutral);
            REQUIRE(manual.pressed == InputKey::Skill);
            CHECK(world.ecs().get<SkillCastComponent>(hero).skill == kNoSkill);
            CHECK(world.ecs().get<SkillBookComponent>(hero).commandHistoryFloor == 0);
        }
        SUBCASE("manual control interrupts the sequence before its final key")
        {
            begin();
            sampler.setDirectionKey(DirectionKey::Up, true);
            REQUIRE(step().direction == InputDirection::Up);
            sampler.setDirectionKey(DirectionKey::Up, false);
            for (int i = 0; i < 30; ++i)
            {
                const auto input = step();
                REQUIRE(input.pressed == InputKey::None);
                REQUIRE(input.direction == InputDirection::Neutral);
            }
            CHECK(world.ecs().get<SkillCastComponent>(hero).skill == kNoSkill);
            CHECK(world.ecs().get<SkillBookComponent>(hero).commandHistoryFloor == 0);
            restart();
        }
        SUBCASE("the only target disappears mid-command")
        {
            begin();
            for (auto* branch : {&world, &replay})
                branch->ecs().get<StatusFlagsComponent>(targets.front()).add(ExtraState::Stealth);
            for (int i = 0; i < 6; ++i)
                REQUIRE(step().pressed == InputKey::None);
            CHECK(world.ecs().get<SkillCastComponent>(hero).skill == kNoSkill);
            for (auto* branch : {&world, &replay})
                branch->ecs().get<StatusFlagsComponent>(targets.front()).remove(ExtraState::Stealth);
            restart();
        }
    }

    SUBCASE("first profession precedes ordinary hotbar then equipped command in either slot order")
    {
        auto setup = loadout::defaultSetup(101, static_cast<conf::ProfessionId>(11));
        std::fill(setup.hotbarLeafIds.begin(), setup.hotbarLeafIds.end(), conf::SkillLeafId::None);
        const auto advanced = static_cast<conf::SkillLeafId>(11010);
        const auto base = static_cast<conf::SkillLeafId>(10050);
        const auto command = static_cast<conf::SkillLeafId>(11012);
        setup.hotbarLeafIds[0] = command;
        SUBCASE("base before first profession")
        {
            setup.hotbarLeafIds[1] = base;
            setup.hotbarLeafIds[2] = advanced;
        }
        SUBCASE("first profession before base")
        {
            setup.hotbarLeafIds[1] = advanced;
            setup.hotbarLeafIds[2] = base;
        }
        room.monsterPosX = {room.actorPosX.at(0) + 200};
        const Entity hero = startRoom(world, setup);
        auto& health = world.ecs().get<HealthComponent>(hero);
        health.mp = health.maxMp;
        auto& book = world.ecs().get<SkillBookComponent>(hero);
        for (const auto leaf : {advanced, base})
        {
            const auto& ids = setup.hotbarLeafIds;
            const auto index = std::find(ids.begin(), ids.end(), leaf) - ids.begin();
            const auto input = controller.sample(world, hero, sampler);
            REQUIRE(input.has_value());
            CHECK(input->pressed == hotbarKey(index));
            for (auto& skill : book.skills)
                if (skill.slot == book.hotbar.at(index))
                {
                    skill.releaseCount = 0;
                    skill.cd = Fixed::fromInt(1000);
                }
        }
        const auto commandStart = controller.sample(world, hero, sampler);
        REQUIRE(commandStart.has_value());
        CHECK(commandStart->direction == InputDirection::Left);
        CHECK(commandStart->pressed == InputKey::None);
        controller.reset();
        health.mp = Fixed{};
        const auto basic = controller.sample(world, hero, sampler);
        REQUIRE(basic.has_value());
        CHECK(basic->pressed == InputKey::Attack);
    }

    SUBCASE("short range alone closes inside the usual band and deals damage")
    {
        auto setup = loadout::defaultSetup(101);
        std::fill(setup.hotbarLeafIds.begin(), setup.hotbarLeafIds.end(), conf::SkillLeafId::None);
        test::ScopedConfigOverride range(conf::Config::instance().get<conf::battle::SkillAiDef>(11));
        range.value().oppDisX = {0, 90};
        const Entity hero = startRoom(world, setup);
        const auto targets = enemies(world, hero);
        REQUIRE(targets.size() == 1);
        const Entity enemy = targets.front();
        const auto initialHp = world.ecs().get<HealthComponent>(enemy).hp;
        bool inside = false;
        bool hit = false;
        for (int i = 0; i < 300 && !hit; ++i)
        {
            const auto input = controller.sample(world, hero, sampler);
            REQUIRE(input.has_value());
            if (!inside && input->pressed != InputKey::None)
            {
                REQUIRE(input->pressed == InputKey::Attack);
                const auto gap = world.ecs().get<TransformComponent>(enemy).position.x -
                                 world.ecs().get<TransformComponent>(hero).position.x;
                REQUIRE(gap > Fixed{});
                REQUIRE(gap < Fixed::fromInt(150));
                inside = true;
            }
            REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
            hit = world.ecs().get<HealthComponent>(enemy).hp < initialHp;
        }
        CHECK(inside);
        CHECK(hit);
    }

    SUBCASE("available hotbar cannot replace or duplicate the queued basic attack continuation")
    {
        room.monsterPosX = {room.actorPosX.at(0) + 200};
        const Entity hero = startRoom(world);
        PlayerInput first;
        first.pressed = first.released = InputKey::Attack;
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {first}, {}, {}}));
        const auto current = [&] {
            const auto index = world.ecs().get<SkillCastComponent>(hero).skill;
            REQUIRE(index != kNoSkill);
            return world.ecs().get<SkillBookComponent>(hero).skills.at(index);
        };
        const auto opening = current();
        REQUIRE(opening.step == 1);
        REQUIRE(opening.stepCount > 1);
        bool queued = false;
        for (int i = 0; i < 90 && current().step == 1; ++i)
        {
            const auto input = controller.sample(world, hero, sampler);
            REQUIRE(input.has_value());
            const auto next = world.ecs().get<SkillCastComponent>(hero).nextSkill;
            if (next != kNoSkill)
            {
                const auto& pending = world.ecs().get<SkillBookComponent>(hero).skills.at(next);
                REQUIRE(pending.slot == opening.slot);
                REQUIRE(pending.step == 2);
                REQUIRE(input->pressed == InputKey::None);
                queued = true;
            }
            else if (input->pressed != InputKey::None)
                REQUIRE(input->pressed == InputKey::Attack);
            REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
        }
        CHECK(queued);
        const auto continuation = current();
        CHECK(continuation.slot == opening.slot);
        CHECK(continuation.step == 2);
    }

    SUBCASE("nearby enemy forces retreat unless a wall blocks the escape")
    {
        room.actorPosX = {400};
        room.monsterPosX = {480};
        const Entity hero = startRoom(world);
        SUBCASE("retreat despite having a ready skill")
        {
            const auto targets = enemies(world, hero);
            REQUIRE(targets.size() == 1);
            const auto gap = [&] {
                return world.ecs().get<TransformComponent>(targets.front()).position.x -
                       world.ecs().get<TransformComponent>(hero).position.x;
            };
            const auto minGap = Fixed::fromInt(150);
            REQUIRE(gap() < minGap);
            for (int i = 0; i < 30 && gap() < minGap; ++i)
            {
                const auto input = controller.sample(world, hero, sampler);
                REQUIRE(input.has_value());
                REQUIRE(input->direction == InputDirection::Left);
                REQUIRE(input->pressed == InputKey::None);
                REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
            }
            REQUIRE(gap() >= minGap);
            CHECK(gap() <= minGap + Fixed::fromInt(20));
            const auto attack = controller.sample(world, hero, sampler);
            REQUIRE(attack.has_value());
            CHECK(attack->direction != InputDirection::Left);
            CHECK(attack->pressed != InputKey::None);
        }
        SUBCASE("counterattack when pinned against the left boundary")
        {
            world.ecs().singleton<MapRegion>().moveRanges = {
                {Fixed::fromInt(380), Fixed{}, Fixed::fromInt(1200), Fixed::fromInt(300)}};
            const auto input = controller.sample(world, hero, sampler);
            REQUIRE(input.has_value());
            CHECK(input->direction != InputDirection::Left);
            REQUIRE(input->pressed != InputKey::None);
            REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
            CHECK(world.ecs().get<SkillCastComponent>(hero).skill != kNoSkill);
        }
    }

    SUBCASE("blocking warning sends neutral and freezes manual recovery")
    {
        const Entity hero = startRoom(world);
        auto idle = [&](int frames) {
            for (int i = 0; i < frames; ++i)
            {
                const auto input = controller.sample(world, hero, sampler);
                REQUIRE(input.has_value());
                REQUIRE(input->direction == InputDirection::Neutral);
                REQUIRE(input->held == InputKey::None);
                REQUIRE(input->pressed == InputKey::None);
                REQUIRE(input->released == InputKey::None);
            }
        };
        auto& warning = world.ecs().singleton<Room>().warning;
        bool recovering = false;
        SUBCASE("during active automation") { CHECK(controller.isActive()); }
        SUBCASE("after ten idle samples")
        {
            sampler.setKey(InputKey::Jump, true);
            const auto pressed = controller.sample(world, hero, sampler);
            REQUIRE(pressed.has_value());
            REQUIRE(pressed->pressed == InputKey::Jump);
            sampler.setKey(InputKey::Jump, false);
            const auto released = controller.sample(world, hero, sampler);
            REQUIRE(released.has_value());
            REQUIRE(released->released == InputKey::Jump);
            idle(10);
            recovering = true;
        }
        warning.phase = BossWarningPhase::BossBlocking;
        warning.startFrame = world.frame() - 1;
        warning.durationFrames = 40;
        idle(40);
        warning = {};
        if (recovering)
            idle(20);
        const auto input = controller.sample(world, hero, sampler);
        REQUIRE(input.has_value());
        CHECK((input->direction != InputDirection::Neutral || input->pressed != InputKey::None));
        CHECK(controller.isActive());
    }
}

TEST_CASE("LocalAutoFight: level one heroes clear 2010101 and 2010102 unaided and stop at final victory")
{
    loadAssets();
    int roleId = 101;
    SUBCASE("role 101") { roleId = 101; }
    SUBCASE("role 102") { roleId = 102; }
    SUBCASE("role 104") { roleId = 104; }
    World world;
    const Entity hero = bootRoom(world, 0, true, loadout::defaultSetup(roleId));
    InputSampler sampler;
    gameui::LocalAutoFightController controller;
    controller.reset();
    bool wonFirst = false;
    bool castFirst = false;
    bool castSecond = false;
    InputDirection previous = InputDirection::Neutral;
    int reversals = 0;
    for (int i = 0; i < 3600; ++i)
    {
        const auto room = view::readBattleRoom(world, hero);
        CAPTURE(roleId);
        CAPTURE(i);
        CAPTURE(room.roomId);
        if (room.roomId == 2010102 && room.victory)
            break;
        REQUIRE_FALSE(room.failure);
        REQUIRE_FALSE(room.reviving);
        const bool casting = world.ecs().get<SkillCastComponent>(hero).skill != kNoSkill;
        if (room.roomId == 2010101)
        {
            wonFirst |= room.victory;
            castFirst |= casting;
        }
        else
        {
            REQUIRE(room.roomId == 2010102);
            castSecond |= casting;
        }
        const auto input = controller.sample(world, hero, sampler);
        REQUIRE(input.has_value());
        REQUIRE(controller.isActive());
        const auto direction = input->direction;
        const bool reversed = (previous == InputDirection::Left && direction == InputDirection::Right) ||
                              (previous == InputDirection::Right && direction == InputDirection::Left) ||
                              (previous == InputDirection::Up && direction == InputDirection::Down) ||
                              (previous == InputDirection::Down && direction == InputDirection::Up);
        reversals = reversed ? reversals + 1 : 0;
        REQUIRE(reversals < 6);
        previous = direction;
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
    }
    CHECK(castFirst);
    CHECK(wonFirst);
    CHECK(castSecond);
    const auto finalRoom = view::readBattleRoom(world, hero);
    REQUIRE(finalRoom.roomId == 2010102);
    REQUIRE(finalRoom.victory);
    REQUIRE_FALSE(finalRoom.hasNextRoom);
    const auto stopped = controller.sample(world, hero, sampler);
    REQUIRE(stopped.has_value());
    CHECK(stopped->direction == InputDirection::Neutral);
    CHECK(stopped->pressed == InputKey::None);
    CHECK_FALSE(controller.isActive());
}

TEST_CASE("LocalAutoFight: intermediate victory walks through the active portal and continues")
{
    loadAssets();
    World world;
    const Entity hero = startRoom(world);
    Entity portal{};
    world.ecs().each<PortalStateComponent>([&](Entity entity, const PortalStateComponent& state) {
        if (state.roomId == 2010102)
            portal = entity;
    });
    REQUIRE(portal.value != 0);
    const auto touching = [&] {
        const auto& contacts = world.ecs().get<ContactMemoryComponent>(portal).contacts;
        return std::find(contacts.begin(), contacts.end(), hero) != contacts.end();
    };
    bool startsInside = false;
    bool locked = false;
    SUBCASE("walk from spawn")
    {
        REQUIRE_FALSE(touching());
    }
    SUBCASE("leave and re-enter a portal touched while closed")
    {
        world.ecs().get<TransformComponent>(hero).position = world.ecs().get<TransformComponent>(portal).position;
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {}, {}, {}}));
        REQUIRE(world.ecs().get<PortalStateComponent>(portal).phase == PortalPhase::Close);
        REQUIRE(touching());
        startsInside = true;
    }
    SUBCASE("insufficient keys leave the hero idle and the balance intact")
    {
        auto& state = world.ecs().get<PortalStateComponent>(portal);
        state.limit = PortalLimitType::Key;
        state.limitValue = 2;
        world.ecs().singleton<CopyRunState>().portalKeys = 1;
        locked = true;
    }
    const auto targets = enemies(world, hero);
    REQUIRE_FALSE(targets.empty());
    for (const Entity enemy : targets)
        health::rules::applyDelta(world, enemy, -world.ecs().get<HealthComponent>(enemy).hp, HpCause::Hit, hero, {});

    InputSampler sampler;
    gameui::LocalAutoFightController controller;
    controller.reset();
    bool walkedAfterVictory = false;
    bool exited = false;
    bool reentered = false;
    int waiting = 0;
    for (int i = 0; i < 1500 && world.ecs().singleton<Room>().roomId == 2010101; ++i)
    {
        const auto room = view::readBattleRoom(world, hero);
        const auto input = controller.sample(world, hero, sampler);
        REQUIRE(controller.isActive());
        REQUIRE(input.has_value());
        REQUIRE(input->pressed == InputKey::None);
        if (room.victory && room.hasNextRoom)
        {
            if (locked)
            {
                REQUIRE(input->direction == InputDirection::Neutral);
                ++waiting;
            }
            if (startsInside && !walkedAfterVictory)
                REQUIRE(touching());
            walkedAfterVictory |= input->direction != InputDirection::Neutral;
            if (!touching())
                exited = true;
            else if (exited)
                reentered = true;
        }
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
        if (waiting == 120)
            break;
    }
    if (locked)
    {
        CHECK(waiting == 120);
        CHECK(world.ecs().singleton<Room>().roomId == 2010101);
        CHECK(world.ecs().singleton<CopyRunState>().portalKeys == 1);
        return;
    }
    CHECK(walkedAfterVictory);
    if (startsInside)
        CHECK(reentered);
    REQUIRE(world.ecs().singleton<Room>().roomId == 2010102);
    CHECK(controller.sample(world, hero, sampler).has_value());
    CHECK(controller.isActive());
}
