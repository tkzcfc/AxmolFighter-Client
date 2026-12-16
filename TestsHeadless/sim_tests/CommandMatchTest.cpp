#include "InputTestSupport.h"
#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "command/CommandCompiler.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/net/NetCodec.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/replay/Replay.h"
#include "mugen/sim/rollback/RollbackSession.h"

using namespace mugen;
using namespace mugen::sim;

namespace
{
template <class T>
std::vector<T>& rows()
{
    return const_cast<std::vector<T>&>(conf::Config::instance().table<T>());
}

// 测试只改定义表；析构恢复，避免影响后续场景或测试顺序。
class Definitions
{
public:
    Definitions()
    {
        REQUIRE(test::ensureContentVfs());
        auto& config = conf::Config::instance();
        if (!config.loaded())
            REQUIRE(config.load("/mugen/config/config.bin"));
        auto& avatar = *AvatarAssetCache::getInstance();
        if (!avatar.isLoaded())
            REQUIRE(avatar.load("/mugen/config/avatar.bin"));
        m_commands = rows<conf::battle::CommandDef>();
        m_leaves = rows<conf::SkillLeafConfig>();
        m_skills = rows<conf::battle::SkillDef>();
    }
    ~Definitions()
    {
        rows<conf::battle::CommandDef>() = std::move(m_commands);
        rows<conf::SkillLeafConfig>() = std::move(m_leaves);
        rows<conf::battle::SkillDef>() = std::move(m_skills);
    }
    void command(int32_t leaf, std::string_view text, int32_t priority = 0)
    {
        const auto leafId = mugen::conf::SkillLeafId{leaf};
        auto& table = rows<conf::battle::CommandDef>();
        std::erase_if(table, [&](const auto& def) { return def.id == leafId; });
        conf::battle::CommandDef def;
        def.id = leafId;
        def.skillId = conf::Config::instance().getById<conf::SkillLeafConfig>(leafId).skillId;
        def.priority = priority;
        std::string error;
        REQUIRE(tools::command::compile(text, def.steps, error));
        table.push_back(std::move(def));
        std::sort(table.begin(), table.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    }
    void holdRelease(int32_t id)
    {
        const auto leafId = mugen::conf::SkillLeafId{id};
        auto& leaf = const_cast<conf::SkillLeafConfig&>(conf::Config::instance().getById<conf::SkillLeafConfig>(leafId));
        leaf.castMode = conf::EnumSkillCastMode::HoldRelease;
        auto& def = const_cast<conf::battle::SkillDef&>(conf::Config::instance().getById<conf::battle::SkillDef>(leaf.skillId));
        const auto clip = def.sequences.front().front();
        def.releaseSequences = {{clip}};
        // 释放段与按下段取不同片段，便于直接观察切换。
        const auto& attack = conf::Config::instance().getById<conf::battle::SkillDef>(920050);
        def.sequences = {{attack.sequences.front().front()}};
    }
private:
    std::vector<conf::battle::CommandDef> m_commands;
    std::vector<conf::SkillLeafConfig> m_leaves;
    std::vector<conf::battle::SkillDef> m_skills;
};

World makeWorld(bool advanced = false, bool pvp = false, bool offHotbar = false, bool relocateForbidden = false,
                size_t movedSlotIndex = 0)
{
    WorldSetup setup;
    setup.seed = 31;
    setup.roomId = 2071501;
    setup.mode = WorldMode::Battle;
    setup.aiEnabled = false;
    setup.pvp = pvp;
    auto player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.camp = 2;
    if (advanced)
        player.professionId = static_cast<conf::ProfessionId>(11);
    if (offHotbar)
        player.hotbarLeafIds[0] = mugen::conf::SkillLeafId{0};
    if (relocateForbidden)
        std::swap(player.hotbarLeafIds[0], player.hotbarLeafIds[6]);
    std::swap(player.hotbarLeafIds[0], player.hotbarLeafIds[movedSlotIndex]);
    setup.players = {player};
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    world.ecs().get<TransformComponent>(world.ecs().singleton<PlayerSlots>().entities.at(0)).towardX = 1;
    return world;
}
Entity hero(World& world) { return world.ecs().singleton<PlayerSlots>().entities.at(0); }
void direction(World& world, InputDirection dir)
{
    world.tick(inputtest::frameWith(world.frame() + 1, inputtest::dirInput(0, dir)));
}
void empty(World& world)
{
    FrameInput frame;
    frame.frame = world.frame() + 1;
    world.tick(frame);
}
void tap(World& world, InputKey key = InputKey::Skill)
{
    const auto dir = world.ecs().get<PlayerInputStateComponent>(hero(world)).direction;
    world.tick(inputtest::frameWith(world.frame() + 1, inputtest::tapInput(0, key, dir)));
}
void downForward(World& world)
{
    direction(world, InputDirection::Down);
    direction(world, InputDirection::Right);
}
int32_t castLeaf(World& world)
{
    const auto entity = hero(world);
    const auto& cast = world.ecs().get<SkillCastComponent>(entity);
    return cast.skill == kNoSkill
               ? 0
               : static_cast<int32_t>(world.ecs().get<SkillBookComponent>(entity).skills[cast.skill].leafId);
}
void blockLeaf(World& world, int32_t leaf)
{
    const auto leafId = mugen::conf::SkillLeafId{leaf};
    for (auto& skill : world.ecs().get<SkillBookComponent>(hero(world)).skills)
        if (skill.leafId == leafId)
        {
            skill.releaseCount = 0;
            skill.cd = Fixed::fromInt(100000);
        }
}
}  // namespace

TEST_CASE("CommandMatchTest: direction sequence, diagonal skip and explicit diagonal")
{
    Definitions defs;
    defs.command(10050, "↓→<Skill>");
    auto world = makeWorld();
    direction(world, InputDirection::Down);
    SUBCASE("direct") { direction(world, InputDirection::Right); }
    SUBCASE("unrequired diagonal")
    {
        direction(world, InputDirection::DownRight);
        direction(world, InputDirection::Right);
    }
    tap(world);
    CHECK(castLeaf(world) == 10050);
}

TEST_CASE("CommandMatchTest: required diagonals and repeated directions cannot be omitted")
{
    Definitions defs;
    SUBCASE("diagonal required")
    {
        defs.command(10050, "↓↘→<Skill>");
        auto world = makeWorld();
        downForward(world);
        tap(world);
        CHECK(castLeaf(world) == 0);
    }
    SUBCASE("diagonal present")
    {
        defs.command(10050, "↓↘→<Skill>");
        auto world = makeWorld();
        direction(world, InputDirection::Down);
        direction(world, InputDirection::DownRight);
        direction(world, InputDirection::Right);
        tap(world);
        CHECK(castLeaf(world) == 10050);
    }
    SUBCASE("repeat needs neutral")
    {
        defs.command(10050, "↓↓<Skill>");
        auto world = makeWorld();
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Down);
        tap(world);
        CHECK(castLeaf(world) == 0);
        direction(world, InputDirection::Neutral);
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Neutral);
        tap(world);
        CHECK(castLeaf(world) == 10050);
    }
    SUBCASE("diagonal excursion is not a repeated direction")
    {
        // 终键前回中，避免技能的方向列限制掩盖指令匹配结果。
        defs.command(10050, "↓↓<Skill>");
        auto world = makeWorld();
        direction(world, InputDirection::Down);
        direction(world, InputDirection::DownRight);
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Neutral);
        tap(world);
        CHECK(castLeaf(world) == 0);
    }
    SUBCASE("neutral does not hide a different direction between repeats")
    {
        defs.command(10050, "↓↓<Skill>");
        auto world = makeWorld();
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Neutral);
        direction(world, InputDirection::DownRight);
        direction(world, InputDirection::Neutral);
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Neutral);
        tap(world);
        CHECK(castLeaf(world) == 0);
    }
    SUBCASE("cardinal excursion is not a repeated direction")
    {
        defs.command(10050, "↓↓<Skill>");
        auto world = makeWorld();
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Right);
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Neutral);
        tap(world);
        CHECK(castLeaf(world) == 0);
    }
    SUBCASE("repeated diagonal accepts neutral release")
    {
        defs.command(10050, "↘↘<Skill>");
        auto world = makeWorld();
        direction(world, InputDirection::DownRight);
        direction(world, InputDirection::Neutral);
        direction(world, InputDirection::DownRight);
        direction(world, InputDirection::Neutral);
        tap(world);
        CHECK(castLeaf(world) == 10050);
    }
}

