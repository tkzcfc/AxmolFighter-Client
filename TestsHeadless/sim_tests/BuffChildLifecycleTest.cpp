#include "BuffTestSupport.h"
#include "mugen/sim/role/RoleFsmRules.h"

#include <cstring>

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 合成行均显式选择有效目标；单层默认值与叠层测试分开。
BuffDef childDef(int32_t target, int32_t maxStacks = 1)
{
    auto def = makeBuff(nextBuffId());
    def.admission.target = target;
    def.admission.maxStacks = maxStacks;
    return def;
}

// 同一入口只发一次 Begin；Apply 为瞬时分派，Kids 才拥有配置的释放钩子。
BuffDef hookParent(int32_t childId, bool apply = false, BuffHook release = BuffHook::Exit)
{
    auto def = childDef(1);
    def.lifecycle.executeType = 3;
    def.activation.beginOn = TriggerPoint::AfterHit;
    def.activation.endOn = TriggerPoint::AfterToBeHit;
    def.activation.latchOn = static_cast<int32_t>(BuffHook::Begin);
    def.activation.releaseOn = static_cast<int32_t>(release);
    BuffOp op;
    op.kind = apply ? BuffOpKind::Apply : BuffOpKind::Kids;
    op.to = ApplyTo::ByChildTarget;
    op.ids = {childId};
    if (apply)
        def.onBegin.push_back(op);
    else
        def.persistent.push_back(op);
    return def;
}

// 施加者与持有者分离，只经过公开准入入口。
void admitFrom(World& world, Entity holder, int32_t id, Entity applicator)
{
    BuffContext context;
    context.applicator = applicator;
    buff::rules::admit(world, holder, id, context);
}

// 事件目标来自公开钩子，不写实例的事件历史。
void fireAt(World& world, Entity holder, TriggerPoint point, Entity target = {})
{
    BuffContext context;
    context.target = target;
    buff::rules::fire(world, holder, point, context);
}

// 跨修改只保留值副本；缺失实例以测试断言终止当前分支。
BuffInstance instance(World& world, Entity holder, int32_t id)
{
    REQUIRE(world.ecs().alive(holder));
    const auto* found = findBuff(world, holder, id);
    REQUIRE(found != nullptr);
    return *found;
}

// 记录实际池中的实例数，区分同规则合并与独立副本。
int32_t instances(const World& world, Entity holder, int32_t id)
{
    REQUIRE(world.ecs().alive(holder));
    int32_t count = 0;
    for (const auto& inst : world.ecs().get<BuffListComponent>(holder).instances)
        if (inst.id == id && !inst.removing)
            ++count;
    return count;
}

// 删除触发的独立事实是怒气增量；不计数帧末会清空的队列。
int32_t observeRemovals(Harness& h, Entity holder)
{
    auto observer = childDef(1);
    observer.lifecycle.executeType = 3;
    observer.activation.beginOn = TriggerPoint::RemoveBuff;
    observer.activation.latchOn = 0;
    observer.onBegin.push_back(resourceOp(ResourceId::Anger, constVal("1"_fx)));
    const int32_t id = h.add(observer);
    h.admitTo(holder, id);
    REQUIRE(buff::rules::hasBuff(h.world, holder, id));
    return id;
}

// 配置行2的零阈值绕开非零计时修复，只观察状态触发后的清理。
void requireConfiguredStateCleanup()
{
    const auto def = conf::Config::instance().get<BuffDef>(2);
    REQUIRE(def.status == LowerStatus::Lowered);
    REQUIRE(def.admission.ruleId == 500);
    REQUIRE(def.activation.latchOn == 0);
    REQUIRE(def.watch.size() == 1);
    REQUIRE(def.watch.front().kind == BuffOpKind::StateTimer);
    REQUIRE(def.watch.front().state == StateKind::GetUp);
    REQUIRE(def.watch.front().value.a == Fixed{});
    REQUIRE(def.watch.front().ids == std::vector<int32_t>{202});
    REQUIRE(conf::Config::instance().get<BuffDef>(202).admission.target == 1);
}

// 完整帧保留可序列化效果，原始事实队列的生命周期不影响断言。
void tick(World& world)
{
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}
}  // namespace

