#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/AiTreeDef.h"
#include "mugen/sim/World.h"
#include "mugen/sim/ai/AiRules.h"
#include "mugen/sim/ai/BehaviorTree.h"
#include <utility>
#include <vector>

namespace
{
using namespace mugen;
using namespace mugen::sim;
using conf::battle::AiNodeDef;
using conf::battle::AiTreeDef;
using Kind = conf::battle::AiNodeKind;
using Status = ai::BehaviorStatus;

const conf::Config& packedConfig()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    return config;
}

// 复制已发布的树，调整优先级时不改共享配置。
AiTreeDef packedTree()
{
    const auto& tree = packedConfig().getById<AiTreeDef>(1);
    std::string error;
    REQUIRE_MESSAGE(validateAiTree(tree, error), error);
    REQUIRE(tree.nodes.front().children.size() == 8);
    return tree;
}

TEST_CASE("ai packed profiles resolve their configured behavior trees")
{
    const auto& config = packedConfig();
    const auto& profiles = config.table<conf::battle::AiDef>();
    REQUIRE_FALSE(profiles.empty());
    for (const auto& profile : profiles)
    {
        CAPTURE(profile.id);
        CHECK(profile.treeId > 0);
        CHECK(config.find<AiTreeDef>(profile.treeId) != nullptr);
    }
}

// 真实条件求值，记录引擎回调顺序并控制动作返回值。
class TraceContext final : public ai::BehaviorContext
{
public:
    explicit TraceContext(World& world) : m_world(world) {}

    bool canTry(uint8_t branch) const override
    {
        visited.push_back(branch);
        return branch != blocked;
    }
    bool test(const AiNodeDef& node) override
    {
        tested.push_back(node.kind);
        return ai::evaluateCondition(m_world, facts, node);
    }
    void enterAlert() override
    {
        effects.push_back(Kind::EnterAlert);
        facts.alerted = true;
    }
    Status act(const AiNodeDef& node, uint8_t branch) override
    {
        effects.push_back(node.kind);
        actions.push_back(branch);
        return node.kind == Kind::CastWakeSkill ? wakeResult : result;
    }

    ai::AiFacts facts;
    int blocked = -1;
    Status wakeResult = Status::Success;
    Status result = Status::Success;
    mutable std::vector<int> visited;
    std::vector<int> actions;
    std::vector<Kind> effects;
    std::vector<Kind> tested;

private:
    World& m_world;
};

TEST_CASE("ai packed tree chooses the first matching branch at each priority")
{
    const auto graph = packedTree();
    const ai::BehaviorTree tree(graph);
    World world;
    auto check = [&](ai::AiFacts facts, int branch, Kind action) {
        CAPTURE(branch);
        TraceContext ctx(world);
        ctx.facts = facts;
        CHECK(tree.tick(ctx) == Status::Success);
        CHECK(ctx.actions == std::vector<int>{branch});
        CHECK(ctx.visited.size() == static_cast<size_t>(branch + 1));
        if (branch < 2)
            CHECK(ctx.effects == std::vector<Kind>{Kind::EnterAlert, action});
        else
            CHECK(ctx.effects == std::vector<Kind>{action});
        if (branch == 7)
        {
            REQUIRE_FALSE(ctx.tested.empty());
            CHECK(ctx.tested.back() == Kind::Always);
        }
    };
    ai::AiFacts facts;
    facts.provoked = true;
    facts.targetInSight = true;
    check(facts, 0, Kind::CastWakeSkill);
    facts.provoked = false;
    check(facts, 1, Kind::CastWakeSkill);
    facts.targetInSight = false;
    facts.lastAction = ai::AiAction::Patrol;
    check(facts, 2, Kind::CastIdleSkill);
    check({}, 3, Kind::Patrol);
    facts.alerted = true;
    facts.hasTarget = true;
    facts.skillReady = true;
    facts.targetOutsideChase = true;
    check(facts, 4, Kind::CastBestSkill);
    facts.skillReady = false;
    check(facts, 5, Kind::Chase);
    facts.targetOutsideChase = false;
    check(facts, 6, Kind::Wander);
    facts.hasTarget = false;
    check(facts, 7, Kind::Idle);
}

TEST_CASE("ai reordered packed branches use their new priority and stop on running")
{
    auto graph = packedTree();
    auto& order = graph.nodes.front().children;
    std::swap(order[4], order[5]);
    std::string error;
    REQUIRE_MESSAGE(validateAiTree(graph, error), error);
    World world;
    TraceContext ctx(world);
    ctx.facts.alerted = ctx.facts.hasTarget = ctx.facts.skillReady = ctx.facts.targetOutsideChase = true;
    ctx.result = Status::Running;
    CHECK(ai::BehaviorTree(graph).tick(ctx) == Status::Running);
    CHECK(ctx.actions == std::vector<int>{4});
    CHECK(ctx.effects == std::vector<Kind>{Kind::Chase});
    CHECK(ctx.visited == std::vector<int>{0, 1, 2, 3, 4});
}

TEST_CASE("ai failed wake retains alert and checks eligibility again before fallback")
{
    const auto graph = packedTree();
    World world;
    TraceContext ctx(world);
    ctx.facts.provoked = ctx.facts.targetInSight = ctx.facts.hasTarget = ctx.facts.skillReady = true;
    ctx.blocked = 4;
    ctx.wakeResult = Status::Failure;
    ctx.result = Status::Running;
    CHECK(ai::BehaviorTree(graph).tick(ctx) == Status::Running);
    CHECK(ctx.visited == std::vector<int>{0, 1, 2, 3, 4, 5, 6});
    CHECK(ctx.actions == std::vector<int>{0, 6});
    CHECK(ctx.effects == std::vector<Kind>{Kind::EnterAlert, Kind::CastWakeSkill, Kind::Wander});
    for (Kind kind : ctx.tested)
        CHECK(kind != Kind::SkillReady);
}

