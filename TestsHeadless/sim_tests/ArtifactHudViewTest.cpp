#include "doctest.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/tables/ArtifactTables.h"
#include "mugen/conf/tables/InputTables.h"
#include "mugen/sim/World.h"
#include "mugen/sim/WorldSetup.h"
#include "mugen/sim/artifact/ArtifactRules.h"
#include "mugen/sim/view/HudView.h"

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
Entity spawnPlayer(World& world, uint32_t slot = 0, bool withArtifactSlots = true)
{
    const Entity entity = world.ecs().create();
    IdentityComponent identity;
    identity.kind     = SpawnKind::Role;
    identity.roleType = EntityRoleType::kHero;
    identity.camp     = EntityCamp::Our;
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
    world.ecs().add(entity, SkillBookComponent{});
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

// 占用两槽的合成世界：每槽一个星级行，作者 skill_ai_auto 由构造参数注入。
struct ArtifactWorld
{
    World world;
    Entity player{};
    ArtifactGuard artifacts;
    SkillAiGuard skillAis;
    int32_t skillOne = 0;
    int32_t skillTwo = 0;
    int32_t armamentOne = 0;
    int32_t armamentTwo = 0;

    ArtifactWorld(std::vector<int64_t> skillAiAutoOne = {}, std::vector<int64_t> skillAiAutoTwo = {})
    {
        initBareWorld(world);
        player = spawnPlayer(world);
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

        PlayerSetup setup;
        setup.slot = 0;
        setup.artifactSlots.push_back({armamentOne, 1, 3});
        setup.artifactSlots.push_back({armamentTwo, 1, 5});
        world.ecs().get<ArtifactSlotsComponent>(player) = artifact::rules::buildSlots(setup);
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
}  // namespace

// 神器槽 HUD 事实投影：只读取，不重算门与门槛。
TEST_CASE("ArtifactHudView")
{
    SUBCASE("missing component returns empty")
    {
        World world;
        initBareWorld(world);
        const Entity player = spawnPlayer(world, 0, false);
        CHECK(view::artifactRows(world, player).empty());
    }

    SUBCASE("two empty slots project two idle rows")
    {
        World world;
        initBareWorld(world);
        const Entity player = spawnPlayer(world);
        const auto rows = view::artifactRows(world, player);
        REQUIRE(rows.size() == 2);
        for (const auto& row : rows)
        {
            CHECK_FALSE(row.occupied);
            CHECK_FALSE(row.castReady);
            CHECK_FALSE(row.skillAiAutoPermitted);
            CHECK_FALSE(row.displayActive);
            CHECK(row.displayRemain == Fixed{});
            CHECK(row.cdLeft == Fixed{});
            CHECK(row.delayLeft == Fixed{});
            CHECK_FALSE(row.disabled);
        }
        CHECK(rows[0].index == 1);
        CHECK(rows[1].index == 2);
    }

    SUBCASE("occupied slot with empty skill_ai_auto stays unpermitted")
    {
        ArtifactWorld h;
        const auto rows = view::artifactRows(h.world, h.player);
        REQUIRE(rows.size() == 2);
        CHECK(rows[0].occupied);
        CHECK(rows[0].armamentId == h.armamentOne);
        CHECK(rows[0].occupation == 1);
        CHECK(rows[0].star == 3);
        CHECK(rows[0].skillId == h.skillOne);
        CHECK_FALSE(rows[0].skillAiAutoPermitted);
        CHECK(rows[0].castReady == artifact::rules::canCast(h.world, h.player, h.slot(1)));
        CHECK(rows[0].castReady);
        CHECK(rows[1].occupied);
        CHECK(rows[1].armamentId == h.armamentTwo);
        CHECK(rows[1].occupation == 1);
        CHECK(rows[1].star == 5);
        CHECK(rows[1].skillId == h.skillTwo);
        CHECK_FALSE(rows[1].skillAiAutoPermitted);
        CHECK(rows[1].castReady);
    }

    SUBCASE("authored skill_ai_auto with a SkillAiDef row permits auto")
    {
        const int32_t skillAiId = nextTestSkillAiId();
        ArtifactWorld h(std::vector<int64_t>{skillAiId}, {});
        h.addSkillAi(skillAiId);
        const auto rows = view::artifactRows(h.world, h.player);
        REQUIRE(rows.size() == 2);
        CHECK(rows[0].skillAiAutoPermitted);
        CHECK_FALSE(rows[1].skillAiAutoPermitted);
    }

    SUBCASE("dangling or nonpositive skill_ai_auto id is not permitted")
    {
        const int32_t danglingId = nextTestSkillAiId();
        ArtifactWorld h(std::vector<int64_t>{danglingId}, std::vector<int64_t>{0});
        const auto rows = view::artifactRows(h.world, h.player);
        REQUIRE(rows.size() == 2);
        CHECK_FALSE(rows[0].skillAiAutoPermitted);
        CHECK_FALSE(rows[1].skillAiAutoPermitted);
    }

    SUBCASE("disabled slot is never cast ready")
    {
        ArtifactWorld h;
        h.slot(1).disabled = true;
        const auto rows = view::artifactRows(h.world, h.player);
        REQUIRE(rows.size() == 2);
        CHECK(rows[0].occupied);
        CHECK(rows[0].disabled);
        CHECK_FALSE(rows[0].castReady);
        CHECK(rows[1].castReady);
    }

    SUBCASE("cooldown left drives display remain")
    {
        ArtifactWorld h;
        h.slot(1).cdLeft = Fixed::fromInt(3);
        const auto rows = view::artifactRows(h.world, h.player);
        REQUIRE(rows.size() == 2);
        CHECK(rows[0].cdLeft == Fixed::fromInt(3));
        CHECK(rows[0].delayLeft == Fixed{});
        CHECK_FALSE(rows[0].castReady);
        CHECK(rows[0].displayRemain == Fixed::fromInt(3));
        CHECK(rows[0].displayActive);
    }

    SUBCASE("delay left wins over cooldown for display remain")
    {
        ArtifactWorld h;
        h.slot(2).cdLeft    = Fixed::fromInt(4);
        h.slot(2).delayLeft = Fixed::fromInt(2);
        const auto rows = view::artifactRows(h.world, h.player);
        REQUIRE(rows.size() == 2);
        CHECK(rows[1].cdLeft == Fixed::fromInt(4));
        CHECK(rows[1].delayLeft == Fixed::fromInt(2));
        CHECK_FALSE(rows[1].castReady);
        CHECK(rows[1].displayRemain == Fixed::fromInt(2));
        CHECK(rows[1].displayActive);
    }
}