TEST_CASE("CommandMatchTest: step gaps are inclusive and facing locks on first step")
{
    Definitions defs;
    defs.command(10050, "←↓→<Skill>");
    auto world = makeWorld();
    auto& transform = world.ecs().get<TransformComponent>(hero(world));
    SUBCASE("right-facing start and mid-command flip")
    {
        transform.towardX = 1;
        direction(world, InputDirection::Left);
        transform.towardX = -1;
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Right);
        tap(world);
        CHECK(castLeaf(world) == 10050);
    }
    SUBCASE("left-facing mirrored start")
    {
        transform.towardX = -1;
        direction(world, InputDirection::Right);
        transform.towardX = 1;
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Left);
        tap(world);
        CHECK(castLeaf(world) == 10050);
    }
    SUBCASE("gap equals window")
    {
        direction(world, InputDirection::Left);
        direction(world, InputDirection::Neutral);
        for (int i = 0; i < 8; ++i) empty(world);
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Right);
        tap(world);
        CHECK(castLeaf(world) == 10050);
    }
    SUBCASE("gap expires")
    {
        direction(world, InputDirection::Left);
        direction(world, InputDirection::Neutral);
        for (int i = 0; i < 9; ++i) empty(world);
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Right);
        tap(world);
        CHECK(castLeaf(world) == 0);
    }
    SUBCASE("holding directions does not consume the next step window")
    {
        direction(world, InputDirection::Left);
        for (int i = 0; i < 12; ++i) empty(world);
        direction(world, InputDirection::Down);
        for (int i = 0; i < 12; ++i) empty(world);
        direction(world, InputDirection::Right);
        for (int i = 0; i < 12; ++i) empty(world);
        tap(world);
        CHECK(castLeaf(world) == 10050);
    }
}

