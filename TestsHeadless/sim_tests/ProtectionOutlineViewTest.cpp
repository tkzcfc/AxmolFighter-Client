#include "doctest.h"
#include "BuffTestSupport.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/view/WorldView.h"

#include <algorithm>
#include <cstring>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 正式准入仍执行区域规则；7 是白框源数据明确允许的战斗类型。
World protectionWorld(int32_t fightType = 7)
{
    buff_test::loadAssets();
    WorldSetup setup;
    setup.fightType = fightType;
    setup.aiEnabled = false;
    World world;
    REQUIRE(world.init(setup));
    return world;
}

// 身体使用真实 Buff 解释器所需的最小角色组件。
Entity protectionActor(World& world)
{
    return buff_test::spawnActor(world, 1, 2, 4);
}

// 独立来源夹具只规定已降成类型的描边操作，不绕过准入或门闩。
BuffDef outlineBuff(VisualKind kind, bool zoom = false)
{
    BuffDef def = buff_test::makeBuff(buff_test::nextBuffId());
    def.admission.subType = -1;
    def.admission.maxStacks = 1;
    def.presentation.spineStep = {1, 0, 0, zoom ? 1 : 0};
    BuffOp op;
    op.kind = BuffOpKind::Visual;
    op.visual = kind;
    def.persistent.push_back(op);
    return def;
}

// 抛弃历史队列后，查询仍必须恢复当前门闩事实。
void clearDiagnostics(World& world)
{
    world.ecs().singleton<PresentationEvents>().events.clear();
    world.ecs().singleton<EventQueue<CueEvent>>().clear();
}

// 完整世界字节、哈希和随机流验证查询没有副作用。
void checkPurity(const World& world, Entity entity)
{
    ByteBuffer before;
    world.serialize(before);
    const auto hash = world.hash();
    const auto rng = hashCanonical(world.ecs().singleton<RngState>());
    const auto expected = view::readProtectionOutline(world, entity);
    for (int i = 0; i < 4; ++i)
        CHECK(view::readProtectionOutline(world, entity) == expected);
    ByteBuffer after;
    world.serialize(after);
    REQUIRE_EQ(before.len(), after.len());
    CHECK(std::memcmp(before.data(), after.data(), before.len()) == 0);
    CHECK_EQ(world.hash(), hash);
    CHECK_EQ(hashCanonical(world.ecs().singleton<RngState>()), rng);
}
}  // namespace

TEST_CASE("ProtectionOutlineView real white frame obeys authored fight type admission")
{
    for (const int32_t fightType : {0, 7, 25, 8, 32, 35})
    {
        CAPTURE(fightType);
        World world = protectionWorld(fightType);
        const Entity entity = protectionActor(world);
        buff::rules::admit(world, entity, 159);
        clearDiagnostics(world);
        const auto outline = view::readProtectionOutline(world, entity);
        CHECK(outline.kind == (fightType == 0 ? ProtectionOutlineKind::None : ProtectionOutlineKind::WhiteFrame));
        if (fightType != 0)
        {
            CHECK_EQ(outline.buffId, 159);
            CHECK_FALSE(outline.openingZoom);
            REQUIRE_EQ(outline.sourceSerials.size(), 1U);
            CHECK_EQ(outline.sourceSerials.front(), outline.serial);
        }
        checkPurity(world, entity);
    }
}

TEST_CASE("ProtectionOutlineView keeps overlapping armor until the last acquired outline source leaves")
{
    World world = protectionWorld();
    const Entity entity = protectionActor(world);
    buff_test::BuffDefGuard defs;
    const auto first = defs.add(outlineBuff(VisualKind::SuperArmorOutline, true));
    const auto second = defs.add(outlineBuff(VisualKind::SuperArmorOutline));
    buff::rules::admit(world, entity, first);
    buff::rules::admit(world, entity, second);
    clearDiagnostics(world);
    const auto both = view::readProtectionOutline(world, entity);
    CHECK(both.kind == ProtectionOutlineKind::SuperArmor);
    CHECK_EQ(both.buffId, first);
    CHECK(both.openingZoom);
    REQUIRE_EQ(both.sourceSerials.size(), 2U);
    buff::rules::remove(world, entity, first);
    clearDiagnostics(world);
    const auto remaining = view::readProtectionOutline(world, entity);
    CHECK(remaining.kind == ProtectionOutlineKind::SuperArmor);
    CHECK_EQ(remaining.buffId, second);
    REQUIRE_EQ(remaining.sourceSerials.size(), 1U);
    CHECK_EQ(remaining.serial, both.sourceSerials.back());
    CHECK_FALSE(remaining.openingZoom);
    buff::rules::remove(world, entity, second);
    CHECK(view::readProtectionOutline(world, entity).kind == ProtectionOutlineKind::None);
    checkPurity(world, entity);
}

