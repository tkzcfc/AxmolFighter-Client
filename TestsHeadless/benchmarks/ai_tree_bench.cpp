// From TestsHeadless:
// c++ -std=c++20 -O3 -DRUNTIME_IN_AXMOL=0 -I../Source benchmarks/ai_tree_bench.cpp ../Source/mugen/sim/ai/BehaviorTree.cpp -o ai_tree_bench
// ./ai_tree_bench 1000000
// Measures traversal and synthetic callbacks only. No World, targeting, or skill preparation.

#include "mugen/sim/ai/BehaviorTree.h"
#include <charconv>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string_view>

namespace
{
using mugen::conf::battle::AiNodeDef;
using mugen::conf::battle::AiNodeKind;
using mugen::conf::battle::AiTreeDef;
using mugen::sim::ai::BehaviorContext;
using mugen::sim::ai::BehaviorStatus;
using mugen::sim::ai::BehaviorTree;

using mugen::conf::battle::kMaxAiBranches;
static_assert(kMaxAiBranches >= 32);

AiTreeDef makeTree(uint16_t branches)
{
    AiTreeDef tree{1, {}};
    tree.nodes.push_back({1, AiNodeKind::Selector, {}});
    for (uint16_t i = 0; i < branches; ++i)
    {
        const auto sequence = static_cast<uint16_t>(tree.nodes.size());
        const uint16_t condition = sequence + 1;
        const uint16_t action = sequence + 2;
        tree.nodes.front().children.push_back(sequence);
        tree.nodes.push_back({sequence + 1, AiNodeKind::Sequence, {condition, action}});
        tree.nodes.push_back({condition + 1, AiNodeKind::HasTarget, {}});
        tree.nodes.push_back({action + 1, AiNodeKind::CastBestSkill, {}});
    }
    return tree;
}

class BenchContext final : public BehaviorContext
{
public:
    explicit BenchContext(BehaviorStatus actionResult) : m_actionResult(actionResult) {}

    bool canTry(uint8_t) const override { return true; }
    bool test(const AiNodeDef& node) override
    {
        m_checksum += node.id;
        return true;
    }
    void enterAlert() override {}
    BehaviorStatus act(const AiNodeDef& node, uint8_t branch) override
    {
        m_checksum += node.id + branch;
        return m_actionResult;
    }
    uint64_t checksum() const { return m_checksum; }

private:
    BehaviorStatus m_actionResult;
    uint64_t m_checksum = 0;
};

bool measure(uint16_t branches, BehaviorStatus result, uint64_t iterations)
{
    const auto definition = makeTree(branches);
    const BehaviorTree tree(definition);

    const auto run = [&](BenchContext& context, uint64_t count) {
        for (uint64_t i = 0; i < count; ++i)
            tree.tick(context);
    };
    BenchContext warmup(result);
    run(warmup, 1000);
    BenchContext context(result);
    const auto start = std::chrono::steady_clock::now();
    run(context, iterations);
    const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;

    const bool early = result == BehaviorStatus::Success;
    // Priority p contributes condition id 3+3p, action id 4+3p and priority p.
    const uint64_t visits = early ? 1 : branches;
    const uint64_t expected = 7 * visits * (visits + 1) / 2;
    std::cout << branches << " branches (single root) "
              << (early ? "early success" : "full fallthrough") << " iterations=" << iterations << ' '
              << std::fixed << std::setprecision(2) << elapsed.count() / iterations << " ns/decision checksum="
              << context.checksum() << '\n';
    return context.checksum() == iterations * expected;
}
} // namespace

int main(int argc, char** argv)
{
    uint64_t iterations = 1'000'000;
    if (argc > 1)
    {
        const std::string_view arg(argv[1]);
        const auto end = arg.data() + arg.size();
        const auto parsed = std::from_chars(arg.data(), end, iterations);
        if (argc != 2 || parsed.ec != std::errc{} || parsed.ptr != end || iterations == 0)
        {
            std::cerr << "Usage: ai_tree_bench [positive-iteration-count]\n";
            return 2;
        }
    }
    for (uint16_t branches : {8, 32})
        for (auto result : {BehaviorStatus::Failure, BehaviorStatus::Success})
            if (!measure(branches, result, iterations))
            {
                std::cerr << "Unexpected visitation checksum\n";
                return 1;
            }
    return 0;
}