TEST_CASE("CommandMatchTest: completion windows include released directions, transitions and key edges")
{
    Definitions defs;
    defs.command(10050, "↓→<Skill>");
    auto world = makeWorld();
    bool expired = false;
    SUBCASE("released direction at window boundary")
    {
        downForward(world);
        direction(world, InputDirection::Neutral);
        for (int i = 0; i < 8; ++i) empty(world);
    }
    SUBCASE("released direction exceeds window")
    {
        downForward(world);
        direction(world, InputDirection::Neutral);
        for (int i = 0; i < 9; ++i) empty(world);
        expired = true;
    }
    SUBCASE("skipped diagonal transition at window boundary")
    {
        direction(world, InputDirection::Down);
        direction(world, InputDirection::DownRight);
        for (int i = 0; i < 8; ++i) empty(world);
        direction(world, InputDirection::Right);
    }
    SUBCASE("skipped diagonal transition does not extend the window")
    {
        direction(world, InputDirection::Down);
        direction(world, InputDirection::DownRight);
        for (int i = 0; i < 9; ++i) empty(world);
        direction(world, InputDirection::Right);
        expired = true;
    }
    SUBCASE("key edge at window boundary")
    {
        defs.command(10050, "<Skill><Skill>");
        tap(world);
        for (int i = 0; i < 8; ++i) empty(world);
    }
    SUBCASE("key edge exceeds window")
    {
        defs.command(10050, "<Skill><Skill>");
        tap(world);
        for (int i = 0; i < 9; ++i) empty(world);
        expired = true;
    }
    tap(world);
    CHECK(castLeaf(world) == (expired ? 0 : 10050));
}

TEST_CASE("CommandMatchTest: priority then step count then skill id are precomputed")
{
    Definitions defs;
    defs.command(10050, "→<Skill>", 5);
    defs.command(10060, "↓→<Skill>", 4);
    defs.command(10070, "↓→<Skill>", 4);
    int32_t expected = 10050;
    SUBCASE("priority wins") {}
    SUBCASE("length wins")
    {
        defs.command(10050, "→<Skill>", 4);
        expected = conf::Config::instance().getById<conf::SkillLeafConfig>(mugen::conf::SkillLeafId{10060}).skillId <
                           conf::Config::instance().getById<conf::SkillLeafConfig>(mugen::conf::SkillLeafId{10070}).skillId ? 10060 : 10070;
    }
    SUBCASE("skill id wins")
    {
        defs.command(10050, "↓→<Skill>", 4);
        expected = 10050;
        for (const int32_t leaf : {10060, 10070})
            if (conf::Config::instance().getById<conf::SkillLeafConfig>(mugen::conf::SkillLeafId{leaf}).skillId <
                conf::Config::instance().getById<conf::SkillLeafConfig>(mugen::conf::SkillLeafId{expected}).skillId)
                expected = leaf;
    }
    auto world = makeWorld();
    const auto& candidates = world.ecs().get<SkillBookComponent>(hero(world)).commands;
    REQUIRE(candidates.size() == 3);
    CHECK(candidates.front().leafId == mugen::conf::SkillLeafId{expected});
    downForward(world);
    tap(world);
    CHECK(castLeaf(world) == expected);
}

