#include "doctest.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/conf/tables/ArtifactTables.h"
#include "mugen/conf/tables/InputTables.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/sim/World.h"
#include "mugen/sim/WorldSetup.h"
#include "mugen/sim/artifact/ArtifactRules.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/view/HudView.h"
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

int32_t nextTestRoleDefId()
{
    static int32_t n = 99030001;
    return n++;
}

// 未加载配置时补一行 input_rule，使 world.init 不依赖 config.bin；已加载时保持原行不动。
void ensureInputRuleRow()
{
    auto& rows = const_cast<std::vector<conf::InputRuleConfig>&>(conf::Config::instance().table<conf::InputRuleConfig>());
    const auto found = std::find_if(rows.begin(), rows.end(),
                                    [](const conf::InputRuleConfig& row) { return row.id == conf::kInputRuleId; });
    if (found == rows.end())
    {
        conf::InputRuleConfig row;
        row.id                 = conf::kInputRuleId;
        row.attackRepeatFrames = 6;
        row.commandStepFrames  = 9;
        rows.push_back(std::move(row));
    }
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

// RoleDef 表按 id 有序；可视实体收集对每个角色按 configId 必查角色配置。
struct RoleDefGuard : RowGuard<conf::battle::RoleDef, int32_t (*)(const conf::battle::RoleDef&)>
{
    RoleDefGuard()
        : RowGuard([](const conf::battle::RoleDef& row) -> int32_t { return row.id; })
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
// 与纯 HUD 用例不同：这里设置 hostileMask 并指向已注册的测试角色行，
// 因为自动战斗会以该实体为观察者做敌对投影。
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
    // 夹具书必须满足生产不变量：hotbar 长度不小于已加载的 hotbar_slot 表。
    // 整套顺序里该表为 12 行，空书会让 hotbarRows 越界；隔离运行时表为空，长度 0 与原行为一致。
    SkillBookComponent book;
    book.hotbar.assign(Config::instance().table<HotbarSlotConfig>().size(), kNoSkill);
    world.ecs().add(entity, book);
    world.ecs().add(entity, SkillCastComponent{});
    world.ecs().add(entity, ActionTimelineComponent{});
    RoleStateComponent roleState;
    world.ecs().add(entity, roleState);
    world.ecs().add(entity, TransformComponent{});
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
    world.ecs().add(entity, TransformComponent{});
    return entity;
}

// 空世界：无房间无副本；仅校验形状，不做配置查找。
void initBareWorld(World& world)
{
    ensureInputRuleRow();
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
    RoleDefGuard roleDefs;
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
        // 可视收集按 configId 读取角色配置，玩家与靶子各注册一行测试 RoleDef。
        const int32_t playerRoleId  = nextTestRoleDefId();
        const int32_t hostileRoleId = nextTestRoleDefId();
        conf::battle::RoleDef playerDef;
        playerDef.id = playerRoleId;
        roleDefs.add(std::move(playerDef));
        conf::battle::RoleDef hostileDef;
        hostileDef.id = hostileRoleId;
        roleDefs.add(std::move(hostileDef));

        player = spawnPlayer(world, playerRoleId, withArtifactSlots);
        if (withHostile)
            hostile = spawnHostile(world, hostileRoleId);

        armamentOne = nextTestArmamentId();
        armamentTwo = nextTestArmamentId();
        skillOne = nextTestSkillId();
        skillTwo = nextTestSkillId();
        conf::ArtifactConfig one = makeStarRow(armamentOne, 1, 3, skillOne);
        one.skill.skillAiAuto     = std::move(skillAiAutoOne);
        conf::ArtifactConfig two = makeStarRow(armamentTwo, 2, 5, skillTwo);
        two.skill.skillAiAuto     = std::move(skillAiAutoTwo);
        artifacts.add(std::move(one));
        artifacts.add(std::move(two));

        if (withArtifactSlots)
        {
            PlayerSetup setup;
            setup.slot = 0;
            setup.artifactSlots.push_back({armamentOne, 1, 3});
            setup.artifactSlots.push_back({armamentTwo, 2, 5});
            world.ecs().get<ArtifactSlotsComponent>(player) = artifact::rules::buildSlots(setup);
        }
    }

    ArtifactSlotState& slot(int32_t index)
    {
        return world.ecs().get<ArtifactSlotsComponent>(player).slots[static_cast<size_t>(index - 1)];
    }

    // 注册一行 SkillAiDef；视图只验证行存在，不读取字段内容。
    void addSkillAi(int32_t id)
    {
        conf::battle::SkillAiDef def;
        def.id = id;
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

// 本地自动战斗的神器偏好：仅在占用、可施放、作者允许自动且存在敌对目标时，
// 每槽连续就绪期间发一次 Artifact1/2，其余回退装配栏-普攻顺序。
TEST_CASE("LocalAutoFight")
{
    SUBCASE("no hostile target keeps hotbar-then-attack order")
    {
        const int32_t skillAiOne = nextTestSkillAiId();
        const int32_t skillAiTwo = nextTestSkillAiId();
        AutoFightWorld h(true, false, std::vector<int64_t>{skillAiOne}, std::vector<int64_t>{skillAiTwo});
        h.addSkillAi(skillAiOne);
        h.addSkillAi(skillAiTwo);

        gameui::LocalAutoFightController controller;
        controller.reset();
        const auto first = sampleAuto(h, controller);
        REQUIRE(first.has_value());
        CHECK(first->pressed == InputKey::Attack);
        CHECK(first->released == InputKey::Attack);
        const auto second = sampleAuto(h, controller);
        REQUIRE(second.has_value());
        CHECK(second->pressed == InputKey::Attack);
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
        setup.artifactSlots.push_back({h.armamentTwo, 2, 5});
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

    SUBCASE("released joystick forwards explicit neutral after takeover")
    {
        AutoFightWorld h(true, true, {}, {});
        gameui::LocalAutoFightController controller;
        controller.reset();

        // 摇杆按住右：物理输入接管，自动战斗立即停用并回传采样。
        InputSampler sampler;
        sampler.setDirectionKey(DirectionKey::Right, true, InputSource::Touch);
        const auto held = controller.sample(h.world, h.player, sampler);
        REQUIRE(held.has_value());
        CHECK(held->direction == InputDirection::Right);
        CHECK_FALSE(controller.isActive());

        // 松开摇杆：空采样必须显式回传 Neutral，sim 才能转回站立。
        sampler.setDirectionKey(DirectionKey::Right, false, InputSource::Touch);
        const auto released = controller.sample(h.world, h.player, sampler);
        REQUIRE(released.has_value());
        CHECK(released->direction == InputDirection::Neutral);
        CHECK(released->held == InputKey::None);
        CHECK(released->pressed == InputKey::None);
        CHECK(released->released == InputKey::None);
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
