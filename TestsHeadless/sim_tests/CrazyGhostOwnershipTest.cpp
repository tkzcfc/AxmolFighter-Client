#include "BuffTestSupport.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/sim/view/WorldView.h"

#include <cstring>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 与 Harness 既有 roleType 匹配，补上严格 view 查询所需的真实配置身份。
void useAuthoredViewRoleConfigs(buff_test::Harness& harness)
{
    const auto& hero = conf::Config::instance().get<RoleDef>(101);
    const auto& boss = conf::Config::instance().get<RoleDef>(110);
    REQUIRE(hero.roleType == static_cast<int32_t>(EntityRoleType::kHero));
    REQUIRE(boss.roleType == static_cast<int32_t>(EntityRoleType::kBoss));
    auto& self = harness.world.ecs().get<IdentityComponent>(harness.self);
    auto& other = harness.world.ecs().get<IdentityComponent>(harness.other);
    REQUIRE(self.roleType == EntityRoleType::kHero);
    REQUIRE(other.roleType == EntityRoleType::kBoss);
    self.configId = hero.id;
    other.configId = boss.id;
}

// 克隆正式曝气定义，隔离准入分组并允许同一实例重进 Enter；门闩形状仍来自转换器。
BuffDef crazyBuff()
{
    BuffDef def = conf::Config::instance().get<BuffDef>(1001);
    def.id = buff_test::nextBuffId();
    def.admission.ruleId = def.id;
    def.admission.subType = 0;
    def.admission.resetType = 4;
    def.lifecycle.executeType = 1;
    def.lifecycle.times = -1;
    def.lifecycle.intervalSec = Fixed::fromInt(1);
    def.activation.conditions.clear();
    def.activation.oneShot = false;
    def.activation.endOn = TriggerPoint::AfterCrazy;
    return def;
}

// 只读取公共表现事实，不在测试里复现所有权判定。
bool ghostActive(const World& world, Entity entity)
{
    std::vector<VisualEntityView> views;
    view::collectVisualEntities(world, views);
    const auto found = std::find_if(views.begin(), views.end(), [entity](const auto& item) {
        return item.entity == entity;
    });
    REQUIRE(found != views.end());
    return found->ghostActive;
}

// 同时覆盖整行激活门槛和单条操作门槛。
Predicate never()
{
    Predicate pred;
    pred.kind = PredKind::Misc;
    pred.subKind = static_cast<int32_t>(MiscCheck::Never);
    return pred;
}

// 全量快照相等覆盖门闩之外的状态，随机流另行核对以定位额外抽样。
void checkSameState(const World& expected, const World& actual)
{
    CHECK(actual.hash() == expected.hash());
    CHECK(hashCanonical(actual.ecs().singleton<RngState>()) ==
          hashCanonical(expected.ecs().singleton<RngState>()));
    ByteBuffer expectedBytes;
    ByteBuffer actualBytes;
    expected.serialize(expectedBytes);
    actual.serialize(actualBytes);
    REQUIRE(actualBytes.len() == expectedBytes.len());
    CHECK(std::memcmp(actualBytes.data(), expectedBytes.data(), expectedBytes.len()) == 0);
}
}  // namespace