TEST_CASE("CommandMatchTest: learned off-hotbar leaves cast and unlearned leaves do not")
{
    Definitions defs;
    SUBCASE("off hotbar")
    {
        defs.command(10050, "↓→<Skill>");
        auto world = makeWorld(false, false, true);
        const auto& book = world.ecs().get<SkillBookComponent>(hero(world));
        REQUIRE(book.commands.size() == 1);
        CHECK(book.entries[book.commands.front().slot] == SkillEntryKey{SkillEntryKind::Command, 10050});
        downForward(world);
        tap(world);
        CHECK(castLeaf(world) == 10050);
    }
    SUBCASE("unlearned")
    {
        auto world = makeWorld();
        direction(world, InputDirection::Left);
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Right);
        tap(world);
        CHECK(castLeaf(world) == 0);
    }
    SUBCASE("real advanced leaf")
    {
        auto world = makeWorld(true);
        const auto& book = world.ecs().get<SkillBookComponent>(hero(world));
        REQUIRE(book.commands.size() == 1);
        CHECK(book.entries[book.commands.front().slot] == SkillEntryKey{SkillEntryKind::Command, 11012});
        direction(world, InputDirection::Left);
        direction(world, InputDirection::Down);
        direction(world, InputDirection::Right);
        tap(world);
        CHECK(castLeaf(world) == 11012);
    }
}

TEST_CASE("CommandMatchTest: uncastable candidates fall through and hit consumes history")
{
    Definitions defs;
    defs.command(10050, "↓→<Attack>", 10);
    defs.command(10060, "→<Attack>", 0);
    auto world = makeWorld();
    SUBCASE("next castable")
    {
        blockLeaf(world, 10050);
        downForward(world);
        tap(world, InputKey::Attack);
        CHECK(castLeaf(world) == 10060);
    }
    SUBCASE("own key meaning")
    {
        blockLeaf(world, 10050);
        blockLeaf(world, 10060);
        downForward(world);
        tap(world, InputKey::Attack);
        REQUIRE(castLeaf(world) != 0);
        CHECK(castLeaf(world) != 10050);
        CHECK(castLeaf(world) != 10060);
    }
    SUBCASE("consumed input")
    {
        downForward(world);
        tap(world, InputKey::Attack);
        REQUIRE(castLeaf(world) == 10050);
        skill::rules::forceInterrupt(world, hero(world));
        for (auto& skill : world.ecs().get<SkillBookComponent>(hero(world)).skills)
        {
            skill.cd = {};
            skill.releaseCount = 1;
        }
        tap(world, InputKey::Attack);
        CHECK(castLeaf(world) != 10050);
        CHECK(castLeaf(world) != 10060);
    }
}

TEST_CASE("CommandMatchTest: history endpoint survives pause and cannot use future input")
{
    Definitions defs;
    defs.command(10050, "↓→<Skill>");
    auto world = makeWorld();
    const auto entity = hero(world);
    world.ecs().get<PauseComponent>(entity).freezeMs = Fixed::fromInt(100000);
    tap(world);
    downForward(world);
    world.ecs().get<PauseComponent>(entity).freezeMs = {};
    empty(world);
    CHECK(castLeaf(world) == 0);
    tap(world);
    CHECK(castLeaf(world) == 10050);
}