TEST_CASE("buff child lifecycle: only accepted hooks update sticky nonnil event target")
{
    Harness h;
    const Entity supplier = spawnActor(h.world, 1, 2, 4);
    auto parent = childDef(1);
    parent.lifecycle.executeType = 3;
    parent.admission.binding = 1;
    parent.activation.beginOn = TriggerPoint::AfterHit;
    parent.activation.endOn = TriggerPoint::AfterToBeHit;
    parent.onBegin.push_back(resourceOp(ResourceId::Anger, constVal("1"_fx)));
    parent.onEnd.push_back(resourceOp(ResourceId::Anger, constVal("10"_fx)));
    const int32_t id = h.add(parent);
    BuffContext admission;
    admission.applicator = supplier;
    admission.boundSkill = 77;
    admission.target = supplier;
    h.admit(id, admission);
    CHECK(instance(h.world, h.self, id).eventTarget == Entity{});

    BuffContext begin;
    begin.target = h.other;
    begin.skillId = 77;
    h.fire(TriggerPoint::AfterHit, begin);
    CHECK(instance(h.world, h.self, id).eventTarget == h.other);
    CHECK(instance(h.world, h.self, id).applicator == supplier);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "1"_fx);

    // 技能绑定不符的 End 被拒绝，不能改变历史或执行结束效果。
    BuffContext rejected;
    rejected.target = supplier;
    rejected.skillId = 78;
    h.fire(TriggerPoint::AfterToBeHit, rejected);
    CHECK(instance(h.world, h.self, id).eventTarget == h.other);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "1"_fx);

    BuffContext end;
    end.skillId = 77;
    h.fire(TriggerPoint::AfterToBeHit, end);
    CHECK(instance(h.world, h.self, id).eventTarget == h.other);
    CHECK(h.world.ecs().get<AngerComponent>(h.self).value == "11"_fx);
}

TEST_CASE("buff child lifecycle: Kids and Apply use child self and selected target definitions")
{
    const auto exercise = [](bool apply) {
        int32_t selector = 1;
        bool selfTag = false;
        bool nilTag = false;
        bool friendlyTag = false;
        bool deadTag = false;
        bool deadHolder = false;
        bool expectedSelf = false;
        bool expectedEnemy = false;
        bool expectedFriend = false;
        SUBCASE("target1 is unconditional self with an enemy tag") { expectedSelf = true; }
        SUBCASE("target1 is unconditional self with nil tag") { nilTag = expectedSelf = true; }
        SUBCASE("synthetic target8 requires the holder tag")
        {
            selector = 8;
            selfTag = expectedSelf = true;
        }
        SUBCASE("synthetic target8 rejects another tag") { selector = 8; }
        SUBCASE("synthetic target8 rejects nil tag")
        {
            selector = 8;
            nilTag = true;
        }
        SUBCASE("target2 selects only the tagged enemy")
        {
            selector = 2;
            expectedEnemy = true;
        }
        SUBCASE("target2 rejects a friendly tag")
        {
            selector = 2;
            friendlyTag = true;
        }
        SUBCASE("target2 rejects nil tag")
        {
            selector = 2;
            nilTag = true;
        }
        SUBCASE("target2 rejects a dead enemy")
        {
            selector = 2;
            deadTag = true;
        }
        SUBCASE("synthetic target3 selects only the tagged teammate")
        {
            selector = 3;
            friendlyTag = expectedFriend = true;
        }
        SUBCASE("synthetic target3 rejects an enemy tag") { selector = 3; }
        SUBCASE("synthetic target3 rejects nil tag")
        {
            selector = 3;
            nilTag = true;
        }
        SUBCASE("synthetic target3 rejects a dead teammate")
        {
            selector = 3;
            friendlyTag = deadTag = true;
        }
        SUBCASE("target1 still cleans up on a dead holder") { deadHolder = expectedSelf = true; }
        SUBCASE("synthetic target8 still cleans up on a dead holder")
        {
            selector = 8;
            selfTag = deadHolder = expectedSelf = true;
        }

        Harness h;
        const Entity teammate = spawnActor(h.world, 1, 2, 4);
        const Entity supplier = spawnActor(h.world, 4, 4, 2);
        auto child = childDef(selector);
        child.admission.addType = 1;
        const int32_t childId = h.add(child);
        auto parent = hookParent(childId, apply);
        parent.admission.addType = 1;
        const int32_t parentId = h.add(parent);
        admitFrom(h.world, h.self, parentId, supplier);
        Entity target = selfTag ? h.self : friendlyTag ? teammate : h.other;
        if (nilTag)
            target = {};
        if (deadTag)
            h.world.ecs().get<HealthComponent>(target).dead = true;
        if (deadHolder)
            h.world.ecs().get<HealthComponent>(h.self).dead = true;
        fireAt(h.world, h.self, TriggerPoint::AfterHit, target);
        CHECK(buff::rules::hasBuff(h.world, h.self, childId) == expectedSelf);
        CHECK(buff::rules::hasBuff(h.world, h.other, childId) == expectedEnemy);
        CHECK(buff::rules::hasBuff(h.world, teammate, childId) == expectedFriend);
        CHECK_FALSE(buff::rules::hasBuff(h.world, supplier, childId));
        const Entity expected = expectedSelf ? h.self : expectedEnemy ? h.other : expectedFriend ? teammate : Entity{};
        if (expected.value != 0)
        {
            const auto received = instance(h.world, expected, childId);
            CHECK(received.applicator == h.self);
            CHECK(received.eventTarget == Entity{});
        }
        if (!apply && deadHolder)
        {
            h.remove(parentId);
            CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, childId));
        }
    };
    SUBCASE("Kids") { exercise(false); }
    SUBCASE("Apply ByChildTarget") { exercise(true); }
}