TEST_CASE("CrazyGhostOwnership configured owner releases on removal and one shot End")
{
    buff_test::Harness h;
    useAuthoredViewRoleConfigs(h);
    const auto& def = conf::Config::instance().get<BuffDef>(1001);
    REQUIRE(def.admission.maxStacks == 1);
    REQUIRE(def.persistent.empty());
    REQUIRE(def.activation.latchOn == 0);
    REQUIRE(def.activation.releaseOn ==
            (static_cast<int32_t>(BuffHook::End) | static_cast<int32_t>(BuffHook::Exit)));
    REQUIRE(def.activation.oneShot);
    REQUIRE(def.activation.endOn == TriggerPoint::AfterCrazy);
    auto& cast = h.world.ecs().get<SkillCastComponent>(h.self);
    REQUIRE_FALSE(cast.crazy);
    CHECK_FALSE(ghostActive(h.world, h.self));

    h.admit(def.id);

    const auto* owner = buff_test::findBuff(h.world, h.self, def.id);
    REQUIRE(owner != nullptr);
    REQUIRE(owner->serial != 0);
    CHECK(owner->latched);
    CHECK(cast.crazy);
    CHECK(ghostActive(h.world, h.self));
    SUBCASE("Exit while Crazy remains true") { h.remove(def.id); }
    SUBCASE("Exit after Crazy has already ended")
    {
        cast.crazy = false;
        CHECK(ghostActive(h.world, h.self));
        h.remove(def.id);
    }
    SUBCASE("configured one shot End") { h.fire(TriggerPoint::AfterCrazy); }
    CHECK(buff_test::findBuff(h.world, h.self, def.id) == nullptr);
    CHECK_FALSE(ghostActive(h.world, h.self));
    CHECK(buff_test::eventCount(h.world, BuffPhase::Removed, def.id) == 1);
    h.remove(def.id);
    CHECK(buff_test::eventCount(h.world, BuffPhase::Removed, def.id) == 1);
}

TEST_CASE("CrazyGhostOwnership refresh reenters the same owner without clearing its latch")
{
    buff_test::Harness h;
    useAuthoredViewRoleConfigs(h);
    const int32_t id = h.add(crazyBuff());
    h.admit(id);
    const auto* owner = buff_test::findBuff(h.world, h.self, id);
    REQUIRE(owner != nullptr);
    REQUIRE(owner->latched);
    const uint32_t serial = owner->serial;
    REQUIRE(h.world.ecs().get<SkillCastComponent>(h.self).crazy);

    h.admit(id);
    h.admit(id);

    owner = buff_test::findBuff(h.world, h.self, id);
    REQUIRE(owner != nullptr);
    CHECK(owner->serial == serial);
    CHECK(owner->stacks == 1);
    CHECK(owner->latched);
    CHECK(h.world.ecs().get<BuffListComponent>(h.self).instances.size() == 1);
    CHECK(buff_test::eventCount(h.world, BuffPhase::Added, id) == 3);
    CHECK(ghostActive(h.world, h.self));
    h.remove(id);
    CHECK_FALSE(ghostActive(h.world, h.self));
    CHECK(h.world.ecs().get<SkillCastComponent>(h.self).crazy);
}

TEST_CASE("CrazyGhostOwnership distinct duplicate never acquires or releases the owner contribution")
{
    buff_test::Harness h;
    useAuthoredViewRoleConfigs(h);
    const int32_t ownerId = h.add(crazyBuff());
    const int32_t duplicateId = h.add(crazyBuff());
    h.admit(ownerId);
    h.admit(duplicateId);
    const auto* owner = buff_test::findBuff(h.world, h.self, ownerId);
    const auto* duplicate = buff_test::findBuff(h.world, h.self, duplicateId);
    REQUIRE(owner != nullptr);
    REQUIRE(duplicate != nullptr);
    CHECK(owner->serial != duplicate->serial);
    CHECK(owner->latched);
    CHECK_FALSE(duplicate->latched);
    CHECK(ghostActive(h.world, h.self));

    SUBCASE("removing the duplicate preserves the owner")
    {
        h.remove(duplicateId);
        REQUIRE(buff_test::findBuff(h.world, h.self, ownerId) != nullptr);
        CHECK(buff_test::findBuff(h.world, h.self, ownerId)->latched);
        CHECK(ghostActive(h.world, h.self));
        h.remove(ownerId);
    }
    SUBCASE("removing the owner leaves the duplicate without ownership")
    {
        h.remove(ownerId);
        REQUIRE(buff_test::findBuff(h.world, h.self, duplicateId) != nullptr);
        CHECK_FALSE(buff_test::findBuff(h.world, h.self, duplicateId)->latched);
        CHECK_FALSE(ghostActive(h.world, h.self));
        h.admit(duplicateId);
        CHECK_FALSE(buff_test::findBuff(h.world, h.self, duplicateId)->latched);
    }
    CHECK_FALSE(ghostActive(h.world, h.self));
    CHECK(h.world.ecs().get<SkillCastComponent>(h.self).crazy);
}