TEST_CASE("CommandMatchTest: press edges and simultaneous history entries are distinct")
{
    Definitions defs;
    SUBCASE("held skill is not a new command press")
    {
        defs.command(10050, "<Skill>");
        auto world = makeWorld();
        PlayerInput input;
        input.held = InputKey::Skill;
        input.pressed = InputKey::Skill;
        world.tick(inputtest::frameWith(1, input));
        REQUIRE(castLeaf(world) == 10050);
        skill::rules::forceInterrupt(world, hero(world));
        empty(world);
        CHECK(castLeaf(world) == 0);
    }
    SUBCASE("consuming one key preserves a later key in the same frame")
    {
        defs.command(10050, "<Attack>");
        defs.command(10060, "<Skill>");
        auto world = makeWorld();
        PlayerInput input;
        input.pressed = InputKey::Attack | InputKey::Skill;
        input.released = input.pressed;
        world.tick(inputtest::frameWith(1, input));
        REQUIRE(castLeaf(world) == 10050);
        const auto entity = hero(world);
        const auto& cast = world.ecs().get<SkillCastComponent>(entity);
        REQUIRE(cast.nextSkill != kNoSkill);
        CHECK(world.ecs().get<SkillBookComponent>(entity).skills[cast.nextSkill].leafId == mugen::conf::SkillLeafId{10060});
    }
}

TEST_CASE("CommandMatchTest: PVP restriction follows the leaf through remapping and commands")
{
    Definitions defs;
    SUBCASE("remapped hotbar")
    {
        auto world = makeWorld(false, true, false, true);
        tap(world, InputKey::Hotbar1);
        CHECK(castLeaf(world) == 0);
        tap(world, InputKey::Hotbar7);
        CHECK(castLeaf(world) == 10050);
    }
    SUBCASE("command path")
    {
        defs.command(10090, "→<Skill>");
        auto world = makeWorld(false, true);
        direction(world, InputDirection::Right);
        tap(world);
        CHECK(castLeaf(world) == 0);
        CHECK(world.ecs().get<SkillBookComponent>(hero(world)).commandHistoryFloor == 0);
    }
}

TEST_CASE("CommandMatchTest: command input rollback replay restores hash and consumed history")
{
    Definitions defs;
    defs.command(10050, "↓→<Skill>");
    auto world = makeWorld();
    direction(world, InputDirection::Down);
    for (int i = 0; i < 12; ++i) empty(world);
    ByteBuffer snapshot;
    world.serialize(snapshot);
    direction(world, InputDirection::DownRight);
    direction(world, InputDirection::Right);
    tap(world);
    REQUIRE(castLeaf(world) == 10050);
    const auto expected = world.hash();
    World restored;
    snapshot.resetPosition();
    REQUIRE(restored.deserialize(snapshot));
    direction(restored, InputDirection::DownRight);
    direction(restored, InputDirection::Right);
    tap(restored);
    CHECK(restored.hash() == expected);
    CHECK(restored.ecs().get<SkillBookComponent>(hero(restored)).commandHistoryFloor != 0);
    for (int i = 0; i < 20; ++i)
    {
        empty(world);
        empty(restored);
        CHECK(world.hash() == restored.hash());
    }
}