TEST_CASE("buff child lifecycle: team and hostile list selectors exclude dead list members")
{
    const auto exercise = [](bool apply) {
        int32_t selector = 4;
        SUBCASE("team list target4") {}
        SUBCASE("hostile list target5") { selector = 5; }
        Harness h;
        const Entity teammate = spawnActor(h.world, 1, 2, 4);
        const Entity supplier = spawnActor(h.world, 4, 4, 2);
        const Entity deadTeammate = spawnActor(h.world, 1, 2, 4);
        const Entity deadEnemy = spawnActor(h.world, 4, 4, 2);
        h.world.ecs().get<HealthComponent>(deadTeammate).dead = true;
        h.world.ecs().get<HealthComponent>(deadEnemy).dead = true;
        auto child = childDef(selector);
        child.admission.addType = 1;
        const int32_t childId = h.add(child);
        const int32_t parentId = h.add(hookParent(childId, apply));
        admitFrom(h.world, h.self, parentId, supplier);
        fireAt(h.world, h.self, TriggerPoint::AfterHit);
        CHECK(buff::rules::hasBuff(h.world, h.self, childId) == (selector == 4));
        CHECK(buff::rules::hasBuff(h.world, teammate, childId) == (selector == 4));
        CHECK(buff::rules::hasBuff(h.world, h.other, childId) == (selector == 5));
        CHECK(buff::rules::hasBuff(h.world, supplier, childId) == (selector == 5));
        CHECK_FALSE(buff::rules::hasBuff(h.world, deadTeammate, childId));
        CHECK_FALSE(buff::rules::hasBuff(h.world, deadEnemy, childId));
        const Entity selected = selector == 4 ? teammate : h.other;
        CHECK(instance(h.world, selected, childId).applicator == h.self);
    };
    SUBCASE("Kids") { exercise(false); }
    SUBCASE("Apply ByChildTarget") { exercise(true); }
}

TEST_CASE("buff child lifecycle: explicit ApplyToApplicator keeps its existing target control")
{
    Harness h;
    const Entity supplier = spawnActor(h.world, 1, 2, 4);
    const int32_t childId = h.add(childDef(2));
    auto parent = childDef(1);
    parent.lifecycle.executeType = 3;
    parent.activation.beginOn = TriggerPoint::AfterHit;
    BuffOp apply;
    apply.kind = BuffOpKind::Apply;
    apply.to = ApplyTo::Applicator;
    apply.ids = {childId};
    parent.onBegin.push_back(apply);
    const int32_t parentId = h.add(parent);
    admitFrom(h.world, h.self, parentId, supplier);
    fireAt(h.world, h.self, TriggerPoint::AfterHit, h.other);
    CHECK(buff::rules::hasBuff(h.world, supplier, childId));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, childId));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, childId));
}

