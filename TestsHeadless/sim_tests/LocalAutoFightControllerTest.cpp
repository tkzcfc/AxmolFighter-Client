#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/conf/battle/SkillDef.h"
#include "mugen/conf/tables/ArtifactTables.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/WorldSetup.h"
#include "mugen/sim/artifact/ArtifactRules.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/skill/LoadoutBook.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/skill/CastQuery.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/view/HudView.h"
#include "mugen/sim/view/AutoFightView.h"
#include "ui/battle/LocalAutoFightController.h"

#include <algorithm>
#include <utility>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf;
using namespace mugen::conf::battle;

namespace
{
// 测试用行 id，全部避开源表区间。
int32_t nextTestArmamentId()
{
    static int32_t n = 99033000;
    return n++;
}

int32_t nextTestSkillId()
{
    static int32_t n = 99031010;
    return n++;
}

int32_t nextTestSkillAiId()
{
    static int32_t n = 99034000;
    return n++;
}

// 通用守卫：把自定义行按查找键插入已排序表，析构时撤掉，避免污染其它用例。
template <class T, class KeyFn>
struct RowGuard
{
    std::vector<int32_t> ids;
    KeyFn keyFn;
    explicit RowGuard(KeyFn fn) : keyFn(std::move(fn)) {}
    RowGuard(const RowGuard&) = delete;
    RowGuard& operator=(const RowGuard&) = delete;
    ~RowGuard()
    {
        auto& rows = const_cast<std::vector<T>&>(conf::Config::instance().table<T>());
        for (const int32_t id : ids)
            std::erase_if(rows, [id](const T& row) { return row.id == id; });
        ids.clear();
    }
    template <class Row>
    int32_t add(Row&& row)
    {
        const int32_t id = row.id;
        auto& rows        = const_cast<std::vector<T>&>(conf::Config::instance().table<T>());
        const auto key   = keyFn(row);
        const auto it    = std::lower_bound(rows.begin(), rows.end(), key,
                                              [this](const T& lhs, const decltype(key)& rhs) {
                                                  return keyFn(lhs) < rhs;
                                              });
        rows.insert(it, std::forward<Row>(row));
        ids.push_back(id);
        return id;
    }
};

// 星级表保持 id 有序；运行时按（武装、职业、星级）线性联合查找。
struct ArtifactGuard : RowGuard<conf::ArtifactConfig, int32_t (*)(const conf::ArtifactConfig&)>
{
    ArtifactGuard()
        : RowGuard([](const conf::ArtifactConfig& row) -> int32_t { return row.id; })
    {
    }
};

// SkillAiDef 表按 id 有序，服务 Config::find 的二分查找。
struct SkillAiGuard : RowGuard<conf::battle::SkillAiDef, int32_t (*)(const conf::battle::SkillAiDef&)>
{
    SkillAiGuard()
        : RowGuard([](const conf::battle::SkillAiDef& row) -> int32_t { return row.id; })
    {
    }
};

// 合成星级行；skillAiAuto/skillCd/delay 为空表示作者未写该字段。
conf::ArtifactConfig makeStarRow(int32_t armamentId, int32_t occupation, int32_t star, int32_t skillId)
{
    conf::ArtifactConfig row;
    row.armamentId    = armamentId;
    row.occupation     = occupation;
    row.star           = star;
    row.skillIdPresent = true;
    row.skillId        = skillId;
    row.skill.metadataFound = true;
    return row;
}

// 可控英雄实体：挂上 canCast 门所需的全部组件；神器槽可按用例省略。
Entity spawnPlayer(World& world, int32_t roleId, bool withArtifactSlots = true, uint32_t slot = 0)
{
    const Entity entity = world.ecs().create();
    IdentityComponent identity;
    identity.kind       = SpawnKind::Role;
    identity.configId   = roleId;
    identity.roleType   = EntityRoleType::kHero;
    identity.camp       = EntityCamp::Our;
    identity.hostileMask = kHostileToOurSide;
    world.ecs().add(entity, identity);

    StatsComponent stats;
    stats.base[4]  = Fixed::fromInt(10000);
    stats.base[5]  = Fixed::fromInt(200);
    stats.base[15] = Fixed::fromInt(50);
    world.ecs().add(entity, stats);

    HealthComponent health;
    health.maxHp  = stats.maxHp();
    health.hp     = health.maxHp;
    health.prevHp = health.hp;
    health.maxMp  = Fixed::fromInt(100);
    health.mp     = health.maxMp;
    health.maxEp  = Fixed::fromInt(1000);
    health.ep     = health.maxEp;
    health.prevEp = health.ep;
    world.ecs().add(entity, health);

    world.ecs().add(entity, StatusFlagsComponent{});
    world.ecs().add(entity, PauseComponent{});
    world.ecs().add(entity, IntentComponent{});
    world.ecs().add(entity, BuffListComponent{});
    world.ecs().add(entity, AbilityListComponent{});
    world.ecs().add(entity, TauntTableComponent{});
    world.ecs().add(entity, ComboMeterComponent{});
    world.ecs().add(entity, AngerComponent{});
    // 保留真实普攻，清空装配栏以隔离神器优先级与普攻回退。
    auto setup = loadout::defaultSetup(roleId);
    std::fill(setup.hotbarLeafIds.begin(), setup.hotbarLeafIds.end(), conf::SkillLeafId::None);
    skill::rules::buildSkillBook(world, entity, setup);
    RoleStateComponent roleState;
    world.ecs().add(entity, roleState);
    TransformComponent transform;
    transform.position.x = Fixed::fromInt(400);
    world.ecs().add(entity, transform);
    world.ecs().add(entity, DisplacementComponent{});
    world.ecs().add(entity, MotionStateComponent{});

    PlayerControlComponent control;
    control.slot = slot;
    world.ecs().add(entity, control);
    world.ecs().add(entity, PlayerInputStateComponent{});
    if (withArtifactSlots)
        world.ecs().add(entity, ArtifactSlotsComponent{});
    world.ecs().singleton<PlayerSlots>().entities[slot] = entity;
    return entity;
}

// 敌对靶子：阵营 Enemy 的普通怪物角色；敌对投影取观察者（玩家）侧的 hostileMask。
Entity spawnHostile(World& world, int32_t roleId)
{
    const Entity entity = world.ecs().create();
    IdentityComponent identity;
    identity.kind        = SpawnKind::Role;
    identity.configId    = roleId;
    identity.roleType    = EntityRoleType::kMonster;
    identity.camp        = EntityCamp::Enemy;
    identity.hostileMask = kHostileToEnemySide;
    world.ecs().add(entity, identity);
    TransformComponent transform;
    transform.position.x = Fixed::fromInt(600);
    world.ecs().add(entity, transform);
    HealthComponent health;
    health.prevHp = health.hp = health.maxHp = Fixed::fromInt(1000);
    world.ecs().add(entity, health);
    world.ecs().add(entity, RoleStateComponent{});
    return entity;
}

// 无房间无副本，使用真实角色和装配配置。
void initBareWorld(World& world)
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    WorldSetup setup;
    setup.seed      = 31;
    setup.mode      = WorldMode::Battle;
    setup.aiEnabled = false;
    REQUIRE(world.init(setup));
}