TEST_CASE("CommandMatchTest: transform carries command history, consumption and the originating cast key")
{
    Definitions defs;
    defs.command(10050, "↓→<Skill>");
    auto world = makeWorld();
    const auto old = hero(world);
    direction(world, InputDirection::Down);
    bool consumed = false;
    SUBCASE("unfinished command continues on the new entity") {}
    SUBCASE("consumed command cannot be reused on the new entity")
    {
        direction(world, InputDirection::Right);
        PlayerInput input = inputtest::dirInput(0, InputDirection::Right);
        input.held = InputKey::Skill;
        input.pressed = InputKey::Skill;
        world.tick(inputtest::frameWith(world.frame() + 1, input));
        REQUIRE(castLeaf(world) == 10050);
        REQUIRE(world.ecs().get<SkillCastComponent>(old).castKey == InputKey::Skill);
        consumed = true;
    }
    const auto input = world.ecs().get<PlayerInputStateComponent>(old);
    const auto floor = world.ecs().get<SkillBookComponent>(old).commandHistoryFloor;
    const auto castKey = world.ecs().get<SkillCastComponent>(old).castKey;
    TransformRequest request;
    request.entity = old;
    request.targetRoleId = world.ecs().get<IdentityComponent>(old).configId;
    world.ecs().singleton<EventQueue<TransformRequest>>().push(request);
    runTransform(world);
    const auto neu = hero(world);
    REQUIRE(neu != old);
    CHECK_FALSE(world.ecs().has<PlayerInputStateComponent>(old));
    const auto& transferred = world.ecs().get<PlayerInputStateComponent>(neu);
    CHECK(transferred.direction == input.direction);
    CHECK(transferred.held == input.held);
    CHECK(transferred.nextHistorySerial == input.nextHistorySerial);
    CHECK(transferred.historyHead == input.historyHead);
    CHECK(transferred.historyCount == input.historyCount);
    for (uint32_t i = 0; i < kInputHistoryCapacity; ++i)
    {
        CHECK(transferred.history[i].frame == input.history[i].frame);
        CHECK(transferred.history[i].direction == input.history[i].direction);
        CHECK(transferred.history[i].key == input.history[i].key);
        CHECK(transferred.history[i].facing == input.history[i].facing);
    }
    CHECK(world.ecs().get<SkillBookComponent>(neu).commandHistoryFloor == floor);
    CHECK(world.ecs().get<SkillCastComponent>(neu).castKey == castKey);
    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    CHECK(restored.hash() == world.hash());
    if (consumed)
    {
        auto released = inputtest::dirInput(0, InputDirection::Right);
        released.released = InputKey::Skill;
        world.tick(inputtest::frameWith(world.frame() + 1, released));
        tap(world);
        CHECK(castLeaf(world) == 0);
    }
    else
    {
        direction(world, InputDirection::Right);
        tap(world);
        CHECK(castLeaf(world) == 10050);
    }
}

TEST_CASE("HoldReleaseTest: releasing the starting key enters release sequences once")
{
    Definitions defs;
    defs.holdRelease(10050);
    auto world = makeWorld();
    const auto entity = hero(world);
    PlayerInput input;
    input.held = InputKey::Hotbar1;
    input.pressed = InputKey::Hotbar1;
    world.tick(inputtest::frameWith(1, input));
    REQUIRE(castLeaf(world) == 10050);
    CHECK(world.ecs().get<SkillCastComponent>(entity).castKey == InputKey::Hotbar1);
    const auto skillId = conf::Config::instance().getById<conf::SkillLeafConfig>(mugen::conf::SkillLeafId{10050}).skillId;
    const auto& def = conf::Config::instance().getById<conf::battle::SkillDef>(skillId);
    CHECK(world.ecs().get<ActionTimelineComponent>(entity).clips == def.sequences.front());
    empty(world);
    CHECK(world.ecs().get<SkillCastComponent>(entity).nextSkill == kNoSkill);
    skill::rules::resolveKeyPress(world, entity, InputKey::Attack, KeyEdge::Released);
    CHECK(world.ecs().get<ActionTimelineComponent>(entity).clips == def.sequences.front());
    input.pressed = InputKey::None;
    input.held = InputKey::None;
    input.released = InputKey::Hotbar1;
    world.tick(inputtest::frameWith(world.frame() + 1, input));
    CHECK(world.ecs().get<ActionTimelineComponent>(entity).clips == def.releaseSequences.front());
    CHECK(world.ecs().get<SkillCastComponent>(entity).castKey == InputKey::None);
}

TEST_CASE("HoldReleaseTest: same-frame tap and buffered release enter release sequences")
{
    Definitions defs;
    defs.holdRelease(10050);
    auto world = makeWorld();
    const auto entity = hero(world);
    SUBCASE("same frame tap") { tap(world, InputKey::Hotbar1); }
    SUBCASE("queued cast released before it begins")
    {
        REQUIRE(skill::rules::resolveKeyPress(world, entity, InputKey::Attack, KeyEdge::Pressed));
        REQUIRE(skill::rules::resolveKeyPress(world, entity, InputKey::Hotbar1, KeyEdge::Pressed));
        skill::rules::resolveKeyPress(world, entity, InputKey::Hotbar1, KeyEdge::Released);
        ByteBuffer snapshot;
        world.serialize(snapshot);
        snapshot.resetPosition();
        World restored;
        REQUIRE(restored.deserialize(snapshot));
        CHECK(world.hash() == restored.hash());
        CHECK(restored.ecs().get<SkillCastComponent>(hero(restored)).nextKeyReleased);
        skill::rules::endCast(world, entity);
    }
    const auto skillId = conf::Config::instance().getById<conf::SkillLeafConfig>(mugen::conf::SkillLeafId{10050}).skillId;
    const auto& def = conf::Config::instance().getById<conf::battle::SkillDef>(skillId);
    CHECK(castLeaf(world) == 10050);
    CHECK(world.ecs().get<ActionTimelineComponent>(entity).clips == def.releaseSequences.front());
}