TEST_CASE("buff child lifecycle: one Begin A then End retargets cleanup and preserves source orphans")
{
    bool endAtB = false;
    bool exitCleanup = false;
    SUBCASE("nil End cleans A at End") {}
    SUBCASE("End B cleans B at End and leaves A") { endAtB = true; }
    SUBCASE("nil End retains A until Exit cleanup") { exitCleanup = true; }
    SUBCASE("End B retains B until Exit cleanup and leaves A") { endAtB = exitCleanup = true; }
    Harness h;
    const Entity targetB = spawnActor(h.world, 4, 4, 2);
    const int32_t childId = h.add(childDef(2));
    const int32_t parentId = h.add(hookParent(childId, false, exitCleanup ? BuffHook::Exit : BuffHook::End));
    h.admit(parentId);
    fireAt(h.world, h.self, TriggerPoint::AfterHit, h.other);
    REQUIRE(buff::rules::hasBuff(h.world, h.other, childId));
    // B 的孩子由公开准入建立，绝不把第二次 Begin 调度作为本片证据。
    admitFrom(h.world, targetB, childId, h.self);
    REQUIRE(buff::rules::hasBuff(h.world, targetB, childId));
    fireAt(h.world, h.self, TriggerPoint::AfterToBeHit, endAtB ? targetB : Entity{});
    CHECK(instance(h.world, h.self, parentId).eventTarget == (endAtB ? targetB : h.other));
    if (exitCleanup)
    {
        REQUIRE(buff::rules::hasBuff(h.world, h.other, childId));
        REQUIRE(buff::rules::hasBuff(h.world, targetB, childId));
        h.remove(parentId);
    }
    else
        CHECK(buff::rules::hasBuff(h.world, h.self, parentId));
    CHECK(buff::rules::hasBuff(h.world, h.other, childId) == endAtB);
    CHECK(buff::rules::hasBuff(h.world, targetB, childId) == !endAtB);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, childId));
}

TEST_CASE("buff child lifecycle: one-stack child shared by two parents has no reference count")
{
    Harness h;
    auto child = childDef(2);
    child.admission.resetType = 1;
    child.persistent.push_back(flagOp(BuffFlag::Stealth));
    const int32_t childId = h.add(child);
    const int32_t first = h.add(hookParent(childId));
    const int32_t second = h.add(hookParent(childId));
    h.admit(first);
    h.admit(second);
    fireAt(h.world, h.self, TriggerPoint::AfterHit, h.other);
    REQUIRE(instances(h.world, h.other, childId) == 1);
    CHECK(instance(h.world, h.other, childId).stacks == 1);
    CHECK(hasFlag(h.world, h.other, ExtraState::Stealth));
    h.remove(first);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, childId));
    CHECK_FALSE(hasFlag(h.world, h.other, ExtraState::Stealth));
    REQUIRE(buff::rules::hasBuff(h.world, h.self, second));
    h.remove(second);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, childId));
}

TEST_CASE("buff child lifecycle: child cleanup removes one layer or all and fires one removal hook per match")
{
    bool allStacks = false;
    SUBCASE("two layers lose one then the last layer") {}
    SUBCASE("removeRepeatAll clears both layers in the first match") { allStacks = true; }
    Harness h;
    const int32_t observer = observeRemovals(h, h.other);
    auto child = childDef(2, 2);
    child.admission.resetType = 4;
    child.admission.removeAllStacks = allStacks;
    child.persistent.push_back(flagOp(BuffFlag::Stealth));
    const int32_t childId = h.add(child);
    const int32_t first = h.add(hookParent(childId));
    const int32_t second = h.add(hookParent(childId));
    // 预先证明目标池确实有两层，避免错误目标上的空池让清理断言空过。
    admitFrom(h.world, h.other, childId, h.self);
    admitFrom(h.world, h.other, childId, h.self);
    REQUIRE(instance(h.world, h.other, childId).stacks == 2);
    h.admit(first);
    h.admit(second);
    fireAt(h.world, h.self, TriggerPoint::AfterHit, h.other);
    REQUIRE(instance(h.world, h.other, childId).stacks == 2);
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == Fixed{});
    h.remove(first);
    CHECK(stackOf(h.world, h.other, childId) == (allStacks ? 0 : 1));
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == "1"_fx);
    CHECK(hasFlag(h.world, h.other, ExtraState::Stealth) == !allStacks);
    h.tickWorld();
    REQUIRE(buff::rules::hasBuff(h.world, h.other, observer));
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == "1"_fx);
    h.remove(second);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, childId));
    CHECK_FALSE(hasFlag(h.world, h.other, ExtraState::Stealth));
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == (allStacks ? "1"_fx : "2"_fx));
    h.remove(second);
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == (allStacks ? "1"_fx : "2"_fx));
}

