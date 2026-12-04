#include "BuffTestSupport.h"
#include "doctest.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/core/serialize/BinaryArchive.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "ui/battle/LocalPresentationBatch.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 比较所有反射字段和完整载荷，避免仅核对数量而漏掉身份或内容改写。
void checkIdentical(const std::vector<PresentationEvent>& actual, const std::vector<PresentationEvent>& expected)
{
    ByteBuffer actualBytes;
    ByteBuffer expectedBytes;
    BinaryWriter actualWriter(actualBytes);
    BinaryWriter expectedWriter(expectedBytes);
    REQUIRE(actualWriter.write(actual));
    REQUIRE(expectedWriter.write(expected));
    actualWriter.finish();
    expectedWriter.finish();
    REQUIRE(actualBytes.len() == expectedBytes.len());
    CHECK(std::memcmp(actualBytes.data(), expectedBytes.data(), actualBytes.len()) == 0);
}

// 相邻 tick 重复相同命中，批次必须保留每次发生，不能按实体或载荷合并。
void queueHits(buff_test::Harness& h)
{
    HitEvent hit;
    hit.target  = h.other;
    hit.result  = HitResult::Hit;
    hit.damage  = Fixed::fromInt(12);
    hit.contact = {Fixed::fromInt(10), Fixed::fromInt(20), Fixed::fromInt(5)};
    h.world.ecs().singleton<EventQueue<HitEvent>>().push(hit);
    hit.target   = h.self;
    hit.damage   = Fixed::fromInt(27);
    hit.critical = true;
    h.world.ecs().singleton<EventQueue<HitEvent>>().push(hit);
}

// 用生产引导入口建立帧零世界，独立于批次 helper 的生命周期。
World makeBootstrapWorld()
{
    buff_test::loadAssets();
    auto& avatars = *AvatarAssetCache::getInstance();
    if (!avatars.isLoaded())
        REQUIRE(avatars.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.roomId    = 2010101;
    setup.aiEnabled = false;
    setup.players.push_back(loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman)));
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    REQUIRE(view::worldFrame(world) == 0);
    return world;
}

// 帧零事件夹具通过现有 ECS seam 注入，不要求引导恰好产生某种表现载荷。
void seedBootstrapEvent(World& world, const char* text)
{
    auto& source = world.ecs().singleton<PresentationEvents>();
    source.events.push_back(
        PresentationEvent{0, view::playerEntity(world, 0), source.events.size(), source.nextSeq++, Tips{text}});
}
}  // namespace

TEST_CASE("LocalPresentationBatch preserves complete ordered events across 1 2 and 4 ticks")
{
    int ticks = 1;
    SUBCASE("one tick") { ticks = 1; }
    SUBCASE("two ticks") { ticks = 2; }
    SUBCASE("four ticks") { ticks = 4; }

    buff_test::Harness h;
    gameui::LocalPresentationBatch batch;
    std::vector<PresentationEvent> expected;
    for (int i = 0; i < ticks; ++i)
    {
        queueHits(h);
        h.tickWorld();
        const auto& current = view::worldEvents(h.world);
        REQUIRE_FALSE(current.empty());
        for (size_t ordinal = 0; ordinal < current.size(); ++ordinal)
        {
            CHECK(current[ordinal].frame == static_cast<uint64_t>(i + 1));
            CHECK(current[ordinal].ordinal == ordinal);
        }
        expected.insert(expected.end(), current.begin(), current.end());
        const auto hashBefore = h.world.hash();
        batch.collect(h.world);
        CHECK(h.world.hash() == hashBefore);
    }

    checkIdentical(batch.events(), expected);
    CHECK(batch.events().front().frame == 1);
    CHECK(batch.events().back().frame == static_cast<uint64_t>(ticks));
    for (size_t i = 1; i < batch.events().size(); ++i)
        CHECK(batch.events()[i].seq == batch.events()[i - 1].seq + 1);
    CHECK(std::count_if(batch.events().begin(), batch.events().end(), [&](const auto& event) {
        return event.entity == h.other && std::holds_alternative<HurtNumber>(event.payload);
    }) == ticks);
    CHECK(std::count_if(batch.events().begin(), batch.events().end(), [&](const auto& event) {
        return event.entity == h.self && std::holds_alternative<HurtNumber>(event.payload);
    }) == ticks);
    // 世界仅保留最后一 tick；早 tick 的事件已由 mode 的批次独立持有。
    CHECK(std::all_of(view::worldEvents(h.world).begin(), view::worldEvents(h.world).end(), [&](const auto& event) {
        return event.frame == static_cast<uint64_t>(ticks);
    }));
}

TEST_CASE("LocalPresentationBatch delivers once and zero tick renders stay empty")
{
    buff_test::Harness h;
    gameui::LocalPresentationBatch batch;
    queueHits(h);
    h.tickWorld();
    batch.collect(h.world);
    const auto source = view::worldEvents(h.world);
    REQUIRE_FALSE(batch.events().empty());
    const auto delivered = batch.events();
    batch.clear();
    checkIdentical(delivered, source);

    for (int render = 0; render < 3; ++render)
    {
        CHECK(batch.events().empty());
        batch.clear();
        checkIdentical(view::worldEvents(h.world), source);
    }

    queueHits(h);
    h.tickWorld();
    batch.collect(h.world);
    checkIdentical(batch.events(), view::worldEvents(h.world));
    REQUIRE_FALSE(batch.events().empty());
    CHECK(batch.events().front().frame == 2);
    CHECK(batch.events().front().seq > delivered.back().seq);
}

TEST_CASE("LocalPresentationBatch keeps bootstrap events before the first tick and clears across reinit")
{
    World world = makeBootstrapWorld();
    gameui::LocalPresentationBatch batch;
    seedBootstrapEvent(world, "Initial bootstrap");
    const auto bootstrapEvents = view::worldEvents(world);
    batch.collect(world);
    checkIdentical(batch.events(), bootstrapEvents);

    SUBCASE("bootstrap with zero ticks is delivered once")
    {
        const auto delivered = batch.events();
        batch.clear();
        checkIdentical(delivered, bootstrapEvents);
        CHECK(batch.events().empty());
        checkIdentical(view::worldEvents(world), bootstrapEvents);
    }
    SUBCASE("bootstrap survives the first catch up ticks")
    {
        auto expected = bootstrapEvents;
        for (int i = 0; i < 4; ++i)
        {
            FrameInput input;
            input.frame = view::worldFrame(world) + 1;
            world.tick(input);
            const auto& current = view::worldEvents(world);
            expected.insert(expected.end(), current.begin(), current.end());
            batch.collect(world);
        }
        checkIdentical(batch.events(), expected);
        CHECK(batch.events().front().frame == 0);
        CHECK(std::none_of(view::worldEvents(world).begin(), view::worldEvents(world).end(), [](const auto& event) {
            return event.frame == 0;
        }));
    }

    // 退出时允许丢弃未交付批次；重新引导后即使帧号和 seq 重启也照常收集。
    batch.clear();
    CHECK(batch.events().empty());
    world = makeBootstrapWorld();
    seedBootstrapEvent(world, "Reinitialized bootstrap");
    batch.clear();
    batch.collect(world);
    checkIdentical(batch.events(), view::worldEvents(world));
    REQUIRE_FALSE(batch.events().empty());
    CHECK(batch.events().front().frame == 0);
    CHECK(batch.events().front().seq == 0);
    CHECK(std::get<Tips>(batch.events().front().payload).text == "Reinitialized bootstrap");
}