TEST_CASE("CrazyGhostOwnership preexisting Crazy and missing cast cannot acquire")
{
    buff_test::Harness h;
    useAuthoredViewRoleConfigs(h);
    const int32_t id = h.add(crazyBuff());
    SUBCASE("Crazy was entered by another source")
    {
        h.world.ecs().get<SkillCastComponent>(h.self).crazy = true;
    }
    SUBCASE("the holder has no cast component")
    {
        h.world.ecs().remove<SkillCastComponent>(h.self);
    }
    CHECK_FALSE(ghostActive(h.world, h.self));
    h.admit(id);
    REQUIRE(buff_test::findBuff(h.world, h.self, id) != nullptr);
    CHECK_FALSE(buff_test::findBuff(h.world, h.self, id)->latched);
    CHECK_FALSE(ghostActive(h.world, h.self));
    h.remove(id);
    CHECK_FALSE(ghostActive(h.world, h.self));
}

TEST_CASE("CrazyGhostOwnership failed conditions and inactive ops never acquire")
{
    buff_test::Harness h;
    useAuthoredViewRoleConfigs(h);
    auto def = crazyBuff();
    SUBCASE("activation conditions reject Enter") { def.activation.conditions = {never()}; }
    SUBCASE("the EnterCrazy operation condition rejects execution")
    {
        REQUIRE(def.onEnter.size() == 1);
        def.onEnter.front().when = never();
    }
    SUBCASE("the EnterCrazy operation is not active")
    {
        REQUIRE(def.onEnter.size() == 1);
        def.onEnter.front().effect = OpEffect::NoopArtifact;
    }
    const int32_t id = h.add(def);
    h.admit(id);
    REQUIRE(buff_test::findBuff(h.world, h.self, id) != nullptr);
    CHECK_FALSE(buff_test::findBuff(h.world, h.self, id)->latched);
    CHECK_FALSE(h.world.ecs().get<SkillCastComponent>(h.self).crazy);
    CHECK_FALSE(ghostActive(h.world, h.self));
    h.fire(TriggerPoint::AfterCrazy);
    h.remove(id);
    CHECK_FALSE(ghostActive(h.world, h.self));
}

TEST_CASE("CrazyGhostOwnership non one shot End releases once regardless of Crazy state")
{
    for (const bool stillCrazy : {false, true})
    {
        CAPTURE(stillCrazy);
        buff_test::Harness h;
        useAuthoredViewRoleConfigs(h);
        const int32_t id = h.add(crazyBuff());
        h.admit(id);
        REQUIRE(buff_test::findBuff(h.world, h.self, id) != nullptr);
        REQUIRE(buff_test::findBuff(h.world, h.self, id)->latched);
        const uint32_t serial = buff_test::findBuff(h.world, h.self, id)->serial;
        auto& cast = h.world.ecs().get<SkillCastComponent>(h.self);
        cast.crazy = stillCrazy;
        CHECK(ghostActive(h.world, h.self));

        h.fire(TriggerPoint::AfterCrazy);

        const auto* retained = buff_test::findBuff(h.world, h.self, id);
        REQUIRE(retained != nullptr);
        CHECK(retained->serial == serial);
        CHECK_FALSE(retained->latched);
        CHECK(cast.crazy == stillCrazy);
        CHECK_FALSE(ghostActive(h.world, h.self));
        const uint64_t hash = h.world.hash();
        h.fire(TriggerPoint::AfterCrazy);
        CHECK(h.world.hash() == hash);
        CHECK(buff_test::eventCount(h.world, BuffPhase::Removed, id) == 0);
        h.remove(id);
        CHECK(buff_test::eventCount(h.world, BuffPhase::Removed, id) == 1);
        CHECK_FALSE(ghostActive(h.world, h.self));
    }
}