TEST_CASE("buff child lifecycle: public remove retains its destroy-all contract")
{
    Harness h;
    auto child = childDef(1, 2);
    child.admission.resetType = 4;
    child.admission.removeAllStacks = false;
    const int32_t id = h.add(child);
    h.admit(id);
    h.admit(id);
    REQUIRE(instance(h.world, h.self, id).stacks == 2);
    h.remove(id);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, id));
}

TEST_CASE("buff child lifecycle: Applicator LoopCheck and Applicator3 keep distinct Exit behavior")
{
    Harness h;
    SUBCASE("synthetic Applicator removes at End while parent survives")
    {
        const int32_t childId = h.add(childDef(1));
        const int32_t parentId = h.add(hookParent(childId, false, BuffHook::End));
        h.admit(parentId);
        fireAt(h.world, h.self, TriggerPoint::AfterHit, h.other);
        REQUIRE(buff::rules::hasBuff(h.world, h.self, childId));
        fireAt(h.world, h.self, TriggerPoint::AfterToBeHit);
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, childId));
        CHECK(buff::rules::hasBuff(h.world, h.self, parentId));
    }
    SUBCASE("synthetic Applicator Exit retains its child")
    {
        const int32_t childId = h.add(childDef(1));
        const int32_t parentId = h.add(hookParent(childId, false, BuffHook::End));
        h.admit(parentId);
        fireAt(h.world, h.self, TriggerPoint::AfterHit, h.other);
        REQUIRE(buff::rules::hasBuff(h.world, h.self, childId));
        h.remove(parentId);
        CHECK(buff::rules::hasBuff(h.world, h.self, childId));
    }
    SUBCASE("configured-only Applicator3 100825 removes its children at Exit")
    {
        const auto parent = conf::Config::instance().get<BuffDef>(100825);
        REQUIRE(parent.admission.ruleId == 102);
        REQUIRE_FALSE(parent.persistent.empty());
        REQUIRE(parent.persistent.front().kind == BuffOpKind::Kids);
        const auto children = parent.persistent.front().ids;
        REQUIRE_FALSE(children.empty());
        for (const int32_t id : children)
        {
            REQUIRE(conf::Config::instance().get<BuffDef>(id).admission.target == 1);
            h.admit(id);
            REQUIRE(buff::rules::hasBuff(h.world, h.self, id));
        }
        h.admit(parent.id);
        REQUIRE(buff::rules::hasBuff(h.world, h.self, parent.id));
        for (const int32_t id : children)
            REQUIRE(buff::rules::hasBuff(h.world, h.self, id));
        h.remove(parent.id);
        for (const int32_t id : children)
            CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, id));
    }
    SUBCASE("configured-only LoopCheck 100830 retains a preexisting child at Exit")
    {
        const auto parent = conf::Config::instance().get<BuffDef>(100830);
        REQUIRE(parent.admission.ruleId == 7002);
        REQUIRE_FALSE(parent.watch.empty());
        REQUIRE(parent.watch.front().kind == BuffOpKind::Watch);
        REQUIRE_FALSE(parent.watch.front().ids.empty());
        const int32_t childId = parent.watch.front().ids.front();
        REQUIRE(conf::Config::instance().get<BuffDef>(childId).admission.target == 1);
        // 只隔离 Exit，无需改变 Watch 极性、门控或调度。
        h.admit(childId);
        h.admit(parent.id);
        REQUIRE(buff::rules::hasBuff(h.world, h.self, childId));
        REQUIRE(buff::rules::hasBuff(h.world, h.self, parent.id));
        h.remove(parent.id);
        CHECK(buff::rules::hasBuff(h.world, h.self, childId));
    }
}