// 小树的节点下标固定，便于单独破坏一条结构约束。
AiTreeDef nestedTree()
{
    AiTreeDef graph;
    graph.id = 1;
    graph.nodes = {{10, Kind::Selector, {1}}, {20, Kind::Sequence, {2, 6}},
                   {30, Kind::Selector, {3, 4}}, {40, Kind::HpBelowPercent, {}, false, 50},
                   {50, Kind::Sequence, {5}}, {60, Kind::Alerted, {}, true}, {70, Kind::Patrol, {}}};
    return graph;
}

TEST_CASE("ai nested conditions short circuit at the HP boundary and keep the root branch")
{
    const auto graph = nestedTree();
    std::string error;
    REQUIRE_MESSAGE(validateAiTree(graph, error), error);
    const ai::BehaviorTree tree(graph);
    World world;
    TraceContext low(world);
    low.facts.hpPercent = 49;
    CHECK(tree.tick(low) == Status::Success);
    CHECK(low.tested == std::vector<Kind>{Kind::HpBelowPercent});
    TraceContext equal(world);
    equal.facts.hpPercent = 50;
    CHECK(tree.tick(equal) == Status::Success);
    CHECK(equal.visited == std::vector<int>{0});
    CHECK(equal.actions == std::vector<int>{0});
    CHECK(equal.tested == std::vector<Kind>{Kind::HpBelowPercent, Kind::Alerted});
    TraceContext alerted(world);
    alerted.facts.hpPercent = 50;
    alerted.facts.alerted = true;
    CHECK(tree.tick(alerted) == Status::Failure);
    CHECK(alerted.actions.empty());
}

TEST_CASE("ai shared validator rejects malformed behavior graphs before execution")
{
    auto graph = nestedTree();
    auto& nodes = graph.nodes;
    std::string error;
    REQUIRE_MESSAGE(validateAiTree(graph, error), error);
    SUBCASE("empty") { nodes.clear(); }
    SUBCASE("wrong root") { nodes[0].kind = Kind::Sequence; }
    SUBCASE("unknown kind") { nodes[5].kind = static_cast<Kind>(255); }
    SUBCASE("duplicate id") { nodes[5].id = nodes[4].id; }
    SUBCASE("duplicate edge") { nodes[2].children.push_back(3); }
    SUBCASE("missing child") { nodes[2].children.push_back(999); }
    SUBCASE("multiple parents") { nodes[4].children.push_back(3); }
    SUBCASE("cycle") { nodes[4].children.push_back(2); }
    SUBCASE("orphan") { nodes.push_back({80, Kind::Always, {}}); }
    SUBCASE("empty group") { nodes[4].children.clear(); }
    SUBCASE("nested action") { nodes[5].kind = Kind::Idle; }
    SUBCASE("missing action") { nodes[6].kind = Kind::Always; }
    SUBCASE("misplaced alert")
    {
        nodes.push_back({80, Kind::EnterAlert, {}});
        nodes[1].children.insert(nodes[1].children.begin(), 7);
    }
    SUBCASE("chance before another condition")
    {
        nodes.push_back({80, Kind::ChancePercent, {}, false, 50});
        nodes[1].children.insert(nodes[1].children.begin(), 7);
    }
    SUBCASE("nested chance") { nodes[3].kind = Kind::ChancePercent; }
    SUBCASE("invalid percent") { nodes[3].value = 101; }
    SUBCASE("invalid action ordinal")
    {
        nodes[3].kind = Kind::LastActionIs;
        nodes[3].value = 255;
    }
    SUBCASE("condition cooldown") { nodes[3].cooldownMs = 10; }
    SUBCASE("negative cooldown") { nodes[6].cooldownMs = -1; }
    SUBCASE("negated action") { nodes[6].negate = true; }
    SUBCASE("too many nodes")
    {
        while (nodes.size() < 257)
        {
            nodes[4].children.push_back(static_cast<uint16_t>(nodes.size()));
            nodes.push_back({1000 + static_cast<int32_t>(nodes.size()), Kind::Always, {}});
        }
    }
    SUBCASE("too many branches")
    {
        for (int i = 0; i < conf::battle::kMaxAiBranches; ++i)
        {
            nodes[0].children.push_back(static_cast<uint16_t>(nodes.size()));
            nodes.push_back({100 + i, Kind::Sequence, {static_cast<uint16_t>(nodes.size() + 1)}});
            nodes.push_back({200 + i, Kind::Idle, {}});
        }
        REQUIRE(nodes[0].children.size() == 33);
        CHECK_FALSE(validateAiTree(graph, error));
        CHECK(error.find("1 to 32 branches") != std::string::npos);
        return;
    }
    SUBCASE("excessive depth")
    {
        for (int i = 0; i < 16; ++i)
        {
            const auto child = nodes[4].children.front();
            nodes[4].children.front() = static_cast<uint16_t>(nodes.size());
            nodes.push_back({80 + i, Kind::Sequence, {child}});
        }
    }
    CHECK_FALSE(validateAiTree(graph, error));
    CHECK_FALSE(error.empty());
}
}  // namespace