// 占用两槽的合成世界：每槽一个星级行，作者 skill_ai_auto 由构造参数注入；
// 可选是否挂神器组件、是否生成敌对靶子。
struct AutoFightWorld
{
    World world;
    ArtifactGuard artifacts;
    SkillAiGuard skillAis;
    Entity player{};
    Entity hostile{};
    int32_t skillOne = 0;
    int32_t skillTwo = 0;
    int32_t armamentOne = 0;
    int32_t armamentTwo = 0;

    AutoFightWorld(bool withArtifactSlots = true, bool withHostile = true,
                   std::vector<int64_t> skillAiAutoOne = {}, std::vector<int64_t> skillAiAutoTwo = {})
    {
        initBareWorld(world);
        player = spawnPlayer(world, 101, withArtifactSlots);
        if (withHostile)
            hostile = spawnHostile(world, 21881);

        armamentOne = nextTestArmamentId();
        armamentTwo = nextTestArmamentId();
        skillOne = nextTestSkillId();
        skillTwo = nextTestSkillId();
        conf::ArtifactConfig one = makeStarRow(armamentOne, 1, 3, skillOne);
        one.skill.skillAiAuto     = std::move(skillAiAutoOne);
        conf::ArtifactConfig two = makeStarRow(armamentTwo, 1, 5, skillTwo);
        two.skill.skillAiAuto     = std::move(skillAiAutoTwo);
        artifacts.add(std::move(one));
        artifacts.add(std::move(two));

        if (withArtifactSlots)
        {
            PlayerSetup setup;
            setup.slot = 0;
            setup.artifactSlots.push_back({armamentOne, 1, 3});
            setup.artifactSlots.push_back({armamentTwo, 1, 5});
            world.ecs().get<ArtifactSlotsComponent>(player) = artifact::rules::buildSlots(setup);
        }
    }

    ArtifactSlotState& slot(int32_t index)
    {
        return world.ecs().get<ArtifactSlotsComponent>(player).slots[static_cast<size_t>(index - 1)];
    }

    // 与普攻共用近距离靶子，明确限制神器的横向与纵深射程。
    void addSkillAi(int32_t id)
    {
        conf::battle::SkillAiDef def;
        def.id = id;
        def.mustAll = {1, 2};
        def.oppDisX = {0, 300};
        def.oppDisZ = {-30, 30};
        skillAis.add(std::move(def));
    }
};

// 采样一次自动战斗输入；物理采样器保持空，模拟玩家无任何实体输入。
std::optional<PlayerInput> sampleAuto(AutoFightWorld& h, gameui::LocalAutoFightController& controller)
{
    InputSampler sampler;
    return controller.sample(h.world, h.player, sampler);
}
}  // namespace