TEST_CASE("buff child lifecycle: configured AddByState cleanup remembers firing after the state was left")
{
    bool fired = true;
    bool leftState = false;
    SUBCASE("fired GetUp child is cleaned on parent removal") {}
    SUBCASE("never-fired parent retains an unrelated preexisting child") { fired = false; }
    SUBCASE("fired then left GetUp still cleans its child") { leftState = true; }
    Harness h;
    requireConfiguredStateCleanup();
    if (!fired)
    {
        h.admit(202);
        REQUIRE(buff::rules::hasBuff(h.world, h.self, 202));
    }
    h.admit(2);
    REQUIRE(buff::rules::hasBuff(h.world, h.self, 2));
    if (fired)
    {
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, 202));
        role::rules::transition(h.world, h.self, h.world.ecs().get<RoleStateComponent>(h.self), RoleStateId::GetUp);
        h.tickBuff();
        REQUIRE(buff::rules::hasBuff(h.world, h.self, 202));
        REQUIRE(hasFlag(h.world, h.self, ExtraState::Invincible));
        if (leftState)
        {
            role::rules::transition(h.world, h.self, h.world.ecs().get<RoleStateComponent>(h.self), RoleStateId::Idle);
            h.tickBuff();
            REQUIRE(buff::rules::hasBuff(h.world, h.self, 202));
            CHECK(h.world.ecs().get<RoleStateComponent>(h.self).state == RoleStateId::Idle);
        }
    }
    h.remove(2);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, 2));
    CHECK(buff::rules::hasBuff(h.world, h.self, 202) == !fired);
    CHECK(hasFlag(h.world, h.self, ExtraState::Invincible) == !fired);
}

TEST_CASE("buff child lifecycle: losing one parent layer runs descendant Exit cleanup once")
{
    Harness h;
    auto descendant = childDef(1, 2);
    descendant.admission.resetType = 4;
    ValueExpr perLayer;
    perLayer.kind = ValueKind::PerStack;
    perLayer.a = "3"_fx;
    descendant.persistent.push_back(statOp(BuffStat::Atk, perLayer, true));
    const int32_t descendantId = h.add(descendant);
    auto parent = childDef(2, 2);
    parent.admission.resetType = 4;
    BuffOp kids;
    kids.kind = BuffOpKind::Kids;
    kids.ids = {descendantId};
    parent.persistent.push_back(kids);
    parent.onExit.push_back(resourceOp(ResourceId::Anger, constVal("1"_fx)));
    const int32_t parentId = h.add(parent);
    const int32_t grandparent = h.add(hookParent(parentId));
    // 先建立两层孙效果，父层刷新不需要重新 Begin 或依赖重复触发语义。
    admitFrom(h.world, h.other, descendantId, h.other);
    admitFrom(h.world, h.other, descendantId, h.other);
    admitFrom(h.world, h.other, parentId, h.self);
    admitFrom(h.world, h.other, parentId, h.self);
    REQUIRE(instance(h.world, h.other, parentId).stacks == 2);
    REQUIRE(instance(h.world, h.other, descendantId).stacks == 2);
    const uint32_t serial = instance(h.world, h.other, parentId).serial;
    h.admit(grandparent);
    fireAt(h.world, h.self, TriggerPoint::AfterHit, h.other);
    h.remove(grandparent);
    CHECK(instance(h.world, h.other, parentId).serial == serial);
    CHECK(instance(h.world, h.other, parentId).stacks == 1);
    CHECK(instance(h.world, h.other, descendantId).stacks == 1);
    CHECK(statSum(h.world, h.other, static_cast<int32_t>(BuffStat::Atk)) == "3"_fx);
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == "1"_fx);
    // 公开 remove 仍销毁余下父实例，其最后一次 Exit 只能再撤一层孙效果。
    buff::rules::remove(h.world, h.other, parentId);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, parentId));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, descendantId));
    CHECK(statSum(h.world, h.other, static_cast<int32_t>(BuffStat::Atk)) == Fixed{});
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == "2"_fx);
    h.remove(grandparent);
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == "2"_fx);
}