TEST_CASE("HoldReleaseTest: slot16 casts and releases through codec snapshot replay and rollback")
{
    Definitions defs;
    defs.holdRelease(10050);
    auto world = makeWorld(false, false, false, false, 15);
    rollback::RollbackSession session(0, 1);
    session.setWorld(world.clone());
    REQUIRE(session.advanceTo(3));
    CHECK(session.world().ecs().get<SkillCastComponent>(hero(world)).skill == kNoSkill);

    InputSampler sampler;
    sampler.setKey(InputKey::Hotbar16, true);
    PlayerInput press;
    REQUIRE(net::decodePlayerInput(net::encodePlayerInput(sampler.sample(0)), press));
    CHECK(press.held == InputKey::Hotbar16);
    CHECK(press.pressed == InputKey::Hotbar16);
    const auto first = inputtest::frameWith(1, press);
    REQUIRE(world.tick(first));
    REQUIRE(castLeaf(world) == 10050);
    const auto entity = hero(world);
    CHECK(world.ecs().get<SkillCastComponent>(entity).castKey == InputKey::Hotbar16);
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    REQUIRE(book.hotbar.size() == kHotbarKeyCount);
    CHECK(book.hotbar[0] == kNoSkill);
    REQUIRE(book.hotbar[15] != kNoSkill);
    CHECK(book.entries[static_cast<size_t>(book.hotbar[15])] == SkillEntryKey{SkillEntryKind::Hotbar, 16});

    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    CHECK(restored.ecs().get<SkillCastComponent>(hero(restored)).castKey == InputKey::Hotbar16);

    sampler.setKey(InputKey::Hotbar16, false);
    FrameInput release;
    REQUIRE(net::decodeFrameInput(net::encodeFrameInput(inputtest::frameWith(2, sampler.sample(0))), release));
    CHECK(release.players.front().released == InputKey::Hotbar16);
    const auto skillId = conf::Config::instance().getById<conf::SkillLeafConfig>(conf::SkillLeafId{10050}).skillId;
    const auto& def = conf::Config::instance().getById<conf::battle::SkillDef>(skillId);
    for (auto* current : {&world, &restored})
    {
        REQUIRE(current->tick(release));
        CHECK(current->ecs().get<ActionTimelineComponent>(hero(*current)).clips == def.releaseSequences.front());
        CHECK(current->ecs().get<SkillCastComponent>(hero(*current)).castKey == InputKey::None);
        REQUIRE(current->tick(FrameInput{3, {}, {}, {}}));
    }
    CHECK(world.hash() == restored.hash());

    session.addConfirmedInput(1, 0, press);
    session.addConfirmedInput(2, 0, release.players.front());
    REQUIRE(session.flushPendingRollback());
    CHECK(session.stats().rollbacks == 1);
    CHECK(session.hash() == world.hash());

    Replay replay;
    replay.configSchemaHash = 123;
    replay.setup = world.setup();
    replay.frames = {first, release, FrameInput{3, {}, {}, {}}};
    replay.finalWorldHash = world.hash();
    ByteBuffer replayBytes;
    replay.serialize(replayBytes);
    Replay decoded;
    std::string error;
    REQUIRE(decoded.deserialize(replayBytes, 123, error));
    CHECK(decoded.frames.front().players.front().pressed == InputKey::Hotbar16);
    CHECK(decoded.frames[1].players.front().released == InputKey::Hotbar16);
    REQUIRE(decoded.setup.players.front().hotbarLeafIds.size() == kHotbarKeyCount);
    CHECK(decoded.setup.players.front().hotbarLeafIds.back() == conf::SkillLeafId{10050});
    World replayed;
    REQUIRE_FALSE(bootstrapBattle(replayed, decoded.setup).empty());
    replayed.ecs().get<TransformComponent>(hero(replayed)).towardX = 1;
    for (const auto& frame : decoded.frames)
        REQUIRE(replayed.tick(frame));
    CHECK(replayed.hash() == decoded.finalWorldHash);
}