TEST_CASE("LocalAutoFight: role 104 reverses a blocked patrol before detecting stationary enemies")
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));

    WorldSetup setup;
    setup.seed = 314159;
    setup.copyId = 101;
    setup.roomId = 2010101;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(104);
    player.slot = 0;
    player.level = 1;
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    auto& ecs = world.ecs();
    const auto hero = ecs.singleton<PlayerSlots>().entities.at(0);
    const auto& room = ecs.singleton<mugen::sim::RoomState>();
    for (int i = 0; i < 600 && room.state != mugen::RoomState::Process; ++i)
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {}, {}, {}}));
    REQUIRE(room.state == mugen::RoomState::Process);
    auto& self = ecs.get<TransformComponent>(hero);
    self.position.x = Fixed::fromInt(1350);
    self.towardX = 1;
    ecs.each<IdentityComponent, TransformComponent>([&](Entity, const IdentityComponent& id, TransformComponent& t) {
        if (id.kind == SpawnKind::Role && id.camp == EntityCamp::Enemy)
        {
            t.position = self.position;
            t.position.x = Fixed::fromInt(300);
        }
    });
    REQUIRE_FALSE(view::readAutoFightTarget(world, hero, {}).has_value());
    InputSampler sampler;
    gameui::LocalAutoFightController controller;
    controller.reset();
    // 右侧路线可能先被传送门拦下，折返无需实际贴墙。
    bool movedLeft = false;
    for (int i = 0; i < 300; ++i)
    {
        REQUIRE(room.roomId == setup.roomId);
        REQUIRE(room.state == mugen::RoomState::Process);
        const auto x = ecs.get<TransformComponent>(hero).position.x;
        movedLeft |= x < Fixed::fromInt(1350);
        if (const auto target = view::readAutoFightTarget(world, hero, {}))
        {
            CHECK(movedLeft);
            CHECK(x <= Fixed::fromInt(1300));
            CHECK(target->delta.x >= Fixed::fromInt(-1000));
            return;
        }
        const auto input = controller.sample(world, hero, sampler);
        REQUIRE(input.has_value());
        REQUIRE(input->pressed == InputKey::None);
        REQUIRE(view::autoFightMoveSafe(world, hero, input->direction));
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
    }
    FAIL("Patrol failed to return within detection range in 300 frames");
}

TEST_CASE("LocalAutoFight: signed target scope and invalid locks")
{
    AutoFightWorld h;
    const auto& config = conf::Config::instance();
    const auto& role = config.get<RoleDef>(101);
    test::ScopedConfigOverride ai(config.get<AiDef>(role.aiId.at(0)));
    ai.value().targetScopeX = {-200, 80};
    ai.value().targetScopeZ = {-30, 10};
    const Entity other = spawnHostile(h.world, 21881);
    auto& ecs = h.world.ecs();
    auto& pos = ecs.get<TransformComponent>(other).position;
    auto expect = [&](Entity preferred, Entity expected) {
        const auto target = view::readAutoFightTarget(h.world, h.player, preferred);
        REQUIRE(target.has_value());
        CHECK(target->entity == expected);
    };
    pos.x = Fixed::fromInt(320);
    pos.z = Fixed::fromInt(-10);
    expect({}, other);
    SUBCASE("inclusive edges and immediate eviction beyond either axis")
    {
        pos.x = Fixed::fromInt(319);
        expect(other, h.hostile);
        pos.x = Fixed::fromInt(320);
        pos.z = Fixed::fromInt(-11);
        expect(other, h.hostile);
        pos.z = Fixed::fromInt(30);
        expect({}, other);
        pos.z = Fixed::fromInt(31);
        expect(other, h.hostile);
        ecs.get<TransformComponent>(h.hostile).position.x = Fixed::fromInt(601);
        CHECK_FALSE(view::readAutoFightTarget(h.world, h.player, h.hostile).has_value());
        return;
    }
    ecs.get<TauntTableComponent>(h.player).entries.push_back({other, Fixed::fromInt(5), 1});
    SUBCASE("inactive") { ecs.add(other, InactiveComponent{}); }
    SUBCASE("despawning") { ecs.add(other, DespawningComponent{}); }
    SUBCASE("friendly") { ecs.get<IdentityComponent>(other).camp = EntityCamp::Our; }
    SUBCASE("untargetable") { ecs.get<HealthComponent>(other).beHitEnabled = false; }
    SUBCASE("zero hp before death") { ecs.get<HealthComponent>(other).hp = {}; }
    SUBCASE("death requested") { ecs.get<RoleStateComponent>(other).deathRequested = true; }
    SUBCASE("stealth")
    {
        ecs.add(other, StatusFlagsComponent{});
        ecs.get<StatusFlagsComponent>(other).add(ExtraState::Stealth);
    }
    expect(other, h.hostile);
}