TEST_CASE("buff child lifecycle: removing all parent layers runs each Exit once under reentrant child cleanup")
{
    bool reentrant = false;
    SUBCASE("ordinary descendant cleanup") {}
    SUBCASE("descendant Exit applies a callback that attempts to remove its parent") { reentrant = true; }
    Harness h;
    auto parent = childDef(2, 2);
    parent.admission.resetType = 4;
    parent.admission.removeAllStacks = true;
    parent.activation.endOn = TriggerPoint::BeforeToBeHit;
    parent.onExit.push_back(resourceOp(ResourceId::Anger, constVal("1"_fx)));
    const int32_t parentId = parent.id;

    // 孙效果的 Exit 回调在父持有者上执行现有 Remove 操作，EP 记录每次真实尝试。
    auto callback = childDef(1);
    callback.admission.resetType = 4;
    callback.activation.latchOn = 0;
    callback.onEnter.push_back(resourceOp(ResourceId::Ep, constVal("-1"_fx)));
    BuffOp removeParent;
    removeParent.kind = BuffOpKind::Remove;
    removeParent.by = RemoveBy::Id;
    removeParent.ids = {parentId};
    callback.onEnter.push_back(removeParent);
    const int32_t callbackId = h.add(callback);

    auto descendant = childDef(2, 2);
    descendant.admission.resetType = 4;
    descendant.admission.removeAllStacks = false;
    ValueExpr perLayer;
    perLayer.kind = ValueKind::PerStack;
    perLayer.a = "3"_fx;
    descendant.persistent.push_back(statOp(BuffStat::Atk, perLayer, true));
    if (reentrant)
    {
        BuffOp applyCallback;
        applyCallback.kind = BuffOpKind::Apply;
        applyCallback.to = ApplyTo::Applicator;
        applyCallback.ids = {callbackId};
        descendant.onExit.push_back(applyCallback);
    }
    const int32_t descendantId = h.add(descendant);
    BuffOp kids;
    kids.kind = BuffOpKind::Kids;
    kids.ids = {descendantId};
    parent.persistent.push_back(kids);
    h.add(parent);
    const int32_t grandparent = h.add(hookParent(parentId));

    // 父和孙效果分属不同实体；父池的移除钩子不会混入孙效果或祖父的移除。
    auto observer = childDef(1);
    observer.lifecycle.executeType = 3;
    observer.activation.beginOn = TriggerPoint::RemoveBuff;
    observer.activation.latchOn = 0;
    observer.onBegin.push_back(resourceOp(ResourceId::Mp, constVal("-1"_fx)));
    const int32_t observerId = h.add(observer);
    h.admitTo(h.other, observerId);
    admitFrom(h.world, h.self, descendantId, h.other);
    admitFrom(h.world, h.self, descendantId, h.other);
    admitFrom(h.world, h.other, parentId, h.self);
    admitFrom(h.world, h.other, parentId, h.self);
    // 无操作 End 只建立公开事件历史，不重放 Begin 或重新挂孙效果。
    fireAt(h.world, h.other, TriggerPoint::BeforeToBeHit, h.self);
    h.admit(grandparent);
    fireAt(h.world, h.self, TriggerPoint::AfterHit, h.other);
    REQUIRE(instance(h.world, h.other, parentId).stacks == 2);
    REQUIRE(instance(h.world, h.self, descendantId).stacks == 2);
    REQUIRE(instance(h.world, h.self, descendantId).applicator == h.other);
    CHECK(instance(h.world, h.other, parentId).eventTarget == h.self);
    CHECK(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::Atk)) == "6"_fx);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, descendantId));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, callbackId));
    const uint32_t parentSerial = instance(h.world, h.other, parentId).serial;
    const uint32_t descendantSerial = instance(h.world, h.self, descendantId).serial;
    const Fixed mp = h.world.ecs().get<HealthComponent>(h.other).mp;
    const Fixed ep = h.world.ecs().get<HealthComponent>(h.other).ep;
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == Fixed{});
    const auto removedFacts = [&](Entity holder, int32_t id, uint32_t serial) {
        const auto& events = h.world.ecs().singleton<EventQueue<BuffEvent>>().items;
        return std::count_if(events.begin(), events.end(), [&](const BuffEvent& event) {
            return event.entity == holder && event.buffId == id && event.serial == serial &&
                   event.phase == BuffPhase::Removed;
        });
    };
    REQUIRE(removedFacts(h.other, parentId, parentSerial) == 0);
    REQUIRE(removedFacts(h.self, descendantId, descendantSerial) == 0);

    // 公开祖父退出驱动私有的按目标子移除；不是直接对父调用整实例 remove。
    h.remove(grandparent);
    REQUIRE(h.world.ecs().alive(h.self));
    REQUIRE(h.world.ecs().alive(h.other));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, grandparent));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, parentId));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, descendantId));
    CHECK(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::Atk)) == Fixed{});
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == "2"_fx);
    CHECK(removedFacts(h.other, parentId, parentSerial) == 1);
    CHECK(removedFacts(h.self, descendantId, descendantSerial) == 1);
    REQUIRE(buff::rules::hasBuff(h.world, h.other, observerId));
    CHECK(h.world.ecs().get<HealthComponent>(h.other).mp == mp - "1"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == ep - (reentrant ? "2"_fx : Fixed{}));
    if (reentrant)
        CHECK(instances(h.world, h.other, callbackId) == 1);
    else
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, callbackId));

    h.remove(grandparent);
    buff::rules::remove(h.world, h.other, parentId);
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == "2"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).mp == mp - "1"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == ep - (reentrant ? "2"_fx : Fixed{}));
    CHECK(removedFacts(h.other, parentId, parentSerial) == 1);
    CHECK(removedFacts(h.self, descendantId, descendantSerial) == 1);
    // 事实在上方同步观察，完整帧后只检查存活资源与效果，避免依赖已清空的队列。
    tick(h.world);
    REQUIRE(h.world.ecs().alive(h.self));
    REQUIRE(h.world.ecs().alive(h.other));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.other, parentId));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, descendantId));
    CHECK(statSum(h.world, h.self, static_cast<int32_t>(BuffStat::Atk)) == Fixed{});
    CHECK(h.world.ecs().get<AngerComponent>(h.other).value == "2"_fx);
    CHECK(h.world.ecs().get<HealthComponent>(h.other).ep == ep - (reentrant ? "2"_fx : Fixed{}));
}

