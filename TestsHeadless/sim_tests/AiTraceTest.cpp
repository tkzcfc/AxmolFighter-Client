#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/debug/AiTrace.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include <tuple>

namespace
{
using namespace mugen;
using namespace mugen::sim;
using Status = ai::BehaviorStatus;
using Kind = conf::battle::AiNodeKind;
using Node = conf::battle::AiNodeDef;

// 第一个分支被禁止，第二个条件失败，第三个动作保持运行。
class TraceContext final : public ai::BehaviorContext
{
public:
    bool canTry(uint8_t branch) const override { return branch != 0; }
    bool test(const Node& node) override
    {
        ++tests;
        return node.kind == Kind::Always;
    }
    void enterAlert() override { FAIL("Unexpected alert"); }
    Status act(const Node&, uint8_t branch) override
    {
        ++actions;
        CHECK(branch == 2);
        return Status::Running;
    }
    int tests = 0;
    int actions = 0;
};

// 记录配置编号，避免稠密下标误当作节点编号。
class VisitLog final : public ai::BehaviorObserver
{
public:
    void visit(int32_t treeId, int32_t nodeId, int branch, std::optional<Status> status) override
    {
        CHECK(treeId == 42);
        rows.emplace_back(nodeId, branch, status);
    }
    std::vector<std::tuple<int32_t, int, std::optional<Status>>> rows;
};

TEST_CASE("AiTrace visits completed nodes in order and skips only rejected branches")
{
    const conf::battle::AiTreeDef tree{42, {
        {10, Kind::Selector, {1, 3, 6, 9}},
        {20, Kind::Sequence, {2}}, {21, Kind::Idle, {}},
        {30, Kind::Sequence, {4, 5}}, {31, Kind::ChancePercent, {}}, {32, Kind::Idle, {}},
        {40, Kind::Sequence, {7, 8}}, {41, Kind::Always, {}}, {42, Kind::Chase, {}},
        {50, Kind::Sequence, {10}}, {51, Kind::Idle, {}},
    }};
    TraceContext plain, traced;
    VisitLog log;
    const ai::BehaviorTree executor(tree);
    CHECK(executor.tick(plain) == Status::Running);
    CHECK(executor.tick(traced, &log) == Status::Running);
    CHECK(traced.tests == plain.tests);
    CHECK(traced.tests == 2);
    CHECK(traced.actions == plain.actions);
    CHECK(traced.actions == 1);
    const decltype(log.rows) expected{
        {20, 0, std::nullopt}, {31, 1, Status::Failure}, {30, 1, Status::Failure},
        {41, 2, Status::Success}, {42, 2, Status::Running}, {40, 2, Status::Running}, {10, -1, Status::Running},
    };
    CHECK(log.rows == expected);
}

// 真实世界只保留最后一个节点及总数。
class RoomTrace final : public sim::debug::AiTraceSink
{
public:
    void record(const sim::debug::AiTraceEvent& event) override
    {
        ++count;
        last = event;
    }
    size_t count = 0;
    sim::debug::AiTraceEvent last{};
};

TEST_CASE("AiTrace leaves the real room hash unchanged and stays local to its scope")
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));

    WorldSetup setup;
    setup.mode = WorldMode::Battle;
    setup.seed = 31;
    setup.roomId = 2010101;
    setup.aiEnabled = true;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.camp = 2;
    player.level = 1;
    player.slot = 0;
    player.isAi = false;
    setup.players.push_back(player);
    World traced;
    REQUIRE_FALSE(bootstrapBattle(traced, setup).empty());
    RoomTrace sink;
    {
        sim::debug::ScopedAiTrace scope(traced, sink);
        World plain = traced.clone();
        CHECK(plain.aiTraceSink() == nullptr);
        CHECK(traced.hash() == plain.hash());
        for (uint64_t frame = 1; frame <= 120; ++frame)
        {
            FrameInput input;
            input.frame = frame;
            PlayerInput hero;
            hero.slot = 0;
            hero.direction = InputDirection::Right;
            input.players.push_back(hero);
            REQUIRE(plain.tick(input));
            REQUIRE(traced.tick(input));
            if (sink.count > 0)
                break;
        }
        REQUIRE(sink.count > 0);
        CHECK(sink.last.frame == traced.frame());
        CHECK(sink.last.entity.value != 0);
        CHECK(sink.last.treeId > 0);
        CHECK(sink.last.nodeId > 0);
        CHECK(sink.last.branch == -1);
        CHECK(sink.last.status.has_value());
        CHECK(traced.hash() == plain.hash());
    }
    CHECK(traced.aiTraceSink() == nullptr);
}
} // namespace