TEST_CASE("LocalAutoFight: taunt release, damage and ten seconds reconsider a live lock")
{
    AutoFightWorld h;
    const auto& config = conf::Config::instance();
    test::ScopedConfigOverride ai(config.get<AiDef>(config.get<RoleDef>(101).aiId.at(0)));
    ai.value().targetScopeX = {-500, 500};
    ai.value().targetScopeZ = {-50, 50};
    const Entity other = spawnHostile(h.world, 21881);
    auto& ecs = h.world.ecs();
    auto& x = ecs.get<TransformComponent>(other).position.x;
    x = Fixed::fromInt(100);
    auto& frame = ecs.singleton<WorldClock>().frame;
    frame = 1;
    gameui::LocalAutoFightController controller;
    controller.reset();
    auto attack = [&](InputDirection expected) {
        const auto input = sampleAuto(h, controller);
        REQUIRE(input.has_value());
        REQUIRE(input->pressed == InputKey::Attack);
        REQUIRE(input->direction == expected);
    };
    attack(InputDirection::Neutral);
    x = Fixed::fromInt(220);
    SUBCASE("removing a taunt releases its still visible target")
    {
        auto& entries = ecs.get<TauntTableComponent>(h.player).entries;
        entries.push_back({other, Fixed::fromInt(5), 1});
        ++frame;
        attack(InputDirection::Left);
        entries.clear();
        x = Fixed::fromInt(180);
        ++frame;
        attack(InputDirection::Neutral);
    }
    SUBCASE("only HP loss triggers reconsideration at 300 elapsed frames")
    {
        bool damaged = false;
        SUBCASE("damage during the interval") { damaged = true; }
        SUBCASE("unchanged HP keeps the lock") { damaged = false; }
        for (frame = 2; frame <= 300; ++frame)
        {
            if (damaged && frame == 80)
                ecs.get<HealthComponent>(h.player).hp -= Fixed::fromInt(1);
            attack(InputDirection::Neutral);
            attack(InputDirection::Neutral);
        }
        attack(damaged ? InputDirection::Left : InputDirection::Neutral);
    }
}