TEST_CASE("buff child lifecycle: clone and snapshot continue sticky layers and fired-then-left cleanup")
{
    Harness h;
    requireConfiguredStateCleanup();
    auto child = childDef(2, 2);
    child.admission.resetType = 4;
    const int32_t childId = h.add(child);
    const int32_t parentId = h.add(hookParent(childId, false, BuffHook::End));
    h.admit(parentId);
    fireAt(h.world, h.self, TriggerPoint::AfterHit, h.other);
    // 准入第二层是公开输入，不要求父 Begin 重复调度。
    admitFrom(h.world, h.other, childId, h.self);
    REQUIRE(instance(h.world, h.other, childId).stacks == 2);
    h.admit(2);
    role::rules::transition(h.world, h.self, h.world.ecs().get<RoleStateComponent>(h.self), RoleStateId::GetUp);
    tick(h.world);
    REQUIRE(buff::rules::hasBuff(h.world, h.self, 202));
    role::rules::transition(h.world, h.self, h.world.ecs().get<RoleStateComponent>(h.self), RoleStateId::Idle);
    tick(h.world);
    REQUIRE(buff::rules::hasBuff(h.world, h.self, 202));
    CHECK(instance(h.world, h.self, parentId).eventTarget == h.other);
    h.world.setDrawPolicy(nullptr);
    World cloned = h.world.clone();
    ByteBuffer snapshot;
    h.world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    CHECK(cloned.hash() == h.world.hash());
    CHECK(restored.hash() == h.world.hash());
    for (World* continuation : {&cloned, &restored})
    {
        ByteBuffer bytes;
        continuation->serialize(bytes);
        REQUIRE(bytes.len() == snapshot.len());
        CHECK(std::memcmp(bytes.data(), snapshot.data(), snapshot.len()) == 0);
        CHECK(instance(*continuation, h.self, parentId).eventTarget == h.other);
        CHECK(instance(*continuation, h.other, childId).stacks == 2);
        CHECK(buff::rules::hasBuff(*continuation, h.self, 202));
    }
    for (int step = 0; step < 4; ++step)
    {
        for (World* continuation : {&h.world, &cloned, &restored})
        {
            if (step == 0)
                fireAt(*continuation, h.self, TriggerPoint::AfterToBeHit);
            else if (step == 1)
                buff::rules::remove(*continuation, h.self, 2);
            else if (step == 2)
            {
                buff::rules::remove(*continuation, h.self, parentId);
                buff::rules::remove(*continuation, h.other, childId);
            }
            tick(*continuation);
            REQUIRE(continuation->ecs().alive(h.self));
            REQUIRE(continuation->ecs().alive(h.other));
            if (step == 0)
            {
                CHECK(instance(*continuation, h.self, parentId).eventTarget == h.other);
                CHECK(instance(*continuation, h.other, childId).stacks == 1);
            }
            if (step >= 1)
            {
                CHECK_FALSE(buff::rules::hasBuff(*continuation, h.self, 202));
                CHECK_FALSE(hasFlag(*continuation, h.self, ExtraState::Invincible));
            }
            if (step >= 2)
            {
                CHECK_FALSE(buff::rules::hasBuff(*continuation, h.self, parentId));
                CHECK_FALSE(buff::rules::hasBuff(*continuation, h.other, childId));
            }
        }
        CHECK(cloned.hash() == h.world.hash());
        CHECK(restored.hash() == h.world.hash());
    }
}