TEST_CASE("ProtectionOutlineView first surviving source owns white versus armor overlap")
{
    for (const bool whiteFirst : {false, true})
    {
        CAPTURE(whiteFirst);
        World world = protectionWorld();
        const Entity entity = protectionActor(world);
        buff_test::BuffDefGuard defs;
        const auto armor = defs.add(outlineBuff(VisualKind::SuperArmorOutline));
        const int32_t first = whiteFirst ? 159 : armor;
        const int32_t last = whiteFirst ? armor : 159;
        buff::rules::admit(world, entity, first);
        buff::rules::admit(world, entity, last);
        clearDiagnostics(world);
        CHECK_EQ(view::readProtectionOutline(world, entity).buffId, first);
        buff::rules::remove(world, entity, first);
        // 白框退出也不能把仍然有效的霸体描边隐藏。
        CHECK_EQ(view::readProtectionOutline(world, entity).buffId, last);
        checkPurity(world, entity);
    }
}

TEST_CASE("ProtectionOutlineView ignores unacquired removing noop and nonvisual protection")
{
    World world = protectionWorld();
    const Entity entity = protectionActor(world);
    buff_test::BuffDefGuard defs;
    auto delayed = outlineBuff(VisualKind::SuperArmorOutline);
    delayed.lifecycle.executeType = 3;
    delayed.activation.beginOn = TriggerPoint::AfterCrazy;
    delayed.activation.latchOn = static_cast<int32_t>(BuffHook::Begin);
    const auto delayedId = defs.add(delayed);
    buff::rules::admit(world, entity, delayedId);
    CHECK(view::readProtectionOutline(world, entity).kind == ProtectionOutlineKind::None);
    buff::rules::fire(world, entity, TriggerPoint::AfterCrazy);
    CHECK(view::readProtectionOutline(world, entity).kind == ProtectionOutlineKind::SuperArmor);
    auto* instance = buff_test::findBuff(world, entity, delayedId);
    REQUIRE(instance);
    instance->removing = true;
    CHECK(view::readProtectionOutline(world, entity).kind == ProtectionOutlineKind::None);

    auto flagOnly = buff_test::makeBuff(buff_test::nextBuffId());
    flagOnly.persistent.push_back(buff_test::flagOp(BuffFlag::SuperArmor));
    const auto flagId = defs.add(flagOnly);
    buff::rules::admit(world, entity, flagId);
    CHECK(buff_test::hasFlag(world, entity, ExtraState::SuperArmor));
    CHECK(view::readProtectionOutline(world, entity).kind == ProtectionOutlineKind::None);

    auto noop = outlineBuff(VisualKind::SuperArmorOutline);
    noop.persistent.front().effect = OpEffect::NoopArtifact;
    const auto noopId = defs.add(noop);
    buff::rules::admit(world, entity, noopId);
    CHECK(view::readProtectionOutline(world, entity).kind == ProtectionOutlineKind::None);
    checkPurity(world, entity);
}

TEST_CASE("ProtectionOutlineView snapshot and clone restore facts with no event history")
{
    World world = protectionWorld();
    const Entity entity = protectionActor(world);
    buff::rules::admit(world, entity, 159);
    clearDiagnostics(world);
    const auto expected = view::readProtectionOutline(world, entity);
    REQUIRE(expected.kind == ProtectionOutlineKind::WhiteFrame);
    ByteBuffer snapshot;
    world.serialize(snapshot);
    World clone = world.clone();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    CHECK(view::readProtectionOutline(clone, entity) == expected);
    CHECK(view::readProtectionOutline(restored, entity) == expected);
    buff::rules::remove(world, entity, 159);
    CHECK(view::readProtectionOutline(world, entity).kind == ProtectionOutlineKind::None);
    // 前一次恢复已消费读游标；复用同一份快照必须回到开头。
    snapshot.resetPosition();
    REQUIRE(world.deserialize(snapshot));
    CHECK(view::readProtectionOutline(world, entity) == expected);
    checkPurity(world, entity);

    world.ecs().add(entity, InactiveComponent{});
    CHECK(view::readProtectionOutline(world, entity).kind == ProtectionOutlineKind::None);
    CHECK(view::readProtectionOutline(world, Entity{}).kind == ProtectionOutlineKind::None);
    checkPurity(world, entity);
}