// 本地自动战斗的神器偏好：仅在占用、可施放、作者允许自动且存在敌对目标时，
// 每槽连续就绪期间发一次 Artifact1/2，其余回退装配栏-普攻顺序。
TEST_CASE("LocalAutoFight")
{
    SUBCASE("no hostile target stays neutral even with ready artifacts")
    {
        const int32_t skillAiOne = nextTestSkillAiId();
        const int32_t skillAiTwo = nextTestSkillAiId();
        AutoFightWorld h(true, false, std::vector<int64_t>{skillAiOne}, std::vector<int64_t>{skillAiTwo});
        h.addSkillAi(skillAiOne);
        h.addSkillAi(skillAiTwo);

        gameui::LocalAutoFightController controller;
        controller.reset();
        for (int frame = 0; frame < 2; ++frame)
        {
            const auto input = sampleAuto(h, controller);
            REQUIRE(input.has_value());
            CHECK(input->direction == InputDirection::Neutral);
            CHECK(input->held == InputKey::None);
            CHECK(input->pressed == InputKey::None);
            CHECK(input->released == InputKey::None);
            CHECK(controller.isActive());
        }
    }

    SUBCASE("only a living target in reach consumes the ready artifact")
    {
        const auto ai = nextTestSkillAiId();
        AutoFightWorld h(true, true, {ai});
        h.addSkillAi(ai);
        gameui::LocalAutoFightController controller;
        controller.reset();
        auto& position = h.world.ecs().get<TransformComponent>(h.hostile).position;
        const auto melee = position;
        auto checkMovement = [&](InputDirection direction) {
            const auto input = sampleAuto(h, controller);
            REQUIRE(input.has_value());
            CHECK(input->direction == direction);
            CHECK(input->held == InputKey::None);
            CHECK(input->pressed == InputKey::None);
            CHECK(input->released == InputKey::None);
        };
        position.x = Fixed::fromInt(1000);
        checkMovement(InputDirection::Right);
        position = melee;
        position.z = Fixed::fromInt(120);
        checkMovement(InputDirection::Up);
        position = melee;
        position.x = Fixed::fromInt(405);
        checkMovement(InputDirection::Left);
        position = melee;
        const auto inRange = sampleAuto(h, controller);
        REQUIRE(inRange.has_value());
        CHECK(inRange->pressed == InputKey::Artifact1);
        auto& health = h.world.ecs().get<HealthComponent>(h.hostile);
        health.dead = true;
        health.hp = Fixed{};
        checkMovement(InputDirection::Neutral);
        CHECK(controller.isActive());
    }

    SUBCASE("terminal victory stops autofight")
    {
        AutoFightWorld h;
        auto& room = h.world.ecs().singleton<mugen::sim::RoomState>();
        room.enabled = true;
        room.state = mugen::RoomState::End;
        room.victory = true;
        REQUIRE_FALSE(view::readBattleRoom(h.world, h.player).hasNextRoom);
        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto input = sampleAuto(h, controller);
        CHECK_FALSE(controller.isActive());
        REQUIRE(input.has_value());
        CHECK(input->direction == InputDirection::Neutral);
        CHECK(input->pressed == InputKey::None);
    }

    SUBCASE("a closer enemy takes over only after the locked target dies")
    {
        AutoFightWorld h;
        const Entity other = spawnHostile(h.world, 21881);
        auto& otherX = h.world.ecs().get<TransformComponent>(other).position.x;
        otherX = Fixed::fromInt(50);
        gameui::LocalAutoFightController controller;
        controller.reset();
        auto checkAttack = [&](InputDirection direction) {
            const auto input = sampleAuto(h, controller);
            REQUIRE(input.has_value());
            CHECK(input->direction == direction);
            CHECK(input->pressed == InputKey::Attack);
        };
        checkAttack(InputDirection::Neutral);
        otherX = Fixed::fromInt(220);
        checkAttack(InputDirection::Neutral);
        auto& health = h.world.ecs().get<HealthComponent>(h.hostile);
        health.dead = true;
        health.hp = Fixed{};
        checkAttack(InputDirection::Left);
    }

    SUBCASE("negative chase bounds work on both sides at zero depth")
    {
        AutoFightWorld h;
        const auto& config = conf::Config::instance();
        const auto& role = config.get<conf::battle::RoleDef>(101);
        REQUIRE_FALSE(role.aiId.empty());
        test::ScopedConfigOverride ai(config.get<conf::battle::AiDef>(role.aiId.front()));
        ai.value().chaseScopeX = {-250, -150};
        ai.value().chaseScopeZ = {0, 0};
        for (auto& skill : h.world.ecs().get<SkillBookComponent>(h.player).skills)
        {
            skill.releaseCount = 0;
            skill.cd = Fixed::fromInt(1000);
        }
        gameui::LocalAutoFightController controller;
        controller.reset();
        auto check = [&](int x, InputDirection expected) {
            h.world.ecs().get<TransformComponent>(h.hostile).position.x = Fixed::fromInt(x);
            const auto input = sampleAuto(h, controller);
            REQUIRE(input.has_value());
            CHECK(input->direction == expected);
            CHECK(input->pressed == InputKey::None);
        };
        check(700, InputDirection::Right);
        check(600, InputDirection::Neutral);
        check(480, InputDirection::Left);
        check(320, InputDirection::Right);
        check(200, InputDirection::Neutral);
        check(100, InputDirection::Left);
    }

    SUBCASE("a target crossing behind the player turns the next attack")
    {
        AutoFightWorld h;
        gameui::LocalAutoFightController controller;
        controller.reset();
        auto& position = h.world.ecs().get<TransformComponent>(h.hostile).position;
        position = h.world.ecs().get<TransformComponent>(h.player).position;
        const auto overlap = sampleAuto(h, controller);
        REQUIRE(overlap.has_value());
        CHECK(overlap->direction == InputDirection::Left);
        CHECK(overlap->pressed == InputKey::None);
        position.x -= Fixed::fromInt(200);
        const auto behind = sampleAuto(h, controller);
        REQUIRE(behind.has_value());
        CHECK(behind->direction == InputDirection::Left);
        CHECK(behind->pressed == InputKey::Attack);
    }

    SUBCASE("visible taunt target wins and removal returns to the nearest enemy")
    {
        AutoFightWorld h;
        const Entity taunter = spawnHostile(h.world, 21881);
        h.world.ecs().get<TransformComponent>(h.hostile).position.x = Fixed::fromInt(600);
        h.world.ecs().get<TransformComponent>(taunter).position.x = Fixed::fromInt(200);
        h.world.ecs().get<TauntTableComponent>(h.player).entries.push_back({taunter, Fixed::fromInt(5), 1});
        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto taunted = sampleAuto(h, controller);
        REQUIRE(taunted.has_value());
        CHECK(taunted->direction == InputDirection::Left);
        h.world.ecs().get<TauntTableComponent>(h.player).entries.clear();
        const auto nearest = sampleAuto(h, controller);
        REQUIRE(nearest.has_value());
        CHECK(nearest->direction == InputDirection::Neutral);
        CHECK(nearest->pressed == InputKey::Attack);
    }

    SUBCASE("AiDirect uses the real basic attack SkillDef gate")
    {
        AutoFightWorld h;
        const auto index = skill::rules::resolveCastSkill(h.world, h.player, basicActionKey(EnumBasicAction::Attack));
        REQUIRE(index != kNoSkill);
        auto& runtime = h.world.ecs().get<SkillBookComponent>(h.player).skills.at(index);
        const auto& config = conf::Config::instance();
        const auto gate = config.get<conf::battle::SkillDef>(runtime.configId).aiGate;
        REQUIRE(gate > 0);
        test::ScopedConfigOverride overrideAi(config.get<SkillAiDef>(gate));
        auto& def = overrideAi.value();
        def.mustAll = {1, 2};
        def.mustAny.clear();
        def.oppDisX = {0, 300};
        def.oppDisZ = {-30, 30};
        def.useCount = 1;
        def.checkCd = 500;
        // 玩家普攻由 SkillDef 提供门槛，AiDirect 从运行段和意图读取配置与目标。
        runtime.aiConfigId = gate;
        runtime.aiUseCount = def.useCount;
        runtime.aiLoadCd = runtime.aiCheckCd = Fixed{};
        h.world.ecs().get<IntentComponent>(h.player).target = h.hostile;
        const auto query = [&] {
            return skill::rules::queryCastAvailability(h.world, h.player, index, CastSource::AiDirect);
        };
        SUBCASE("SkillAi condition query leaves counters and RNG untouched")
        {
            const auto beforeHash = h.world.hash();
            CHECK(query() == skill::rules::CastAvailability::Ok);
            CHECK(query() == skill::rules::CastAvailability::Ok);
            CHECK(runtime.aiUseCount == 1);
            CHECK(runtime.aiCheckCd == Fixed{});
            CHECK(h.world.hash() == beforeHash);
        }
        SUBCASE("mustAll and zero probability reject AI preparation")
        {
            def.mustAll = {999};
            CHECK(query() == skill::rules::CastAvailability::SkillAiRejected);
            def.mustAll.clear();
            def.prob = 0;
            REQUIRE(query() == skill::rules::CastAvailability::Ok);
            CHECK_FALSE(skill::rules::prepareCast(h.world, h.player, index, CastSource::AiDirect).has_value());
            CHECK(runtime.aiCheckCd == Fixed::fromInt(500));
            CHECK(runtime.aiUseCount == 1);
        }
    }

    SUBCASE("hostile with empty skill_ai_auto never emits artifact")
    {
        AutoFightWorld h(true, true, {}, {});
        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto input = sampleAuto(h, controller);
        REQUIRE(input.has_value());
        CHECK(input->pressed == InputKey::Attack);
    }

    SUBCASE("hostile permits artifact1 then artifact2 then attack")
    {
        const int32_t skillAiOne = nextTestSkillAiId();
        const int32_t skillAiTwo = nextTestSkillAiId();
        AutoFightWorld h(true, true, std::vector<int64_t>{skillAiOne}, std::vector<int64_t>{skillAiTwo});
        h.addSkillAi(skillAiOne);
        h.addSkillAi(skillAiTwo);

        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto first = sampleAuto(h, controller);
        REQUIRE(first.has_value());
        CHECK(first->pressed == InputKey::Artifact1);
        CHECK(first->released == InputKey::Artifact1);
        const auto second = sampleAuto(h, controller);
        REQUIRE(second.has_value());
        CHECK(second->pressed == InputKey::Artifact2);
        CHECK(second->released == InputKey::Artifact2);
        // 两槽都已发过键但仍然就绪：第三帧回退普攻，不再发神器。
        const auto third = sampleAuto(h, controller);
        REQUIRE(third.has_value());
        CHECK(third->pressed == InputKey::Attack);
    }

    SUBCASE("only slot 2 permitted emits artifact2 first")
    {
        const int32_t skillAiTwo = nextTestSkillAiId();
        AutoFightWorld h(true, true, {}, std::vector<int64_t>{skillAiTwo});
        h.addSkillAi(skillAiTwo);

        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto input = sampleAuto(h, controller);
        REQUIRE(input.has_value());
        CHECK(input->pressed == InputKey::Artifact2);
    }

    SUBCASE("broken eligibility re-arms artifact1")
    {
        const int32_t skillAiOne = nextTestSkillAiId();
        AutoFightWorld h(true, true, std::vector<int64_t>{skillAiOne}, {});
        h.addSkillAi(skillAiOne);

        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto first = sampleAuto(h, controller);
        REQUIRE(first.has_value());
        CHECK(first->pressed == InputKey::Artifact1);
        const auto second = sampleAuto(h, controller);
        REQUIRE(second.has_value());
        CHECK(second->pressed == InputKey::Attack);

        // 冷却打断“占用+可施放+允许自动+有敌对”的连续成立，标记随下次采样清零。
        h.slot(1).cdLeft = Fixed::fromInt(3);
        const auto cooling = sampleAuto(h, controller);
        REQUIRE(cooling.has_value());
        CHECK(cooling->pressed == InputKey::Attack);

        h.slot(1).cdLeft = Fixed{};
        const auto rearmed = sampleAuto(h, controller);
        REQUIRE(rearmed.has_value());
        CHECK(rearmed->pressed == InputKey::Artifact1);
    }

    SUBCASE("cooling one slot re-arms and clears the other slot's flag in the same sample")
    {
        const int32_t skillAiOne = nextTestSkillAiId();
        const int32_t skillAiTwo = nextTestSkillAiId();
        AutoFightWorld h(true, true, std::vector<int64_t>{skillAiOne}, std::vector<int64_t>{skillAiTwo});
        h.addSkillAi(skillAiOne);
        h.addSkillAi(skillAiTwo);

        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto first = sampleAuto(h, controller);
        REQUIRE(first.has_value());
        CHECK(first->pressed == InputKey::Artifact1);
        const auto second = sampleAuto(h, controller);
        REQUIRE(second.has_value());
        CHECK(second->pressed == InputKey::Artifact2);

        // 槽 1 冷却：本采样只发普攻，但不得提前返回而漏掉对槽 2 标记的推进。
        h.slot(1).cdLeft = Fixed::fromInt(3);
        const auto cooling = sampleAuto(h, controller);
        REQUIRE(cooling.has_value());
        CHECK(cooling->pressed == InputKey::Attack);

        // 槽 1 恢复、槽 2 冷却：发 Artifact1 的同一采样必须清掉槽 2 的旧标记。
        h.slot(1).cdLeft = Fixed{};
        h.slot(2).cdLeft = Fixed::fromInt(3);
        const auto rearmedOne = sampleAuto(h, controller);
        REQUIRE(rearmedOne.has_value());
        CHECK(rearmedOne->pressed == InputKey::Artifact1);

        // 槽 2 恢复后应重新发 Artifact2，而不是回退普攻。
        h.slot(2).cdLeft = Fixed{};
        const auto rearmedTwo = sampleAuto(h, controller);
        REQUIRE(rearmedTwo.has_value());
        CHECK(rearmedTwo->pressed == InputKey::Artifact2);
    }

    SUBCASE("absent artifact rows clear remaining flags and re-arm after re-adding slots")
    {
        const int32_t skillAiOne = nextTestSkillAiId();
        const int32_t skillAiTwo = nextTestSkillAiId();
        AutoFightWorld h(true, true, std::vector<int64_t>{skillAiOne}, std::vector<int64_t>{skillAiTwo});
        h.addSkillAi(skillAiOne);
        h.addSkillAi(skillAiTwo);

        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto first = sampleAuto(h, controller);
        REQUIRE(first.has_value());
        CHECK(first->pressed == InputKey::Artifact1);
        const auto second = sampleAuto(h, controller);
        REQUIRE(second.has_value());
        CHECK(second->pressed == InputKey::Artifact2);

        // 组件被移除后 artifactRows 为空：本采样必须清掉两槽残留标记。
        h.world.ecs().remove<ArtifactSlotsComponent>(h.player);
        const auto absent = sampleAuto(h, controller);
        REQUIRE(absent.has_value());
        CHECK(absent->pressed == InputKey::Attack);

        // 按构造时的同一装配重建两槽：应重新依次发 Artifact1、Artifact2。
        h.world.ecs().add(h.player, ArtifactSlotsComponent{});
        PlayerSetup setup;
        setup.slot = 0;
        setup.artifactSlots.push_back({h.armamentOne, 1, 3});
        setup.artifactSlots.push_back({h.armamentTwo, 1, 5});
        h.world.ecs().get<ArtifactSlotsComponent>(h.player) = artifact::rules::buildSlots(setup);
        const auto rebuiltOne = sampleAuto(h, controller);
        REQUIRE(rebuiltOne.has_value());
        CHECK(rebuiltOne->pressed == InputKey::Artifact1);
        const auto rebuiltTwo = sampleAuto(h, controller);
        REQUIRE(rebuiltTwo.has_value());
        CHECK(rebuiltTwo->pressed == InputKey::Artifact2);
    }

    SUBCASE("missing artifact component falls back without crash")
    {
        AutoFightWorld h(false, true, {}, {});
        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto first = sampleAuto(h, controller);
        REQUIRE(first.has_value());
        CHECK(first->pressed == InputKey::Attack);
        const auto second = sampleAuto(h, controller);
        REQUIRE(second.has_value());
        CHECK(second->pressed == InputKey::Attack);
    }

    SUBCASE("reset after an emit allows artifact1 again")
    {
        const int32_t skillAiOne = nextTestSkillAiId();
        AutoFightWorld h(true, true, std::vector<int64_t>{skillAiOne}, {});
        h.addSkillAi(skillAiOne);

        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto first = sampleAuto(h, controller);
        REQUIRE(first.has_value());
        CHECK(first->pressed == InputKey::Artifact1);
        controller.reset();
        const auto again = sampleAuto(h, controller);
        REQUIRE(again.has_value());
        CHECK(again->pressed == InputKey::Artifact1);
    }

    SUBCASE("stop clears emitted flags and reset revives autofight")
    {
        const int32_t skillAiOne = nextTestSkillAiId();
        AutoFightWorld h(true, true, std::vector<int64_t>{skillAiOne}, {});
        h.addSkillAi(skillAiOne);

        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto first = sampleAuto(h, controller);
        REQUIRE(first.has_value());
        CHECK(first->pressed == InputKey::Artifact1);
        controller.stop();
        // 停用后空采样也必须回传：缺席槽位会让 sim 保留旧方向，松开摇杆后角色停不下来。
        const auto idle = sampleAuto(h, controller);
        REQUIRE(idle.has_value());
        CHECK(idle->direction == InputDirection::Neutral);
        CHECK(idle->pressed == InputKey::None);
        CHECK(idle->released == InputKey::None);
        controller.reset();
        const auto again = sampleAuto(h, controller);
        REQUIRE(again.has_value());
        CHECK(again->pressed == InputKey::Artifact1);
    }

    SUBCASE("pause releases a held button once and preserves valid input edges")
    {
        AutoFightWorld h;
        gameui::LocalAutoFightController controller;
        controller.reset();
        InputSampler sampler;
        auto& room = h.world.ecs().singleton<mugen::sim::RoomState>();
        InputKey previous = InputKey::None;
        auto check = [&](InputKey held, InputKey pressed, InputKey released) {
            const auto input = controller.sample(h.world, h.player, sampler);
            REQUIRE(input.has_value());
            REQUIRE(isValidPlayerInput(*input, previous));
            CHECK(input->direction == InputDirection::Neutral);
            CHECK(input->held == held);
            CHECK(input->pressed == pressed);
            CHECK(input->released == released);
            previous = input->held;
        };
        constexpr auto none = InputKey::None;
        constexpr auto key = InputKey::Jump;
        sampler.setKey(key, true);
        check(key, key, none);
        room.paused = true;
        check(none, none, key);
        check(none, none, none);
        SUBCASE("release during pause does not produce a second release")
        {
            sampler.setKey(key, false);
            check(none, none, none);
            room.paused = false;
            check(none, none, none);
        }
        SUBCASE("still held on resume produces a fresh press")
        {
            room.paused = false;
            check(key, key, none);
            check(key, none, none);
            sampler.setKey(key, false);
            check(none, none, key);
        }
    }

    SUBCASE("manual takeover waits for thirty full idle samples before resuming")
    {
        AutoFightWorld h(true, true, {}, {});
        gameui::LocalAutoFightController controller;
        controller.reset();

        InputSampler sampler;
        auto sample = [&] {
            const auto input = controller.sample(h.world, h.player, sampler);
            REQUIRE(input.has_value());
            return *input;
        };
        auto idle = [&](int count) {
            for (int i = 0; i < count; ++i)
            {
                const auto input = sample();
                REQUIRE(input.direction == InputDirection::Neutral);
                REQUIRE(input.held == InputKey::None);
                REQUIRE(input.pressed == InputKey::None);
                REQUIRE(input.released == InputKey::None);
            }
        };
        sampler.setDirectionKey(DirectionKey::Right, true, InputSource::Touch);
        for (int i = 0; i < 45; ++i)
        {
            const auto held = sample();
            REQUIRE(held.direction == InputDirection::Right);
            REQUIRE(held.pressed == InputKey::None);
        }
        sampler.setDirectionKey(DirectionKey::Right, false, InputSource::Touch);
        // 方向松开没有按键边沿，第一帧 Neutral 就是首个空闲样本。
        idle(15);
        SUBCASE("joystick release clears movement immediately")
        {
            idle(15);
            CHECK(sample().pressed == InputKey::Attack);
        }
        SUBCASE("a held button and its release reset the delay")
        {
            sampler.setKey(InputKey::Jump, true);
            CHECK(sample().pressed == InputKey::Jump);
            for (int i = 0; i < 35; ++i)
            {
                const auto input = sample();
                REQUIRE(input.held == InputKey::Jump);
                REQUIRE(input.pressed == InputKey::None);
            }
            sampler.setKey(InputKey::Jump, false);
            const auto release = sample();
            CHECK(release.held == InputKey::None);
            CHECK(release.released == InputKey::Jump);
            idle(30);
            CHECK(sample().pressed == InputKey::Attack);
        }
        SUBCASE("pause and story freeze the remaining delay")
        {
            auto& room = h.world.ecs().singleton<mugen::sim::RoomState>();
            room.paused = true;
            idle(40);
            room.paused = false;
            const auto original = room.state;
            room.state = mugen::RoomState::StoryDoing;
            idle(40);
            room.state = original;
            idle(15);
            CHECK(sample().pressed == InputKey::Attack);
        }
        SUBCASE("explicit stop during takeover persists until reset")
        {
            controller.stop();
            idle(45);
            CHECK_FALSE(controller.isActive());
            controller.reset();
            CHECK(sample().pressed == InputKey::Attack);
        }
    }

    SUBCASE("empty artifact rows keep hotbar-then-attack order")
    {
        AutoFightWorld h(true, true, std::vector<int64_t>{nextTestSkillAiId()}, {});
        // 神器组件存在但两槽全空：占位事实为未占用，自动战斗不选神器。
        h.world.ecs().get<ArtifactSlotsComponent>(h.player) = ArtifactSlotsComponent{};

        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto first = sampleAuto(h, controller);
        REQUIRE(first.has_value());
        CHECK(first->pressed == InputKey::Attack);
        const auto second = sampleAuto(h, controller);
        REQUIRE(second.has_value());
        CHECK(second->pressed == InputKey::Attack);
    }
}