TEST_CASE("CrazyGhostOwnership definition replacement exits old ownership before new Enter")
{
    buff_test::Harness h;
    useAuthoredViewRoleConfigs(h);
    const auto original = crazyBuff();
    auto replacement = crazyBuff();
    replacement.admission.ruleId = original.admission.ruleId;
    const int32_t originalId = h.add(original);
    const int32_t replacementId = h.add(replacement);
    h.admit(originalId);
    REQUIRE(buff_test::findBuff(h.world, h.self, originalId) != nullptr);
    REQUIRE(buff_test::findBuff(h.world, h.self, originalId)->latched);
    const uint32_t serial = buff_test::findBuff(h.world, h.self, originalId)->serial;

    h.admit(replacementId);

    CHECK(buff_test::findBuff(h.world, h.self, originalId) == nullptr);
    const auto* current = buff_test::findBuff(h.world, h.self, replacementId);
    REQUIRE(current != nullptr);
    CHECK(current->serial == serial);
    CHECK(current->initialId == originalId);
    CHECK_FALSE(current->latched);
    CHECK(h.world.ecs().get<SkillCastComponent>(h.self).crazy);
    CHECK_FALSE(ghostActive(h.world, h.self));
    h.remove(replacementId);
    CHECK_FALSE(ghostActive(h.world, h.self));
}

TEST_CASE("CrazyGhostOwnership clip and buff contributions release independently")
{
    for (const bool clipFirst : {false, true})
    {
        CAPTURE(clipFirst);
        buff_test::Harness h;
        useAuthoredViewRoleConfigs(h);
        const int32_t id = h.add(crazyBuff());
        h.admit(id);
        REQUIRE(buff_test::findBuff(h.world, h.self, id) != nullptr);
        REQUIRE(buff_test::findBuff(h.world, h.self, id)->latched);
        REQUIRE(timeline::rules::enterClip(h.world, h.self, 920980, false, true));
        h.world.ecs().singleton<EventQueue<CueEvent>>().clear();
        CHECK(ghostActive(h.world, h.self));

        if (clipFirst)
            timeline::rules::exitClip(h.world, h.self);
        else
            h.remove(id);
        h.world.ecs().singleton<EventQueue<CueEvent>>().clear();
        CHECK(ghostActive(h.world, h.self));
        if (clipFirst)
            h.remove(id);
        else
            timeline::rules::exitClip(h.world, h.self);
        h.world.ecs().singleton<EventQueue<CueEvent>>().clear();
        CHECK_FALSE(ghostActive(h.world, h.self));
        CHECK(h.world.ecs().get<SkillCastComponent>(h.self).crazy);
    }
}

