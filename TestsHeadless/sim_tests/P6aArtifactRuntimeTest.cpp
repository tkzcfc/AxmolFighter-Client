#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/AdmittedTransfer.h"
#include "../support/SkillClientConfig.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/present/ResourcePlanQuery.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "ui/battle/LocalAutoFightController.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/BuffDef.h"
#include "mugen/conf/battle/SkillDef.h"
#include "mugen/conf/tables/ArtifactTables.h"
#include "mugen/conf/tables/ArmamentTables.h"
#include "mugen/conf/tables/InputTables.h"
#include "mugen/core/serialize/BinaryArchive.h"
#include "mugen/sim/World.h"
#include "mugen/sim/WorldSetup.h"
#include "mugen/sim/artifact/ArtifactRules.h"
#include "mugen/sim/buff/AbilityRules.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/input/FrameInput.h"
#include "mugen/sim/net/NetCodec.h"

#include <algorithm>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf;
using namespace mugen::conf::battle;

namespace
{
// 测试用行 id，全部避开源表区间。
int32_t nextTestBuffId()
{
    static int32_t n = 99032000;
    return n++;
}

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

// 未加载配置时补一行 input_rule，使 world.tick 不依赖 config.bin；已加载时保持原行不动。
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

// 武装表按（id、职业）联合键排序，服务 find<ArmamentConfig> 的二分查找。
struct ArmamentGuard : RowGuard<conf::ArmamentConfig,
                                std::pair<int32_t, int32_t> (*)(const conf::ArmamentConfig&)>
{
    ArmamentGuard()
        : RowGuard([](const conf::ArmamentConfig& row) -> std::pair<int32_t, int32_t> {
              return {row.id, row.occupation};
          })
    {
    }
    int32_t add(int32_t id, int32_t occupation)
    {
        conf::ArmamentConfig row;
        row.id         = id;
        row.occupation = occupation;
        return RowGuard::add(std::move(row));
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

struct BuffGuard : RowGuard<conf::battle::BuffDef, int32_t (*)(const conf::battle::BuffDef&)>
{
    BuffGuard()
        : RowGuard([](const conf::battle::BuffDef& row) -> int32_t { return row.id; })
    {
    }
};

// 立即生效、脉冲执行、等待指定触发点的空 Buff。
BuffDef makeBuff(int32_t id)
{
    BuffDef def;
    def.id                     = id;
    def.status                 = LowerStatus::Lowered;
    def.admission.ruleId       = id;
    def.admission.maxStacks    = 99;
    def.admission.probability  = Fixed::fromInt(100);
    def.lifecycle.executeType  = 3;
    def.activation.latchOn     = static_cast<int32_t>(BuffHook::Enter);
    def.activation.releaseOn   = static_cast<int32_t>(BuffHook::Exit);
    return def;
}

ValueExpr constVal(Fixed a)
{
    ValueExpr expr;
    expr.kind = ValueKind::Const;
    expr.a    = a;
    return expr;
}

BuffOp angerOp(Fixed delta)
{
    BuffOp op;
    op.kind  = BuffOpKind::Resource;
    op.res   = ResourceId::Anger;
    op.value = constVal(delta);
    return op;
}

// 以神器触发点为 began 的怒气探针；可选激活条件谓词。
int32_t addAngerProbe(BuffGuard& guard, TriggerPoint point, Predicate pred = {})
{
    BuffDef def  = makeBuff(nextTestBuffId());
    def.activation.beginOn = point;
    BuffOp op = angerOp("1"_fx);
    op.when   = pred;
    def.onBegin.push_back(op);
    return guard.add(std::move(def));
}

// 合成星级行；skillCd/delay/buffIds 为空表示作者未写该字段。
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

// 可控英雄实体：挂上调度遍历所需的全部组件，神器槽由调用方填。
Entity spawnPlayer(World& world, uint32_t slot = 0)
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

// 同帧点按（按下又松开，帧末不按住）指定键。
FrameInput tapFrame(World& world, uint32_t slot, InputKeyMask keys)
{
    FrameInput input;
    input.frame = world.frame() + 1;
    PlayerInput player;
    player.slot     = slot;
    player.pressed  = keys;
    player.released = keys;
    input.players.push_back(player);
    return input;
}

Fixed angerOf(const World& world, Entity entity)
{
    return world.ecs().get<AngerComponent>(entity).value;
}

BuffInstance* findBuff(World& world, Entity entity, int32_t id)
{
    auto& instances = world.ecs().get<BuffListComponent>(entity).instances;
    const auto found = std::find_if(instances.begin(), instances.end(),
                                    [id](const BuffInstance& inst) { return inst.id == id && !inst.removing; });
    return found == instances.end() ? nullptr : &*found;
}

// 占用两槽的合成世界：槽 1/2 各带一个星级技能。
struct ArtifactWorld
{
    World world;
    Entity player{};
    ArmamentGuard armaments;
    ArtifactGuard artifacts;
    BuffGuard buffs;
    int32_t skillOne = 0;
    int32_t skillTwo = 0;
    int32_t armamentOne = 0;
    int32_t armamentTwo = 0;

    ArtifactWorld(std::vector<int64_t> skillCdOne = {}, std::vector<int64_t> delayOne = {},
                  std::vector<int64_t> skillCdTwo = {}, std::vector<int64_t> delayTwo = {})
    {
        initBareWorld(world);
        player = spawnPlayer(world);
        armamentOne = nextTestArmamentId();
        armamentTwo = nextTestArmamentId();
        armaments.add(armamentOne, 1);
        armaments.add(armamentTwo, 1);
        skillOne = nextTestSkillId();
        skillTwo = nextTestSkillId();
        conf::ArtifactConfig one = makeStarRow(armamentOne, 1, 3, skillOne);
        one.skill.skillCd         = std::move(skillCdOne);
        one.skill.delay           = std::move(delayOne);
        conf::ArtifactConfig two = makeStarRow(armamentTwo, 1, 5, skillTwo);
        two.skill.skillCd       = std::move(skillCdTwo);
        two.skill.delay         = std::move(delayTwo);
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
};

// 恢复测试保留真实 setup 边界；合成实体的控制槽和身份归属保持一致。
void configureArtifactRestoreWorld(ArtifactWorld& h, size_t occupiedSlots = 2)
{
    auto& creationRows = const_cast<std::vector<conf::CreateRoleConfig>&>(
        conf::Config::instance().table<conf::CreateRoleConfig>());
    creationRows.front().roleId = 777;
    WorldSetup setup;
    setup.seed = 31;
    setup.aiEnabled = false;
    PlayerSetup player;
    player.roleId = 777;
    player.professionId = conf::ProfessionId{11};
    player.artifactSlots = {{h.armamentOne, 1, 3}, {h.armamentTwo, 1, 5}};
    player.artifactSlots.resize(occupiedSlots);
    setup.players.push_back(player);
    REQUIRE(h.world.init(setup));
    h.player = spawnPlayer(h.world);
    h.world.ecs().get<IdentityComponent>(h.player).playerSlot = player.slot;
    h.world.ecs().get<ArtifactSlotsComponent>(h.player) = artifact::rules::buildSlots(player);
}
}  // namespace

TEST_CASE("P6aArtifact absent slots keep zero identities and artifact keys do nothing")
{
    World world;
    initBareWorld(world);
    const Entity player = spawnPlayer(world);

    // 新键位属于合法键集，不改变帧输入校验。
    PlayerInput legal;
    legal.slot  = 0;
    legal.held  = InputKey::Artifact1 | InputKey::Artifact2;
    CHECK(isValidPlayerInput(legal));
    CHECK(hasAny(InputKey::Any, InputKey::Artifact1));
    CHECK(hasAny(InputKey::Any, InputKey::Artifact2));

    BuffGuard buffs;
    const int32_t before = addAngerProbe(buffs, TriggerPoint::BeforeArtifactSkill);
    const int32_t after  = addAngerProbe(buffs, TriggerPoint::AfterArtifactSkill);
    BuffContext spawnBuff;
    spawnBuff.applicator = player;
    spawnBuff.target     = player;
    buff::rules::admit(world, player, before, spawnBuff);
    buff::rules::admit(world, player, after, spawnBuff);

    const auto& slots = world.ecs().get<ArtifactSlotsComponent>(player);
    CHECK(slots.slots[0].armamentId == 0);
    CHECK(slots.slots[0].skillId == 0);
    CHECK(slots.slots[1].armamentId == 0);
    CHECK(artifact::rules::canCast(world, player, slots.slots[0]) == false);

    world.tick(tapFrame(world, 0, InputKey::Artifact1));
    world.tick(tapFrame(world, 0, InputKey::Artifact2));
    CHECK(angerOf(world, player) == Fixed{});
    CHECK(world.ecs().get<ArtifactSlotsComponent>(player).slots[0].uses == 0);
    CHECK(world.ecs().get<ArtifactSlotsComponent>(player).slots[1].uses == 0);
}

TEST_CASE("P6aArtifact one and two authored slots build identities and admit authored buffs")
{
    ArmamentGuard armaments;
    ArtifactGuard artifacts;
    BuffGuard buffs;
    const int32_t armamentOne = nextTestArmamentId();
    const int32_t armamentTwo = nextTestArmamentId();
    const int32_t skillOne    = nextTestSkillId();
    const int32_t skillTwo    = nextTestSkillId();
    armaments.add(armamentOne, 1);
    armaments.add(armamentTwo, 1);

    conf::ArtifactConfig one = makeStarRow(armamentOne, 1, 3, skillOne);
    const int32_t authoredBuff = nextTestBuffId();
    one.skill.buffIds        = {authoredBuff};
    conf::ArtifactConfig two = makeStarRow(armamentTwo, 1, 5, skillTwo);
    artifacts.add(std::move(one));
    artifacts.add(std::move(two));

    // 此合成行只配置出生 Buff。
    buffs.add(makeBuff(authoredBuff));

    World world;
    initBareWorld(world);
    const Entity player = spawnPlayer(world);

    PlayerSetup setup;
    setup.slot = 0;
    setup.artifactSlots.push_back({armamentOne, 1, 3});
    setup.artifactSlots.push_back({armamentTwo, 1, 5});
    const auto slots = artifact::rules::buildSlots(setup);
    CHECK(slots.slots[0].armamentId == armamentOne);
    CHECK(slots.slots[0].occupation == 1);
    CHECK(slots.slots[0].star == 3);
    CHECK(slots.slots[0].skillId == skillOne);
    CHECK(slots.slots[1].armamentId == armamentTwo);
    CHECK(slots.slots[1].skillId == skillTwo);

    world.ecs().get<ArtifactSlotsComponent>(player) = slots;
    artifact::rules::admitSpawnBuffs(world, player, setup);
    REQUIRE(findBuff(world, player, authoredBuff) != nullptr);

    // 空槽跳过：只有槽 1 带作者 buff 时，第二个占用槽不产生额外准入。
    PlayerSetup single;
    single.slot = 0;
    single.artifactSlots.push_back({armamentOne, 1, 3});
    CHECK(artifact::rules::buildSlots(single).slots[1].armamentId == 0);
}

TEST_CASE("P6aArtifact validateWorldSetup rejects invalid, pvp and town artifact slots")
{
    test::ScopedSkillClientConfig configGuard;
    auto& creationRows = const_cast<std::vector<conf::CreateRoleConfig>&>(
        conf::Config::instance().table<conf::CreateRoleConfig>());
    creationRows.front().roleId = 777;
    auto& professions = const_cast<std::vector<conf::ProfessionConfig>&>(
        conf::Config::instance().table<conf::ProfessionConfig>());
    auto descendant = professions.back();
    descendant.id = conf::ProfessionId{902};
    descendant.parentProfessionId = conf::ProfessionId{11};
    professions.push_back(descendant);
    ArmamentGuard armaments;
    ArtifactGuard artifacts;
    BuffGuard buffs;
    const int32_t armament = nextTestArmamentId();
    armaments.add(armament, 1);
    const int32_t skillId = nextTestSkillId();
    const int32_t authoredBuff = nextTestBuffId();
    conf::ArtifactConfig row = makeStarRow(armament, 1, 3, skillId);
    row.skill.buffIds       = {authoredBuff};
    artifacts.add(std::move(row));
    buffs.add(makeBuff(authoredBuff));

    auto localPveSetup = [&]() {
        WorldSetup setup;
        setup.mode = WorldMode::Battle;
        PlayerSetup player;
        player.slot = 0;
        player.roleId = 777;
        player.professionId = conf::ProfessionId{902};
        player.artifactSlots.push_back({armament, 1, 3});
        setup.players.push_back(player);
        return setup;
    };

    std::string error;
    CHECK(validateWorldSetup(localPveSetup(), error));

    WorldSetup pvp = localPveSetup();
    pvp.pvp        = true;
    CHECK_FALSE(validateWorldSetup(pvp, error));

    WorldSetup town = localPveSetup();
    town.mode       = WorldMode::Town;
    CHECK_FALSE(validateWorldSetup(town, error));

    WorldSetup occupation = localPveSetup();
    occupation.players[0].artifactSlots[0].occupation = 0;
    CHECK_FALSE(validateWorldSetup(occupation, error));
    occupation.players[0].artifactSlots[0].occupation = 5;
    CHECK_FALSE(validateWorldSetup(occupation, error));

    WorldSetup star = localPveSetup();
    star.players[0].artifactSlots[0].star = 0;
    CHECK_FALSE(validateWorldSetup(star, error));
    star.players[0].artifactSlots[0].star = 26;
    CHECK_FALSE(validateWorldSetup(star, error));

    WorldSetup emptyShape = localPveSetup();
    emptyShape.players[0].artifactSlots[0].armamentId = 0;
    emptyShape.players[0].artifactSlots[0].star       = 3;
    CHECK_FALSE(validateWorldSetup(emptyShape, error));

    WorldSetup missingRow = localPveSetup();
    missingRow.players[0].artifactSlots[0].star = 4;
    CHECK_FALSE(validateWorldSetup(missingRow, error));

    WorldSetup missingArmament = localPveSetup();
    missingArmament.players[0].artifactSlots[0].armamentId = armament + 1;
    CHECK_FALSE(validateWorldSetup(missingArmament, error));

    WorldSetup overflow = localPveSetup();
    overflow.players[0].artifactSlots.push_back({armament, 1, 3});
    CHECK(validateWorldSetup(overflow, error));
    overflow.players[0].artifactSlots.push_back({armament, 1, 3});
    CHECK_FALSE(validateWorldSetup(overflow, error));

    // 同职业的两个不同武装与相同武装均可准入。
    WorldSetup duplicate = localPveSetup();
    const int32_t sameOccupation = nextTestArmamentId();
    armaments.add(sameOccupation, 1);
    conf::ArtifactConfig second = makeStarRow(sameOccupation, 1, 5, nextTestSkillId());
    artifacts.add(std::move(second));
    duplicate.players[0].artifactSlots.push_back({sameOccupation, 1, 5});
    CHECK(validateWorldSetup(duplicate, error));
    WorldSetup decoded;
    REQUIRE(mugen::sim::net::decodeWorldSetup(mugen::sim::net::encodeWorldSetup(duplicate), decoded));
    REQUIRE(decoded.players.size() == 1);
    REQUIRE(decoded.players[0].artifactSlots.size() == 2);
    CHECK(decoded.players[0].artifactSlots[1].occupation == 1);

    const int32_t crossClassArmament = nextTestArmamentId();
    armaments.add(crossClassArmament, 2);
    artifacts.add(makeStarRow(crossClassArmament, 2, 1, nextTestSkillId()));
    for (size_t index = 0; index < 2; ++index)
    {
        auto crossClass = duplicate;
        crossClass.players[0].artifactSlots[index] = {crossClassArmament, 2, 1};
        CHECK_FALSE(validateWorldSetup(crossClass, error));
        CHECK(error.find("current profession base class") != std::string::npos);
        CHECK_FALSE(mugen::sim::net::decodeWorldSetup(mugen::sim::net::encodeWorldSetup(crossClass), decoded));
        CHECK(decoded.players[0].artifactSlots[index].occupation == 1);
    }
    auto wrongLineage = duplicate;
    professions.back().baseClassId = CharacterClass::kUnknown;
    CHECK_FALSE(validateWorldSetup(wrongLineage, error));
    professions.back().baseClassId = CharacterClass::kSwordman;

    // 同一非数字谱系职业映射到游侠时，两个游侠槽合法，剑士槽不合法。
    auto ranger = duplicate;
    creationRows.front().id = static_cast<int32_t>(CharacterClass::kRanger);
    professions.back().baseClassId = CharacterClass::kRanger;
    ranger.players[0].artifactSlots = {{crossClassArmament, 2, 1}, {crossClassArmament, 2, 1}};
    CHECK(validateWorldSetup(ranger, error));
    CHECK_FALSE(validateWorldSetup(duplicate, error));
    creationRows.front().id = static_cast<int32_t>(CharacterClass::kSwordman);
    professions.back().baseClassId = CharacterClass::kSwordman;

    // 元数据缺失与悬空 buff 引用拒绝。
    const int32_t noMetadataArmament = nextTestArmamentId();
    armaments.add(noMetadataArmament, 1);
    conf::ArtifactConfig noMetadata = makeStarRow(noMetadataArmament, 1, 1, nextTestSkillId());
    noMetadata.skill.metadataFound   = false;
    artifacts.add(std::move(noMetadata));
    WorldSetup dangling = localPveSetup();
    dangling.players[0].artifactSlots[0] = {noMetadataArmament, 1, 1};
    CHECK_FALSE(validateWorldSetup(dangling, error));

    // 星级行未带正数技能元数据标识时拒绝。
    const int32_t noSkillArmament = nextTestArmamentId();
    armaments.add(noSkillArmament, 1);
    conf::ArtifactConfig noSkill = makeStarRow(noSkillArmament, 1, 2, 0);
    noSkill.skillIdPresent       = false;
    artifacts.add(std::move(noSkill));
    WorldSetup noSkillSetup = localPveSetup();
    noSkillSetup.players[0].artifactSlots[0] = {noSkillArmament, 1, 2};
    CHECK_FALSE(validateWorldSetup(noSkillSetup, error));

    const int32_t danglingBuffArmament = nextTestArmamentId();
    armaments.add(danglingBuffArmament, 1);
    conf::ArtifactConfig danglingBuff = makeStarRow(danglingBuffArmament, 1, 1, nextTestSkillId());
    danglingBuff.skill.buffIds        = {999999999};
    artifacts.add(std::move(danglingBuff));
    WorldSetup danglingBuffSetup = localPveSetup();
    danglingBuffSetup.players[0].artifactSlots[0] = {danglingBuffArmament, 1, 1};
    CHECK_FALSE(validateWorldSetup(danglingBuffSetup, error));
}

TEST_CASE("P6aArtifact cast fires Before then After carrying artifactId and index")
{
    ArtifactWorld h;
    BuffGuard probes;
    Predicate byId;
    byId.kind    = PredKind::Artifact;
    byId.subKind = static_cast<int32_t>(ArtifactCheck::Id);
    byId.ids     = {h.skillTwo};
    byId.effect  = OpEffect::Active;
    Predicate byIndex;
    byIndex.kind    = PredKind::Artifact;
    byIndex.subKind = static_cast<int32_t>(ArtifactCheck::Index);
    byIndex.ids     = {2};
    byIndex.effect  = OpEffect::Active;
    const int32_t before = addAngerProbe(probes, TriggerPoint::BeforeArtifactSkill, byId);
    const int32_t after  = addAngerProbe(probes, TriggerPoint::AfterArtifactSkill, byIndex);

    BuffContext spawnBuff;
    spawnBuff.applicator = h.player;
    spawnBuff.target     = h.player;
    buff::rules::admit(h.world, h.player, before, spawnBuff);
    buff::rules::admit(h.world, h.player, after, spawnBuff);

    // 槽 2 施放：Id 谓词按元数据标识匹配，Index 谓词按槽位匹配，两个探针都应命中。
    artifact::rules::cast(h.world, h.player, h.slot(2), 2);
    CHECK(angerOf(h.world, h.player) == "2"_fx);
    const auto* inst = findBuff(h.world, h.player, before);
    REQUIRE(inst != nullptr);
    CHECK(inst->artifactId == h.skillTwo);
    CHECK(inst->artifactIndex == 2);
    CHECK(inst->skillId == -1);

    // 槽 1 施放：标识与槽位都不匹配槽 2 的探针，怒气不再增加。
    artifact::rules::cast(h.world, h.player, h.slot(1), 1);
    CHECK(angerOf(h.world, h.player) == "2"_fx);
}

TEST_CASE("P6aArtifact empty authored skillCd stays zero while explicit cooldown counts down")
{
    // 槽 1 作者未写 skill_cd；槽 2 写了 7 秒。
    ArtifactWorld h(std::vector<int64_t>{}, std::vector<int64_t>{}, std::vector<int64_t>{7});
    CHECK(artifact::rules::canCast(h.world, h.player, h.slot(1)));
    artifact::rules::cast(h.world, h.player, h.slot(1), 1);
    // 空作者 skillCd 绝不暗填表级默认 20：施放后冷却仍是 0，可再次施放。
    CHECK(h.slot(1).cdLeft == Fixed{});
    CHECK(artifact::rules::canCast(h.world, h.player, h.slot(1)));
    artifact::rules::cast(h.world, h.player, h.slot(1), 1);
    CHECK(h.slot(1).uses == 2);

    artifact::rules::cast(h.world, h.player, h.slot(2), 2);
    CHECK(h.slot(2).cdLeft == Fixed::fromInt(7));
    CHECK_FALSE(artifact::rules::canCast(h.world, h.player, h.slot(2)));
    // 无按键空帧推进，避免冷却一归零就被点按重置；7 秒在 210~215 帧内归零。
    int frames = 0;
    while (!artifact::rules::canCast(h.world, h.player, h.slot(2)) && frames < 220)
    {
        FrameInput empty;
        empty.frame = h.world.frame() + 1;
        h.world.tick(empty);
        ++frames;
    }
    CHECK(h.slot(2).cdLeft == Fixed{});
    CHECK(artifact::rules::canCast(h.world, h.player, h.slot(2)));
    // 归零后一次点按重新施放并重置冷却。
    h.world.tick(tapFrame(h.world, 0, InputKey::Artifact2));
    CHECK(h.slot(2).uses == 2);
    CHECK(h.slot(2).cdLeft > Fixed{});
    CHECK_FALSE(artifact::rules::canCast(h.world, h.player, h.slot(2)));
}

namespace
{
void artifactStep(World& world)
{
    REQUIRE(world.tick(FrameInput{world.frame() + 1, {}, {}, {}}));
}

// 真实装配、出生和房间流程；关闭怪物 AI，避免受击干扰计时。
Entity equipArtifacts(World& world, int32_t secondArmament = 141002)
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
    auto player = loadout::defaultSetup(101);
    player.slot = 0;
    player.level = 1;
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    REQUIRE(player.artifactSlots.empty());
    player.artifactSlots = {{141007, 1, 1}, {secondArmament, 1, 1}};
    setup.players.push_back(player);
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    const auto& room = world.ecs().singleton<mugen::sim::RoomState>();
    for (int i = 0; i < 600 && room.state != mugen::RoomState::Process; ++i)
        artifactStep(world);
    REQUIRE(room.state == mugen::RoomState::Process);
    return world.ecs().singleton<PlayerSlots>().entities.at(0);
}

// 累计出生数能观察同帧退场的根特效，也能识别后续空帧重复生成。
uint32_t effectBirths(const World& world, int32_t id)
{
    const auto& counts = world.ecs().singleton<SpawnRegistry>().ordinalCounts;
    const auto found = counts.find(id);
    return found == counts.end() ? 0u : found->second;
}

void checkArtifactEffects(const World& world, uint32_t delayed, uint32_t immediate)
{
    CAPTURE(world.frame());
    CHECK(effectBirths(world, 2000300) == delayed);   // 148060
    CHECK(effectBirths(world, 2006000) == delayed);   // 200060
    CHECK(effectBirths(world, 2000800) == immediate); // 148010
}
}  // namespace

TEST_CASE("P6aArtifact 30060 fires both roots once on unpaused tick six alongside an ordinary attack")
{
    World world;
    const Entity player = equipArtifacts(world);
    const auto* row = artifact::rules::findStarRow(141007, 1, 1);
    REQUIRE(row != nullptr);
    REQUIRE(row->skillId == 30060);
    REQUIRE(row->skill.delay == std::vector<int64_t>{180});
    REQUIRE((row->skill.specialAbilityIds == std::vector<int64_t>{148060, 200060}));
    REQUIRE(row->skill.skillCd.empty());
    const auto resources = present::collectBattleEffectIds(world.setup());
    for (const int32_t id : {2000300, 2006000, 2000800})
        CHECK(std::binary_search(resources.begin(), resources.end(), id));
    BuffGuard probes;
    for (const auto point : {TriggerPoint::BeforeArtifactSkill, TriggerPoint::AfterArtifactSkill})
        buff::rules::admit(world, player, addAngerProbe(probes, point));
    const auto initial = angerOf(world, player);
    checkArtifactEffects(world, 0, 0);
    REQUIRE(world.tick(tapFrame(world, 0, InputKey::Attack | InputKey::Artifact1)));
    // 点按在同帧松开，按住键已经清空。按实际激活的技能条目核对普攻。
    const auto active = world.ecs().get<SkillCastComponent>(player).skill;
    REQUIRE(active != kNoSkill);
    const auto& book = world.ecs().get<SkillBookComponent>(player);
    CHECK(book.entries.at(book.skills.at(active).slot) == basicActionKey(EnumBasicAction::Attack));
    CHECK(angerOf(world, player) == initial + "2"_fx);
    const auto& slot = world.ecs().get<ArtifactSlotsComponent>(player).slots[0];
    REQUIRE(slot.skillId == 30060);
    REQUIRE(slot.uses == 1);
    CHECK(slot.cdLeft == Fixed{});
    CHECK_FALSE(artifact::rules::canCast(world, player, slot));
    checkArtifactEffects(world, 0, 0);
    // 按键帧计作第一个有效步。忙碌时再次点按不消耗，也不能重新计时。
    REQUIRE(world.tick(tapFrame(world, 0, InputKey::Artifact1)));
    checkArtifactEffects(world, 0, 0);
    auto& room = world.ecs().singleton<mugen::sim::RoomState>();
    room.paused = true;
    for (int i = 0; i < 6; ++i)
    {
        artifactStep(world);
        checkArtifactEffects(world, 0, 0);
    }
    room.paused = false;
    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    REQUIRE(restored.hash() == world.hash());
    for (int tick = 3; tick <= 12; ++tick)
    {
        artifactStep(world);
        artifactStep(restored);
        CHECK(restored.hash() == world.hash());
        checkArtifactEffects(world, tick < 6 ? 0 : 1, 0);
        CHECK(slot.uses == 1);
    }
    CHECK(angerOf(world, player) == initial + "2"_fx);
    CHECK(artifact::rules::canCast(world, player, slot));
}

TEST_CASE("P6aArtifact identical abilities on two slots keep independent cooldowns across restore")
{
    bool automatic = false;
    int secondTap = 2;
    SUBCASE("auto taps on frames 1 and 2") { automatic = true; }
    SUBCASE("manual taps on frames 1 and 7") { secondTap = 7; }
    SUBCASE("manual taps on frames 1 and 2") {}

    World world;
    const Entity player = equipArtifacts(world, 141007);
    auto& ecs = world.ecs();
    auto& hero = ecs.get<TransformComponent>(player);
    hero.position.x = "750"_fx;
    hero.towardX = 1;
    ecs.each<IdentityComponent, TransformComponent>([&](Entity, const IdentityComponent& id, TransformComponent& t) {
        if (id.kind == SpawnKind::Role && id.camp == EntityCamp::Enemy)
        {
            t.position = hero.position;
            t.position.x += "200"_fx;
        }
    });
    gameui::LocalAutoFightController controller;
    controller.reset();
    InputSampler sampler;
    World restored;
    for (int tick = 1; tick <= 15; ++tick)
    {
        CAPTURE(tick);
        const auto key = tick == 1 ? InputKey::Artifact1 : tick == secondTap ? InputKey::Artifact2 : InputKey::None;
        FrameInput frame = tapFrame(world, 0, key);
        if (automatic)
        {
            const auto input = controller.sample(world, player, sampler);
            REQUIRE(input.has_value());
            if (tick <= 2)
            {
                REQUIRE(input->pressed == key);
                REQUIRE(input->released == key);
            }
            frame.players.front() = *input;
        }
        REQUIRE(world.tick(frame));
        const auto& slots = ecs.get<ArtifactSlotsComponent>(player).slots;
        CHECK(slots[0].uses == 1);
        CHECK(slots[1].uses == (tick >= secondTap ? 1 : 0));
        checkArtifactEffects(world, tick < 6 ? 0 : tick < secondTap + 5 ? 1 : 2, 0);
        if (tick == 6)
        {
            // 第一槽刚进入冷却，快照必须保留实例来源，后续第二槽仍能触发。
            ByteBuffer snapshot;
            world.serialize(snapshot);
            snapshot.resetPosition();
            REQUIRE(restored.deserialize(snapshot));
        }
        if (tick > 6)
            REQUIRE(restored.tick(frame));
        if (tick >= 6)
            CHECK(restored.hash() == world.hash());
    }
}

TEST_CASE("P6aArtifact a repeated button keeps its own cooldown separate from ordinary admission")
{
    World world;
    const Entity player = equipArtifacts(world, 141007);
    REQUIRE(world.tick(tapFrame(world, 0, InputKey::Artifact1)));
    for (int tick = 2; tick <= 6; ++tick)
        artifactStep(world);
    checkArtifactEffects(world, 1, 0);
    const auto& list = world.ecs().get<AbilityListComponent>(player);
    const auto firstCount = list.instances.size();
    // 同帧重派仍要命中原实例的能力冷却，不能靠新建实例绕过。
    buff::rules::fireArtifactButton(world, player, 1, 30060);
    CHECK(list.instances.size() == firstCount);
    buff::rules::admitAbility(world, player, 148060);
    REQUIRE(list.instances.size() == firstCount + 1);
    CHECK(list.instances.back().cdLeft == Fixed{});
    buff::rules::admitAbility(world, player, 148060);
    CHECK(list.instances.size() == firstCount + 1);
    artifactStep(world);
    checkArtifactEffects(world, 1, 0);
}

TEST_CASE("P6aArtifact zero delay slot fires independently while the other slot is pending")
{
    World world;
    const Entity player = equipArtifacts(world);
    REQUIRE(world.tick(tapFrame(world, 0, InputKey::Artifact1)));
    checkArtifactEffects(world, 0, 0);
    REQUIRE(world.tick(tapFrame(world, 0, InputKey::Artifact2)));
    checkArtifactEffects(world, 0, 1);
    for (int tick = 3; tick <= 12; ++tick)
    {
        artifactStep(world);
        checkArtifactEffects(world, tick < 6 ? 0 : 1, 1);
    }
    const auto& slots = world.ecs().get<ArtifactSlotsComponent>(player).slots;
    CHECK(slots[0].uses == 1);
    CHECK(slots[1].uses == 1);
}

TEST_CASE("P6aArtifact pending button survives room transfer without a second use")
{
    World world;
    const Entity player = equipArtifacts(world);
    REQUIRE(world.tick(tapFrame(world, 0, InputKey::Artifact1)));
    test::admitTransferRequest(world, 2010102, {"300"_fx, {}, "300"_fx});
    artifactStep(world);
    REQUIRE(world.ecs().singleton<mugen::sim::RoomState>().roomId == 2010102);
    REQUIRE(world.ecs().singleton<PlayerSlots>().entities.at(0) == player);
    checkArtifactEffects(world, 0, 0);
    for (int i = 0; i < 60; ++i)
        artifactStep(world);
    checkArtifactEffects(world, 1, 0);
    CHECK(world.ecs().get<ArtifactSlotsComponent>(player).slots[0].uses == 1);
}

TEST_CASE("P6aArtifact auto taps both slots and does not repeat a continuously ready button")
{
    World world;
    const Entity player = equipArtifacts(world);
    auto& ecs = world.ecs();
    auto position = ecs.get<TransformComponent>(player).position;
    position.x += "200"_fx;
    ecs.each<IdentityComponent, TransformComponent>([&](Entity, const IdentityComponent& id, TransformComponent& t) {
        if (id.kind == SpawnKind::Role && id.camp == EntityCamp::Enemy)
            t.position = position;
    });
    gameui::LocalAutoFightController controller;
    controller.reset();
    InputSampler sampler;
    const auto& slots = ecs.get<ArtifactSlotsComponent>(player).slots;
    for (int tick = 1; tick <= 30; ++tick)
    {
        const auto input = controller.sample(world, player, sampler);
        REQUIRE(input.has_value());
        if (tick <= 2)
        {
            const auto key = tick == 1 ? InputKey::Artifact1 : InputKey::Artifact2;
            REQUIRE(input->pressed == key);
            REQUIRE(input->released == key);
        }
        else
            CHECK_FALSE(hasAny(input->pressed, InputKey::Artifact1 | InputKey::Artifact2));
        REQUIRE(world.tick(FrameInput{world.frame() + 1, {*input}, {}, {}}));
        CHECK(slots[0].uses == 1);
        CHECK(slots[1].uses == (tick >= 2 ? 1 : 0));
        checkArtifactEffects(world, tick >= 6 ? 1 : 0, tick >= 2 ? 1 : 0);
    }
}

TEST_CASE("P6aArtifact disable and hit or death states block the cast gate")
{
    ArtifactWorld h;
    CHECK(artifact::rules::canCast(h.world, h.player, h.slot(1)));

    h.slot(1).disabled = true;
    CHECK_FALSE(artifact::rules::canCast(h.world, h.player, h.slot(1)));
    h.slot(1).disabled = false;

    auto& state = h.world.ecs().get<RoleStateComponent>(h.player);
    for (const RoleStateId blocked : {RoleStateId::Death, RoleStateId::Hit, RoleStateId::HitSwitch,
                                      RoleStateId::HitUp, RoleStateId::HitDown, RoleStateId::HitFloor,
                                      RoleStateId::GetUp})
    {
        state.state = blocked;
        CHECK_FALSE(artifact::rules::canCast(h.world, h.player, h.slot(1)));
    }
    state.state = RoleStateId::Attack;
    CHECK(artifact::rules::canCast(h.world, h.player, h.slot(1)));

    h.world.ecs().get<StatusFlagsComponent>(h.player).addFlag(BuffFlag::Stun);
    CHECK_FALSE(artifact::rules::canCast(h.world, h.player, h.slot(1)));
}

TEST_CASE("P6aArtifact input requests are drained by ArtifactSystem and cast via keys")
{
    // 两槽均已占用：Artifact1/Artifact2 各驱动一个槽。
    ArtifactWorld h;
    BuffGuard probes;
    const int32_t before = addAngerProbe(probes, TriggerPoint::BeforeArtifactSkill);
    BuffContext spawnBuff;
    spawnBuff.applicator = h.player;
    spawnBuff.target     = h.player;
    buff::rules::admit(h.world, h.player, before, spawnBuff);

    h.world.tick(tapFrame(h.world, 0, InputKey::Artifact1));
    CHECK(angerOf(h.world, h.player) == "1"_fx);
    CHECK(h.slot(1).uses == 1);
    CHECK(h.slot(2).uses == 0);

    h.world.tick(tapFrame(h.world, 0, InputKey::Artifact2));
    CHECK(angerOf(h.world, h.player) == "2"_fx);
    CHECK(h.slot(2).uses == 1);

    // 按下并按住：按下当帧施放一次，按住期间与松开帧只排空请求，不重复施放。
    FrameInput hold = tapFrame(h.world, 0, InputKey::Artifact1);
    hold.players[0].released = InputKey::None;
    hold.players[0].held     = InputKey::Artifact1;
    h.world.tick(hold);
    CHECK(h.slot(1).uses == 2);
    FrameInput stillHeld;
    stillHeld.frame          = h.world.frame() + 1;
    stillHeld.players        = hold.players;
    stillHeld.players[0].pressed = InputKey::None;
    h.world.tick(stillHeld);
    FrameInput release;
    release.frame            = h.world.frame() + 1;
    release.players          = hold.players;
    release.players[0].pressed = InputKey::None;
    release.players[0].held    = InputKey::None;
    release.players[0].released = InputKey::Artifact1;
    h.world.tick(release);
    CHECK(h.slot(1).uses == 2);
}

TEST_CASE("P6aArtifact and ordinary skill taps observe different cooldown and hitstop boundaries")
{
    ArtifactWorld h({3}, {1000});
    auto& ecs = h.world.ecs();
    ecs.add(h.player, HitStateComponent{});

    // 普通技能绑定固定动作键，保持合成世界独立于装配栏配置。
    RowGuard<SkillDef, int32_t (*)(const SkillDef&)> skills([](const SkillDef& row) { return row.id; });
    SkillDef skill;
    skill.id = nextTestSkillId();
    skill.type = -1;
    skill.cdMs = 500;
    skill.costEp = 20;
    auto& book = ecs.get<SkillBookComponent>(h.player);
    book.entries = {basicActionKey(EnumBasicAction::Attack)};
    auto& runtime = book.skills.emplace_back();
    runtime.configId = skills.add(skill);
    runtime.releaseCount = 0;
    runtime.timing = true;
    runtime.coldMaxTime = Fixed::fromInt(skill.cdMs);
    runtime.cd = kLogicDtMs;
    const int32_t coldEnd = addAngerProbe(h.buffs, TriggerPoint::SkillColdEnd);
    buff::rules::admit(h.world, h.player, coldEnd);

    auto& slot = h.slot(1);
    auto& pause = ecs.get<PauseComponent>(h.player);
    SUBCASE("both cooldowns have exactly one step left")
    {
        slot.cdLeft = kLogicDtSec;
    }
    SUBCASE("both ready on the last paused step")
    {
        // 顿帧中先补完普通技能次数并扣完神器延迟，下一帧只剩暂停门。
        slot.delayLeft = kLogicDtSec;
        pause.freezeMs = kLogicDtMs + kLogicDtMs;
        REQUIRE(h.world.tick(FrameInput{1, {}, {}, {}}));
        REQUIRE(pause.paused);
        REQUIRE(pause.freezeMs == kLogicDtMs);
        CHECK(angerOf(h.world, h.player) == "1"_fx);
        CHECK(runtime.releaseCount == 1);
        CHECK_FALSE(runtime.timing);
        CHECK(runtime.cd == Fixed{});
        CHECK(slot.delayLeft == Fixed{});
        REQUIRE(artifact::rules::canCast(h.world, h.player, slot));
    }

    REQUIRE(h.world.tick(tapFrame(h.world, 0, InputKey::Attack | InputKey::Artifact1)));
    CHECK_FALSE(pause.paused);
    CHECK(angerOf(h.world, h.player) == "1"_fx);
    const auto& health = ecs.get<HealthComponent>(h.player);
    CHECK(health.ep == health.maxEp - "20"_fx);
    CHECK(runtime.timing);
    CHECK(runtime.cd == "500"_fx);
    CHECK(runtime.releaseCount == 0);
    CHECK(slot.uses == 0);
    CHECK(slot.cdLeft == Fixed{});
    CHECK(artifact::rules::canCast(h.world, h.player, slot));
    const auto& buttons = ecs.get<IntentComponent>(h.player).buttons;
    REQUIRE(buttons.size() == 2);
    CHECK(buttons[0].key == InputKey::Attack);
    CHECK(buttons[0].edge == KeyEdge::Pressed);
    CHECK(buttons[1].key == InputKey::Attack);
    CHECK(buttons[1].edge == KeyEdge::Released);

    REQUIRE(h.world.tick(FrameInput{h.world.frame() + 1, {}, {}, {}}));
    CHECK(angerOf(h.world, h.player) == "1"_fx);
    CHECK(slot.uses == 0);
    REQUIRE(h.world.tick(tapFrame(h.world, 0, InputKey::Artifact1)));
    CHECK(slot.uses == 1);
    CHECK(slot.cdLeft == "3"_fx - kLogicDtSec);
    CHECK(slot.delayLeft == "1"_fx - kLogicDtSec);
}

TEST_CASE("P6aArtifact slot fields participate in clone, snapshot and hash")
{
    test::ScopedSkillClientConfig configGuard;
    ArtifactWorld h;
    configureArtifactRestoreWorld(h);
    h.slot(1).cdLeft    = "3.5"_fx;
    h.slot(1).delayLeft = "1.25"_fx;
    h.slot(1).uses      = 4;
    h.slot(2).disabled  = true;

    World mirror = h.world.clone();
    const Entity mirrorPlayer = mirror.ecs().singleton<PlayerSlots>().entities.at(0);
    const auto& mirrorSlots   = mirror.ecs().get<ArtifactSlotsComponent>(mirrorPlayer);
    CHECK(mirrorSlots.slots[0].armamentId == h.armamentOne);
    CHECK(mirrorSlots.slots[0].skillId == h.skillOne);
    CHECK(mirrorSlots.slots[0].cdLeft == "3.5"_fx);
    CHECK(mirrorSlots.slots[0].delayLeft == "1.25"_fx);
    CHECK(mirrorSlots.slots[0].uses == 4);
    CHECK(mirrorSlots.slots[1].disabled);
    CHECK(mirror.hash() == h.world.hash());

    mirror.ecs().get<ArtifactSlotsComponent>(mirrorPlayer).slots[0].cdLeft = Fixed{};
    CHECK(mirror.hash() != h.world.hash());

    ByteBuffer buffer;
    h.world.serialize(buffer);
    BinaryReader header(buffer);
    uint32_t version = 0;
    REQUIRE(header.read(version));
    CHECK(version == kWorldSnapshotVersion);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    const Entity restoredPlayer = restored.ecs().singleton<PlayerSlots>().entities.at(0);
    const auto& restoredSlots    = restored.ecs().get<ArtifactSlotsComponent>(restoredPlayer);
    CHECK(restoredSlots.slots[0].cdLeft == "3.5"_fx);
    CHECK(restoredSlots.slots[0].delayLeft == "1.25"_fx);
    CHECK(restoredSlots.slots[0].uses == 4);
    CHECK(restoredSlots.slots[1].disabled);
    CHECK(restored.hash() == h.world.hash());
}

TEST_CASE("P6aArtifact restore rejects runtime identities outside the validated setup atomically")
{
    test::ScopedSkillClientConfig configGuard;
    ArtifactWorld h;
    configureArtifactRestoreWorld(h);
    World destination = h.world.clone();
    const auto before = destination.hash();
    const int32_t foreignArmament = nextTestArmamentId();
    const int32_t foreignSkill = nextTestSkillId();
    h.armaments.add(foreignArmament, 2);
    h.artifacts.add(makeStarRow(foreignArmament, 2, 1, foreignSkill));
    SUBCASE("current controlled entity") {}
    SUBCASE("inactive old transformation retains its identity")
    {
        h.world.ecs().remove<PlayerControlComponent>(h.player);
        h.world.ecs().remove<PlayerInputStateComponent>(h.player);
        h.world.ecs().add(h.player, InactiveComponent{});
    }

    for (size_t index = 0; index < kArtifactSlotCount; ++index)
    {
        CAPTURE(index);
        auto& slots = h.world.ecs().get<ArtifactSlotsComponent>(h.player);
        const auto authored = artifact::rules::buildSlots(h.world.setup().players.front());
        std::array<ArtifactSlotState, 6> corruptions;
        corruptions.fill(authored.slots[index]);
        corruptions[0] = authored.slots[1 - index]; // 同职业另一个合法武装。
        corruptions[1] = {foreignArmament, 2, 1, foreignSkill, {}, {}, false, 0}; // 作者配置中完整合法的跨职业身份。
        corruptions[2].occupation = 2;
        ++corruptions[3].star;
        corruptions[4].skillId = foreignSkill;
        corruptions[5] = {};
        for (size_t mutation = 0; mutation < corruptions.size(); ++mutation)
        {
            CAPTURE(mutation);
            slots = authored;
            slots.slots[index] = corruptions[mutation];
            std::string error;
            REQUIRE(validateWorldSetup(h.world.setup(), error));
            ByteBuffer buffer;
            h.world.serialize(buffer);
            buffer.resetPosition();
            CHECK_FALSE(destination.deserialize(buffer));
            CHECK(destination.hash() == before);
        }
    }
}

TEST_CASE("P6aArtifact restore rejects occupied runtime slots without a matching setup slot")
{
    test::ScopedSkillClientConfig configGuard;
    ArtifactWorld h;
    SUBCASE("setup has no player for the runtime control slot") {}
    SUBCASE("setup second slot is empty")
    {
        configureArtifactRestoreWorld(h, 1);
        h.slot(2) = h.slot(1);
    }
    ByteBuffer buffer;
    h.world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    CHECK_FALSE(restored.deserialize(buffer));
    CHECK_FALSE(restored.initialized());
}

TEST_CASE("P6aArtifact restore retains dead heroes and inactive transformation slot state")
{
    test::ScopedSkillClientConfig configGuard;
    ArtifactWorld h;
    configureArtifactRestoreWorld(h);
    SUBCASE("dead hero remains a participant")
    {
        h.world.ecs().get<HealthComponent>(h.player).dead = true;
        auto& state = h.world.ecs().get<RoleStateComponent>(h.player);
        state.state = RoleStateId::Death;
        state.deathCompleted = true;
    }
    SUBCASE("inactive old transformation no longer has control")
    {
        const Entity old = h.player;
        const Entity current = spawnPlayer(h.world);
        h.world.ecs().get<IdentityComponent>(current).playerSlot = 0;
        h.world.ecs().get<ArtifactSlotsComponent>(current) = artifact::rules::buildSlots(h.world.setup().players.front());
        h.world.ecs().remove<PlayerControlComponent>(old);
        h.world.ecs().remove<PlayerInputStateComponent>(old);
        h.world.ecs().add(old, InactiveComponent{});
    }
    h.slot(1).cdLeft = "3.5"_fx;
    h.slot(1).delayLeft = "1.25"_fx;
    h.slot(1).uses = 4;
    h.slot(2).disabled = true;
    ByteBuffer buffer;
    h.world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    CHECK(restored.hash() == h.world.hash());
}

TEST_CASE("P6aArtifact restore permits setup players not yet spawned or already removed")
{
    test::ScopedSkillClientConfig configGuard;
    ArtifactWorld h;
    configureArtifactRestoreWorld(h);
    SUBCASE("initialized before materialization")
    {
        const WorldSetup setup = h.world.setup();
        REQUIRE(h.world.init(setup));
    }
    SUBCASE("participant removal through the authority command")
    {
        FrameInput input;
        input.frame = h.world.frame() + 1;
        input.systemCommands.push_back(RemoveParticipantCommand{0});
        REQUIRE(h.world.tick(input));
        REQUIRE_FALSE(h.world.ecs().alive(h.player));
    }
    REQUIRE(h.world.ecs().singleton<PlayerSlots>().entities.empty());
    REQUIRE(h.world.setup().players.size() == 1);
    ByteBuffer buffer;
    h.world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    CHECK(restored.hash() == h.world.hash());
}

TEST_CASE("P6aArtifact authored rows on a mounted pack validate the real star chain")
{
    // 依赖已加载的作者数据；冻结的正式 config.bin 模式不匹配时本用例按预期失败，
    // 由父会话挂载临时包运行（armament 141002 / occupation 1 / star 1 -> skill 30010）。
    REQUIRE(test::ensureContentVfs());
    REQUIRE(conf::Config::instance().load("/mugen/config/config.bin"));

    const auto* row = artifact::rules::findStarRow(141002, 1, 1);
    REQUIRE(row != nullptr);
    CHECK(row->skillId == 30010);
    CHECK(row->skill.metadataFound);
    const auto found = std::find(row->skill.buffIds.begin(), row->skill.buffIds.end(), int64_t{12001000});
    CHECK(found != row->skill.buffIds.end());
    CHECK(conf::Config::instance().find<conf::battle::BuffDef>(12001000) != nullptr);

    WorldSetup setup;
    setup.mode = WorldMode::Battle;
    PlayerSetup player = loadout::defaultSetup(101);
    player.slot = 0;
    player.artifactSlots.push_back({141002, 1, 1});
    setup.players.push_back(player);
    std::string error;
    CHECK(validateWorldSetup(setup, error));

    WorldSetup pvp = setup;
    pvp.pvp        = true;
    CHECK_FALSE(validateWorldSetup(pvp, error));
}