TEST_CASE("CrazyGhostOwnership snapshot clone hash and RNG preserve acquired ownership")
{
    buff_test::Harness h;
    useAuthoredViewRoleConfigs(h);
    h.world.setDrawPolicy(nullptr);
    const int32_t ownerId = h.add(crazyBuff());
    const int32_t duplicateId = h.add(crazyBuff());
    h.admit(ownerId);
    h.admit(duplicateId);
    h.admit(ownerId);
    REQUIRE(buff_test::findBuff(h.world, h.self, ownerId) != nullptr);
    REQUIRE(buff_test::findBuff(h.world, h.self, ownerId)->latched);
    REQUIRE(buff_test::findBuff(h.world, h.self, duplicateId) != nullptr);
    REQUIRE_FALSE(buff_test::findBuff(h.world, h.self, duplicateId)->latched);
    World cloned = h.world.clone();
    ByteBuffer snapshot;
    h.world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    checkSameState(h.world, cloned);
    checkSameState(h.world, restored);

    const uint64_t ownedHash = cloned.hash();
    buff_test::findBuff(cloned, h.self, ownerId)->latched = false;
    CHECK(cloned.hash() != ownedHash);
    CHECK(cloned.ecs().get<SkillCastComponent>(h.self).crazy);
    CHECK_FALSE(ghostActive(cloned, h.self));
    buff_test::findBuff(cloned, h.self, ownerId)->latched = true;
    CHECK(cloned.hash() == ownedHash);

    for (World* world : {&h.world, &cloned, &restored})
    {
        REQUIRE(buff_test::findBuff(*world, h.self, ownerId) != nullptr);
        REQUIRE(buff_test::findBuff(*world, h.self, duplicateId) != nullptr);
        REQUIRE(buff_test::findBuff(*world, h.self, ownerId)->latched);
        REQUIRE_FALSE(buff_test::findBuff(*world, h.self, duplicateId)->latched);
        const World beforeQuery = world->clone();
        const uint64_t rng = hashCanonical(world->ecs().singleton<RngState>());
        for (int32_t query = 0; query < 4; ++query)
            CHECK(ghostActive(*world, h.self));
        CHECK(hashCanonical(world->ecs().singleton<RngState>()) == rng);
        checkSameState(beforeQuery, *world);
    }

    for (int32_t step = 0; step < 4; ++step)
    {
        for (World* world : {&h.world, &cloned, &restored})
        {
            if (step == 0)
                buff::rules::remove(*world, h.self, duplicateId);
            else if (step == 1)
                buff::rules::fire(*world, h.self, TriggerPoint::AfterCrazy);
            else if (step == 2)
                buff::rules::admit(*world, h.self, ownerId);
            else
            {
                world->ecs().get<SkillCastComponent>(h.self).crazy = false;
                buff::rules::admit(*world, h.self, ownerId);
            }
            buff::rules::tick(*world);
            CHECK(ghostActive(*world, h.self) == (step == 0 || step == 3));
        }
        checkSameState(h.world, cloned);
        checkSameState(h.world, restored);
    }
}

TEST_CASE("CrazyGhostOwnership ability EnterCrazy is safe without a buff instance")
{
    buff_test::Harness h;
    useAuthoredViewRoleConfigs(h);
    SUBCASE("empty buff list") {}
    SUBCASE("no buff list component") { h.world.ecs().remove<BuffListComponent>(h.self); }
    SUBCASE("unrelated admitted buff retains its own state")
    {
        auto def = buff_test::makeBuff(buff_test::nextBuffId());
        def.activation.latchOn = 0;
        h.admit(h.add(def));
    }
    const bool hasBuffList = h.world.ecs().has<BuffListComponent>(h.self);
    const uint64_t buffs = hasBuffList ? hashCanonical(h.world.ecs().get<BuffListComponent>(h.self)) : 0;
    const uint64_t rng = hashCanonical(h.world.ecs().singleton<RngState>());
    BuffOp enter;
    enter.kind = BuffOpKind::EnterCrazy;
    AbilityDef ability;
    ability.id = buff_test::nextAbilityId();
    ability.events = {TriggerPoint::InitAbility, TriggerPoint::AfterHit};
    ability.probability = Fixed::fromInt(100);
    ability.intervalSec = Fixed::fromInt(-1);
    ability.ops = {enter};
    const int32_t abilityId = h.addAbility(ability);

    buff::rules::admitAbility(h.world, h.self, abilityId);

    CHECK(h.world.ecs().get<SkillCastComponent>(h.self).crazy);
    CHECK_FALSE(ghostActive(h.world, h.self));
    REQUIRE(h.world.ecs().get<AbilityListComponent>(h.self).instances.size() == 1);
    CHECK(h.world.ecs().get<AbilityListComponent>(h.self).instances.front().id == abilityId);
    h.fire(TriggerPoint::AfterHit);
    CHECK_FALSE(ghostActive(h.world, h.self));
    CHECK(h.world.ecs().has<BuffListComponent>(h.self) == hasBuffList);
    if (hasBuffList)
        CHECK(hashCanonical(h.world.ecs().get<BuffListComponent>(h.self)) == buffs);
    CHECK(hashCanonical(h.world.ecs().singleton<RngState>()) == rng);
}
