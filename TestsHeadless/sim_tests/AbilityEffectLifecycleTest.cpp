#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/AvatarPaths.h"
#include "mugen/avatar/MotionPlayer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/life/EntityFactory.h"

#include <algorithm>
#include <array>
#include <utility>
#include <variant>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 合成授予只隔离消费者；不推断普通授予链、角色组顺序或即时出生时序。
AbilityDef ability(TriggerPoint point, int32_t hpCost = 0)
{
    AbilityDef def;
    def.id = buff_test::nextAbilityId();
    def.ruleId = def.id;
    def.events = {point};
    def.probability = "100"_fx;
    def.intervalSec = "-1"_fx;
    def.pvpSetting = 1;
    def.presentation.spineId = -1;
    def.presentation.spineInterval = -1;
    if (hpCost != 0)
        def.ops.push_back(buff_test::resourceOp(ResourceId::Hp, buff_test::constVal(Fixed::fromInt(-hpCost))));
    return def;
}

// 根的数量与配置顺序来自真实能力操作，不从 owner/config 重建所有权。
BuffOp roots(std::vector<int32_t> ids, int32_t placement = 1)
{
    BuffOp op;
    op.kind = BuffOpKind::SpawnEffect;
    op.ids = std::move(ids);
    op.i0 = placement;
    op.i1 = 1;
    return op;
}

// 与转换结果相同的配置 Buff 放置。
BuffOp apply(int32_t id, ApplyTo to = ApplyTo::Self)
{
    BuffOp op;
    op.kind = BuffOpKind::Apply;
    op.to = to;
    op.ids = {id};
    return op;
}

// Buff 的公开能力准入操作可在 Enter/Begin/Exit 中产生真实同步回调。
BuffOp grant(int32_t id)
{
    BuffOp op;
    op.kind = BuffOpKind::Ability;
    op.i0 = id;
    return op;
}

// 能力条件 1 与普通 Buff 的事件 Crit 使用不同的命名空间。
Predicate critical(bool fromAbility)
{
    Predicate pred;
    pred.kind = PredKind::Event;
    pred.subKind = static_cast<int32_t>(fromAbility ? EventCheck::AbilityCrit : EventCheck::Crit);
    if (fromAbility)
        pred.sourceId = 1;
    return pred;
}

// 必须拷贝观察值；调用准入、回调、出生、回收或 tick 后重新查询。
AbilityInstance fact(const World& world, Entity holder, int32_t id)
{
    REQUIRE(world.ecs().alive(holder));
    const auto& list = world.ecs().get<AbilityListComponent>(holder).instances;
    const auto found = std::find_if(list.begin(), list.end(), [id](const auto& row) { return row.id == id; });
    REQUIRE(found != list.end());
    return *found;
}

// 已删除的实例只能先查询存在性，不能借用被移除的组件内容。
size_t count(const World& world, Entity holder, int32_t id)
{
    REQUIRE(world.ecs().alive(holder));
    const auto& list = world.ecs().get<AbilityListComponent>(holder).instances;
    return static_cast<size_t>(std::count_if(list.begin(), list.end(), [id](const auto& row) { return row.id == id; }));
}

// 资源是帧末仍保留的同步操作证据。
Fixed hp(const World& world, Entity entity)
{
    REQUIRE(world.ecs().alive(entity));
    return world.ecs().get<HealthComponent>(entity).hp;
}

// MP 不与本用例的普通命中能量回复混用。
Fixed mp(const World& world, Entity entity)
{
    REQUIRE(world.ecs().alive(entity));
    return world.ecs().get<HealthComponent>(entity).mp;
}

// 加载真实动作资源，空时间轴只排除与待测生命周期无关的碰撞和片段授予。
std::array<EffectDef, 4> effectRows()
{
    buff_test::loadAssets();
    auto& assets = *AvatarAssetCache::getInstance();
    if (!assets.isLoaded())
        REQUIRE(assets.load("/mugen/config/avatar.bin"));
    std::array<EffectDef, 4> result;
    size_t selected = 0;
    for (const auto& row : conf::Config::instance().table<EffectDef>())
    {
        const auto* spine = conf::Config::instance().find<conf::ResSpineConfig>(row.resSpineId);
        if (!spine)
            continue;
        MotionPlayer player;
        if (!player.bind(AvatarPaths::motionFileFromSpine(spine->fileName)))
            continue;
        EffectDef def;
        def.id = row.id;
        def.resSpineId = row.resSpineId;
        def.positionType = 2;
        def.relativePosition = {"7"_fx, Fixed{}, "5"_fx};
        def.orientationX = -1;
        def.autoRelease = 2;
        def.nextEffectId = -1;
        result[selected++] = std::move(def);
        if (selected == result.size())
            break;
    }
    REQUIRE_MESSAGE(selected == result.size(), "Four effects with real motion resources are required");
    return result;
}

// 配置在构造时全部定稿；运行期间不修改表或借用可能失效的配置引用。
class EffectOverrides
{
public:
    explicit EffectOverrides(const std::array<EffectDef, 4>& rows)
        : m_first(conf::Config::instance().get<EffectDef>(rows[0].id)),
          m_second(conf::Config::instance().get<EffectDef>(rows[1].id)),
          m_third(conf::Config::instance().get<EffectDef>(rows[2].id)),
          m_fourth(conf::Config::instance().get<EffectDef>(rows[3].id))
    {
        m_first.value() = rows[0];
        m_second.value() = rows[1];
        m_third.value() = rows[2];
        m_fourth.value() = rows[3];
    }

private:
    // 四个独立配置行的作用域恢复器，不增删特效表。
    test::ScopedConfigOverride<EffectDef> m_first;
    test::ScopedConfigOverride<EffectDef> m_second;
    test::ScopedConfigOverride<EffectDef> m_third;
    test::ScopedConfigOverride<EffectDef> m_fourth;
};

// 创建序仅用于发现本次新生句柄，所有权断言必须比较实例记录。
std::vector<Entity> effects(const World& world)
{
    std::vector<Entity> result;
    world.ecs().each<EffectInfoComponent>([&](Entity entity, const auto&) { result.push_back(entity); });
    return result;
}

// 不按 owner/config 扫描归属，只取前后集合差。
std::vector<Entity> bornSince(const World& world, const std::vector<Entity>& before)
{
    auto result = effects(world);
    std::erase_if(result, [&](Entity entity) { return std::find(before.begin(), before.end(), entity) != before.end(); });
    return result;
}

// 帧末原始事实已清空；保留的出生表现事实仍能指认出生后立即被停止的实体。
std::vector<Entity> birthFacts(const World& world, int32_t configId)
{
    std::vector<Entity> result;
    for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
        if (const auto* born = std::get_if<EntitySpawned>(&event.payload); born && born->configId == configId)
            result.push_back(event.entity);
    return result;
}

// 只读取真正尚未交付的队列引用，不将它用作存活根索引。
std::vector<SpawnRequest> pending(const World& world, Entity holder, uint32_t serial)
{
    std::vector<SpawnRequest> result;
    for (const auto& request : world.ecs().singleton<EventQueue<SpawnRequest>>().items)
        if (request.abilityRootCreator.holder == holder && request.abilityRootCreator.serial == serial)
            result.push_back(request);
    return result;
}

// 普通对照通过公开工厂装配；请求不携带能力归属或创建类别注入。
Entity ordinary(World& world, Entity owner, int32_t configId)
{
    SpawnRequest request;
    request.kind = SpawnKind::Effect;
    request.configId = configId;
    request.owner = owner;
    request.position = world.ecs().get<TransformComponent>(owner).position;
    const Entity entity = life::rules::materialize(world, request, SpawnStage::Lifecycle);
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(world.ecs().has<EffectInfoComponent>(entity));
    return entity;
}

// 战斗对照的角色也由真实工厂装配，包含受击、动作、技能簿与阵营依赖。
Entity actor(World& world, EntityCamp camp)
{
    const auto role = character_class::defaultRoleId(CharacterClass::kSwordman);
    REQUIRE(role.has_value());
    SpawnRequest request;
    request.kind = SpawnKind::Role;
    request.configId = *role;
    request.camp = static_cast<int32_t>(camp);
    request.level = 1;
    request.position.x = camp == EntityCamp::Our ? "-1000"_fx : "1000"_fx;
    const Entity entity = life::rules::materialize(world, request, SpawnStage::Lifecycle);
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(hp(world, entity) > Fixed{});
    return entity;
}

// 命中倍率、次数与目标类型均来自真实可伤害的普通命中配置。
int32_t damagingHit()
{
    for (const auto& row : conf::Config::instance().table<HitDef>())
        if (row.hitType == 0 && row.hitCondition == 0 && row.hitMust == 0 && row.hitInterval >= 0 && row.hurtRate >= "1"_fx &&
            (row.hitCounts == -1 || row.hitCounts > 0))
            return row.id;
    REQUIRE_MESSAGE(false, "An ordinary damaging hit with a per-frame hit budget is required");
    return 0;
}

// 受控资源与属性使非致死命中和多次回调都有可观察空间。
void combatResources(World& world, Entity attacker, Entity target)
{
    world.ecs().get<StatsComponent>(attacker).base[static_cast<size_t>(StatId::Atk)] = "200"_fx;
    world.ecs().get<StatsComponent>(attacker).base[static_cast<size_t>(StatId::Matk)] = "200"_fx;
    for (const Entity entity : {attacker, target})
    {
        world.ecs().get<HealthComponent>(entity).maxHp = "1000000"_fx;
        world.ecs().get<HealthComponent>(entity).hp = "1000000"_fx;
        world.ecs().get<HealthComponent>(entity).prevHp = "1000000"_fx;
        world.ecs().get<HealthComponent>(entity).maxMp = "1000"_fx;
        world.ecs().get<HealthComponent>(entity).mp = "1000"_fx;
    }
}

// 普通真实霸体 Buff 隔离下一帧受击转移，不替代命中次数或伤害前提。
void armor(World& world, Entity target, buff_test::BuffDefGuard& definitions)
{
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    def.persistent.push_back(buff_test::flagOp(BuffFlag::SuperArmor));
    const int32_t id = definitions.add(std::move(def));
    buff::rules::admit(world, target, id);
    REQUIRE(buff_test::hasFlag(world, target, ExtraState::SuperArmor));
}

// 后续均由 ContactEvent 驱动 CombatSystem，不构造内部 HitContext。
void contact(World& world, Entity effect, Entity target)
{
    REQUIRE(world.ecs().alive(effect));
    REQUIRE(world.ecs().alive(target));
    REQUIRE(world.ecs().get<HealthComponent>(target).beHitEnabled);
    REQUIRE_FALSE(world.ecs().get<HealthComponent>(target).dead);
    world.ecs().singleton<EventQueue<ContactEvent>>().push({effect, target, ContactPhase::Began, {"31"_fx, "2"_fx, "9"_fx}});
}

// 比较真正公开获得的世界及其规范序列化，不直接赋值待测能力字段。
std::vector<uint8_t> bytes(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    return {buffer.data(), buffer.data() + buffer.len()};
}

// 每次同步操作和每帧之后都核对世界、帧号、随机流与字节。
void matched(const World& expected, const World& actual)
{
    CHECK(actual.frame() == expected.frame());
    CHECK(actual.hash() == expected.hash());
    CHECK(hashCanonical(actual.ecs().singleton<RngState>()) == hashCanonical(expected.ecs().singleton<RngState>()));
    CHECK(bytes(actual) == bytes(expected));
}
}  // namespace

TEST_CASE("ability effects: recorded ordered roots distinguish identical creators and retain generational tombstones")
{
    const auto rows = effectRows();
    EffectOverrides overrides(rows);
    buff_test::Harness h;
    auto first = ability(TriggerPoint::AfterHit, 2);
    first.ops.push_back(roots({rows[0].id, rows[0].id}));
    auto second = ability(TriggerPoint::GetUp, 3);
    second.ops.push_back(roots({rows[0].id}));
    auto stop = ability(TriggerPoint::BeforeHit, 5);
    stop.ruleId = first.ruleId;
    stop.priority = 1;
    for (const auto& def : {first, second, stop})
    {
        h.addAbility(def);
        buff::rules::admitAbility(h.world, h.self, def.id, h.other);
    }
    const Fixed beforeHp = hp(h.world, h.self);
    BuffContext event;
    event.target = h.other;
    const auto beforeFirst = effects(h.world);
    h.fire(TriggerPoint::AfterHit, event);
    const auto firstSerial = fact(h.world, h.self, first.id).serial;
    const auto requests = h.world.ecs().singleton<EventQueue<SpawnRequest>>().items;
    REQUIRE(requests.size() == 2);
    for (const auto& request : requests)
    {
        CHECK(request.kind == SpawnKind::Effect);
        CHECK(request.configId == rows[0].id);
        CHECK(request.owner == h.self);
        CHECK(request.abilityRootCreator.holder == h.self);
        CHECK(request.abilityRootCreator.serial == firstSerial);
        CHECK(request.source.creatorKind == EffectCreatorKind::Capability);
    }
    CHECK(fact(h.world, h.self, first.id).rootEffects.empty());
    h.tickWorld();
    const auto firstBorn = bornSince(h.world, beforeFirst);
    REQUIRE(firstBorn.size() == 2);
    // 这是故意缺失的登记后置条件；后续索引只在真实根记录存在时执行。
    REQUIRE(fact(h.world, h.self, first.id).rootEffects == firstBorn);
    CHECK(pending(h.world, h.self, firstSerial).empty());
    const auto beforeSecond = effects(h.world);
    h.fire(TriggerPoint::GetUp, event);
    const uint32_t secondSerial = fact(h.world, h.self, second.id).serial;
    REQUIRE(secondSerial != firstSerial);
    h.tickWorld();
    const auto secondBorn = bornSince(h.world, beforeSecond);
    REQUIRE(secondBorn.size() == 1);
    REQUIRE(fact(h.world, h.self, second.id).rootEffects == secondBorn);
    effect::rules::spawnFromRole(h.world, h.self, rows[0].id, {});
    const auto ordinaryRequest = h.world.ecs().singleton<EventQueue<SpawnRequest>>().items;
    REQUIRE(ordinaryRequest.size() == 1);
    CHECK(ordinaryRequest.front().abilityRootCreator.serial == 0);
    CHECK(ordinaryRequest.front().source.creatorKind == EffectCreatorKind::Ordinary);
    const auto beforeOrdinary = effects(h.world);
    h.tickWorld();
    const auto ordinaryBorn = bornSince(h.world, beforeOrdinary);
    REQUIRE(ordinaryBorn.size() == 1);
    CHECK(fact(h.world, h.self, first.id).rootEffects == firstBorn);
    CHECK(fact(h.world, h.self, second.id).rootEffects == secondBorn);
    for (const Entity root : firstBorn)
        CHECK(h.world.ecs().get<EffectInfoComponent>(root).creatorKind == EffectCreatorKind::Capability);
    CHECK(h.world.ecs().get<EffectInfoComponent>(ordinaryBorn.front()).creatorKind == EffectCreatorKind::Ordinary);

    // 所有出生事实已正常消费；公开回收留下历史，再以真实工厂复用槽位。
    life::rules::despawn(h.world, firstBorn.front(), DespawnReason::Interrupted);
    h.tickWorld();
    REQUIRE_FALSE(h.world.ecs().alive(firstBorn.front()));
    CHECK(fact(h.world, h.self, first.id).rootEffects == firstBorn);
    const Entity replacement = ordinary(h.world, h.self, rows[0].id);
    REQUIRE(replacement.index() == firstBorn.front().index());
    REQUIRE(replacement.generation() != firstBorn.front().generation());
    h.fire(TriggerPoint::BeforeHit, event);
    CHECK_FALSE(fact(h.world, h.self, first.id).active);
    CHECK(fact(h.world, h.self, first.id).rootEffects == firstBorn);
    h.tickWorld();
    CHECK_FALSE(h.world.ecs().alive(firstBorn.back()));
    CHECK(h.world.ecs().alive(replacement));
    CHECK(h.world.ecs().alive(secondBorn.front()));
    CHECK(h.world.ecs().alive(ordinaryBorn.front()));
    CHECK(fact(h.world, h.self, second.id).rootEffects == secondBorn);
    CHECK(hp(h.world, h.self) == beforeHp - "10"_fx);
}

TEST_CASE("ability effects: priority stop cancels only matching delivery or live roots and suppresses successors")
{
    bool materialized = false;
    SUBCASE("stop before birth") {}
    SUBCASE("stop after materialization") { materialized = true; }
    auto rows = effectRows();
    rows[0].nextEffectId = rows[1].id;
    EffectOverrides overrides(rows);
    buff_test::Harness h;
    const Entity stopTarget = buff_test::spawnActor(h.world, 4, 4, 2);
    auto selfBuff = buff_test::makeBuff(buff_test::nextBuffId());
    selfBuff.admission.target = 1;
    auto targetBuff = buff_test::makeBuff(buff_test::nextBuffId());
    targetBuff.admission.target = 1;
    const int32_t selfId = h.add(selfBuff);
    const int32_t targetId = h.add(targetBuff);
    const int32_t controlId = h.add(buff_test::makeBuff(buff_test::nextBuffId()));
    auto low = ability(TriggerPoint::AfterHit, 2);
    low.ops = {roots({rows[0].id}), apply(selfId), apply(targetId, ApplyTo::EventTarget)};
    auto high = ability(TriggerPoint::BeforeHit, 3);
    high.ruleId = low.ruleId;
    high.priority = 2;
    high.cd = "10"_fx;
    high.ops.push_back(roots({rows[2].id}));
    auto equal = ability(TriggerPoint::AfterToBeHit, 5);
    equal.ruleId = low.ruleId;
    equal.priority = high.priority;
    equal.ops.push_back(roots({rows[0].id}));
    auto unrelated = ability(TriggerPoint::BeforeCrazy, 7);
    unrelated.ops.push_back(roots({rows[0].id}));
    for (const auto& def : {low, high, equal, unrelated})
    {
        h.addAbility(def);
        buff::rules::admitAbility(h.world, h.self, def.id, h.other);
    }
    const Entity ordinaryControl = ordinary(h.world, h.self, rows[0].id);
    h.tickWorld();
    BuffContext event;
    event.target = h.other;
    h.fire(TriggerPoint::AfterHit, event);
    const uint32_t lowSerial = fact(h.world, h.self, low.id).serial;
    REQUIRE(fact(h.world, h.self, low.id).active);
    REQUIRE(buff::rules::hasBuff(h.world, h.self, selfId));
    REQUIRE(buff::rules::hasBuff(h.world, h.other, targetId));
    REQUIRE(h.world.ecs().singleton<EventQueue<SpawnRequest>>().items.size() == 1);
    std::vector<Entity> captured;
    if (materialized)
    {
        const auto before = effects(h.world);
        h.tickWorld();
        captured = bornSince(h.world, before);
        REQUIRE(captured.size() == 1);
        REQUIRE(fact(h.world, h.self, low.id).rootEffects == captured);
        REQUIRE(h.world.ecs().get<EffectInfoComponent>(captured.front()).next);
    }
    h.fire(TriggerPoint::BeforeCrazy, event);
    const uint32_t unrelatedSerial = fact(h.world, h.self, unrelated.id).serial;
    h.admitTo(stopTarget, targetId);
    h.admitTo(stopTarget, controlId);
    REQUIRE(buff::rules::hasBuff(h.world, stopTarget, targetId));
    REQUIRE(buff::rules::hasBuff(h.world, stopTarget, controlId));
    event.target = stopTarget;
    h.fire(TriggerPoint::BeforeHit, event);
    const uint32_t highSerial = fact(h.world, h.self, high.id).serial;
    CHECK_FALSE(fact(h.world, h.self, low.id).active);
    CHECK(fact(h.world, h.self, low.id).rootEffects == captured);
    CHECK(fact(h.world, h.self, high.id).active);
    CHECK(fact(h.world, h.self, high.id).cdLeft == high.cd);
    CHECK(pending(h.world, h.self, lowSerial).empty());
    CHECK(pending(h.world, h.self, unrelatedSerial).size() == 1);
    CHECK(pending(h.world, h.self, highSerial).size() == 1);
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, selfId));
    CHECK_FALSE(buff::rules::hasBuff(h.world, stopTarget, targetId));
    CHECK(buff::rules::hasBuff(h.world, h.other, targetId));
    CHECK(buff::rules::hasBuff(h.world, stopTarget, controlId));
    h.fire(TriggerPoint::AfterToBeHit, event);
    const uint32_t equalSerial = fact(h.world, h.self, equal.id).serial;
    CHECK(fact(h.world, h.self, equal.id).active);
    CHECK(fact(h.world, h.self, high.id).active);
    CHECK(pending(h.world, h.self, highSerial).size() == 1);
    CHECK(pending(h.world, h.self, equalSerial).size() == 1);
    const auto deliveries = h.world.ecs().singleton<EventQueue<SpawnRequest>>().items;
    REQUIRE(deliveries.size() == 3);
    CHECK(deliveries[0].abilityRootCreator.serial == unrelatedSerial);
    CHECK(deliveries[1].abilityRootCreator.serial == highSerial);
    CHECK(deliveries[2].abilityRootCreator.serial == equalSerial);
    const auto beforeDelivery = effects(h.world);
    h.tickWorld();
    const auto delivered = bornSince(h.world, beforeDelivery);
    REQUIRE(delivered.size() == 3);
    CHECK(fact(h.world, h.self, unrelated.id).rootEffects == std::vector<Entity>{delivered[0]});
    CHECK(fact(h.world, h.self, high.id).rootEffects == std::vector<Entity>{delivered[1]});
    CHECK(fact(h.world, h.self, equal.id).rootEffects == std::vector<Entity>{delivered[2]});
    for (const Entity root : captured)
        CHECK_FALSE(h.world.ecs().alive(root));
    CHECK(h.world.ecs().alive(ordinaryControl));
    CHECK(birthFacts(h.world, rows[1].id).empty());
    for (const auto& def : {high, equal, unrelated})
    {
        const auto observed = fact(h.world, h.self, def.id);
        REQUIRE(observed.rootEffects.size() == 1);
        REQUIRE(h.world.ecs().alive(observed.rootEffects.front()));
        CHECK(h.world.ecs().get<EffectInfoComponent>(observed.rootEffects.front()).configId ==
              (def.id == high.id ? rows[2].id : rows[0].id));
    }
    // 普通对照确实能生成后继，避免把空后继误判成停止策略。
    life::rules::despawn(h.world, ordinaryControl, DespawnReason::Interrupted);
    h.tickWorld();
    REQUIRE_FALSE(h.world.ecs().alive(ordinaryControl));
    REQUIRE(birthFacts(h.world, rows[1].id).size() == 1);
    CHECK(fact(h.world, h.self, low.id).rootEffects == captured);
}

TEST_CASE("ability effects: birth callbacks register before stop and cleanup retriggers preserve new same instance work")
{
    SUBCASE("first root birth Buff admits a higher priority INIT before remaining birth work")
    {
        auto rows = effectRows();
        buff_test::Harness h;
        auto low = ability(TriggerPoint::AfterHit, 2);
        low.ops.push_back(roots({rows[0].id, rows[1].id}));
        auto high = ability(TriggerPoint::InitAbility, 3);
        high.ruleId = low.ruleId;
        high.priority = 2;
        high.ops.push_back(roots({rows[2].id}));
        const auto tailAbility = ability(TriggerPoint::InitAbility, 13);
        auto birth = buff_test::makeBuff(buff_test::nextBuffId());
        birth.onEnter = {buff_test::resourceOp(ResourceId::Hp, buff_test::constVal("-5"_fx)), grant(high.id)};
        auto tailBuff = buff_test::makeBuff(buff_test::nextBuffId());
        tailBuff.onEnter = {buff_test::resourceOp(ResourceId::Hp, buff_test::constVal("-11"_fx))};
        const int32_t birthId = h.add(birth);
        const int32_t tailId = h.add(tailBuff);
        rows[0].buffId = {birthId, tailId};
        rows[0].specialabilityId = tailAbility.id;
        EffectOverrides overrides(rows);
        for (const auto& def : {low, high, tailAbility})
            h.addAbility(def);
        buff::rules::admitAbility(h.world, h.self, low.id, h.other);
        const Fixed beforeHp = hp(h.world, h.self);
        h.fire(TriggerPoint::AfterHit);
        const uint32_t serial = fact(h.world, h.self, low.id).serial;
        const auto requests = h.world.ecs().singleton<EventQueue<SpawnRequest>>().items;
        REQUIRE(requests.size() == 2);
        // 缺失的生产者语义先作硬前提，避免当前按引用遍历的队列进入重入扩容。
        REQUIRE(requests.front().abilityRootCreator.holder == h.self);
        REQUIRE(requests.front().abilityRootCreator.serial == serial);
        REQUIRE(requests.front().source.creatorKind == EffectCreatorKind::Capability);
        effect::rules::spawnFromRole(h.world, h.self, rows[3].id, {});
        h.tickWorld();
        const auto firstBirth = birthFacts(h.world, rows[0].id);
        REQUIRE(firstBirth.size() == 1);
        CHECK(fact(h.world, h.self, low.id).rootEffects == firstBirth);
        CHECK_FALSE(h.world.ecs().alive(firstBirth.front()));
        CHECK_FALSE(fact(h.world, h.self, low.id).active);
        CHECK(birthFacts(h.world, rows[1].id).empty());
        CHECK(buff::rules::hasBuff(h.world, h.self, birthId));
        CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, tailId));
        CHECK(count(h.world, h.self, tailAbility.id) == 0);
        CHECK(hp(h.world, h.self) == beforeHp - "10"_fx);
        const auto highBirth = birthFacts(h.world, rows[2].id);
        REQUIRE(highBirth.size() == 1);
        CHECK(fact(h.world, h.self, high.id).rootEffects == highBirth);
        CHECK(h.world.ecs().alive(highBirth.front()));
        REQUIRE(birthFacts(h.world, rows[3].id).size() == 1);
        CHECK(h.world.ecs().alive(birthFacts(h.world, rows[3].id).front()));
    }
    SUBCASE("configured Buff removal emits RemoveBuff and retriggers the same serial during old stop")
    {
        const auto rows = effectRows();
        EffectOverrides overrides(rows);
        buff_test::Harness h;
        auto cleanup = buff_test::makeBuff(buff_test::nextBuffId());
        cleanup.admission.target = 1;
        cleanup.onExit = {buff_test::resourceOp(ResourceId::Hp, buff_test::constVal("-2"_fx))};
        const int32_t cleanupId = h.add(cleanup);
        auto low = ability(TriggerPoint::AfterHit, 3);
        low.events.push_back(TriggerPoint::RemoveBuff);
        low.ops.push_back(roots({rows[0].id, rows[1].id}));
        low.ops.push_back(apply(cleanupId));
        auto high = ability(TriggerPoint::BeforeHit, 5);
        high.ruleId = low.ruleId;
        high.priority = 2;
        high.ops.push_back(roots({rows[2].id}));
        for (const auto& def : {low, high})
        {
            h.addAbility(def);
            buff::rules::admitAbility(h.world, h.self, def.id, h.other);
        }
        const Fixed beforeHp = hp(h.world, h.self);
        h.fire(TriggerPoint::AfterHit);
        h.tickWorld();
        const auto old = fact(h.world, h.self, low.id);
        REQUIRE(old.rootEffects.size() == 2);
        REQUIRE(buff::rules::hasBuff(h.world, h.self, cleanupId));
        uint32_t oldBuffSerial = 0;
        {
            const auto* cleanupInstance = buff_test::findBuff(h.world, h.self, cleanupId);
            REQUIRE(cleanupInstance != nullptr);
            oldBuffSerial = cleanupInstance->serial;
        }
        h.fire(TriggerPoint::AfterHit);
        REQUIRE(pending(h.world, h.self, old.serial).size() == 2);
        h.fire(TriggerPoint::BeforeHit);
        CHECK(fact(h.world, h.self, low.id).serial == old.serial);
        CHECK(fact(h.world, h.self, low.id).active);
        CHECK(fact(h.world, h.self, low.id).rootEffects == old.rootEffects);
        CHECK(hp(h.world, h.self) == beforeHp - "16"_fx);
        REQUIRE(buff_test::findBuff(h.world, h.self, cleanupId) != nullptr);
        CHECK(buff_test::findBuff(h.world, h.self, cleanupId)->serial != oldBuffSerial);
        // 旧的两项已取消；同一 holder+serial 的新两项必须保留，不借用激活代号。
        const auto survivingRequests = pending(h.world, h.self, old.serial);
        REQUIRE(survivingRequests.size() == 2);
        CHECK(survivingRequests[0].configId == rows[0].id);
        CHECK(survivingRequests[1].configId == rows[1].id);
        const auto before = effects(h.world);
        h.tickWorld();
        const auto born = bornSince(h.world, before);
        REQUIRE(born.size() == 3);
        auto expected = old.rootEffects;
        expected.insert(expected.end(), born.begin(), born.begin() + 2);
        CHECK(fact(h.world, h.self, low.id).rootEffects == expected);
        CHECK(fact(h.world, h.self, high.id).rootEffects == std::vector<Entity>{born.back()});
        for (const Entity root : old.rootEffects)
            CHECK_FALSE(h.world.ecs().alive(root));
        for (const Entity root : born)
            CHECK(h.world.ecs().alive(root));
    }
}

TEST_CASE("ability effects: birth stop preserves queued work ahead of cleanup and recycles roots in registration order")
{
    auto rows = effectRows();
    buff_test::Harness h;
    auto low = ability(TriggerPoint::AfterHit);
    auto high = ability(TriggerPoint::InitAbility);
    high.ruleId = low.ruleId;
    high.priority = 2;
    high.ops = {roots({rows[2].id})};
    auto cleanup = buff_test::makeBuff(buff_test::nextBuffId());
    cleanup.admission.target = 1;
    cleanup.onExit = {roots({rows[3].id})};
    const int32_t cleanupId = h.add(cleanup);
    low.ops = {apply(cleanupId), roots({rows[1].id, rows[0].id, rows[1].id})};
    auto birth = buff_test::makeBuff(buff_test::nextBuffId());
    birth.onEnter = {grant(high.id)};
    const int32_t tailId = h.add(buff_test::makeBuff(buff_test::nextBuffId()));
    // 特效片段没有 clipBuffs，首片段进入后由第一个出生 Buff 同步抢停。
    const auto& clips = conf::Config::instance().table<EffectClipDef>();
    REQUIRE_FALSE(clips.empty());
    rows[0].clips = {clips.front().id};
    rows[0].buffId = {h.add(birth), tailId};
    rows[0].nextEffectId = rows[1].nextEffectId = rows[2].nextEffectId = rows[3].id;
    EffectOverrides overrides(rows);
    h.addAbility(low);
    h.addAbility(high);
    buff::rules::admitAbility(h.world, h.self, low.id, h.other);
    h.fire(TriggerPoint::AfterHit);
    REQUIRE(buff::rules::hasBuff(h.world, h.self, cleanupId));
    effect::rules::spawnFromRole(h.world, h.self, rows[2].id, {});
    life::rules::spawnFlush(h.world, SpawnStage::RoleTimeline);

    auto& ecs = h.world.ecs();
    const auto born = ecs.singleton<EventQueue<SpawnEvent>>().items;
    REQUIRE(born.size() == 5);
    CHECK(born[0].configId == rows[1].id);
    CHECK(born[1].configId == rows[0].id);
    CHECK(born[2].configId == rows[2].id);
    CHECK(born[2].ordinal == 1);
    CHECK(born[3].configId == rows[3].id);
    CHECK(born[4].configId == rows[2].id);
    CHECK(born[4].ordinal == 2);
    CHECK(fact(h.world, h.self, low.id).rootEffects == (std::vector<Entity>{born[0].entity, born[1].entity}));
    CHECK(fact(h.world, h.self, high.id).rootEffects == std::vector<Entity>{born[4].entity});
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, tailId));
    CHECK_FALSE(buff::rules::hasBuff(h.world, h.self, cleanupId));

    // 普通请求和新根同配置，仅普通请求在这里回收并派生一个后继。
    life::rules::despawn(h.world, born[2].entity, DespawnReason::Interrupted);
    runDespawn(h.world);
    const auto& retired = ecs.singleton<EventQueue<DespawnEvent>>().items;
    REQUIRE(retired.size() == 3);
    for (size_t i = 0; i < retired.size(); ++i)
        CHECK(retired[i].entity == born[i].entity);
    CHECK(retired[1].clipId == rows[0].clips.front());
    const auto& children = ecs.singleton<EventQueue<SpawnRequest>>().items;
    REQUIRE(children.size() == 1);
    CHECK(children.front().configId == rows[3].id);
    CHECK(children.front().source.creatorKind == EffectCreatorKind::Ordinary);
    CHECK(ecs.alive(born[3].entity));
    CHECK(ecs.alive(born[4].entity));
}

TEST_CASE("ability effects: expiry disposes roots and pending work while natural spine timeout preserves both and Buffs")
{
    SUBCASE("expiry before delivery cancels pending roots without configured Buff cleanup")
    {
        auto rows = effectRows();
        rows[0].nextEffectId = rows[1].id;
        EffectOverrides overrides(rows);
        buff_test::Harness h;
        auto boundDef = buff_test::makeBuff(buff_test::nextBuffId());
        boundDef.admission.target = 1;
        const int32_t bound = h.add(boundDef);
        auto def = ability(TriggerPoint::AfterHit, 2);
        def.endedType = 1;
        def.endedValue = kLogicDtMs / "1000"_fx / "2"_fx;
        def.ops.push_back(roots({rows[0].id}));
        def.ops.push_back(apply(bound));
        h.addAbility(def);
        buff::rules::admitAbility(h.world, h.self, def.id, h.other);
        h.fire(TriggerPoint::AfterHit);
        const uint32_t serial = fact(h.world, h.self, def.id).serial;
        REQUIRE(fact(h.world, h.self, def.id).active);
        REQUIRE(h.world.ecs().singleton<EventQueue<SpawnRequest>>().items.size() == 1);
        REQUIRE(buff::rules::hasBuff(h.world, h.self, bound));
        h.tickWorld();
        CHECK(count(h.world, h.self, def.id) == 0);
        CHECK(pending(h.world, h.self, serial).empty());
        CHECK(birthFacts(h.world, rows[0].id).empty());
        CHECK(birthFacts(h.world, rows[1].id).empty());
        CHECK(effects(h.world).empty());
        CHECK(buff::rules::hasBuff(h.world, h.self, bound));
    }
    SUBCASE("expiry after birth retains ordinary successor policy but cancels outstanding roots")
    {
        auto rows = effectRows();
        rows[0].nextEffectId = rows[1].id;
        EffectOverrides overrides(rows);
        buff_test::Harness h;
        auto boundDef = buff_test::makeBuff(buff_test::nextBuffId());
        boundDef.admission.target = 1;
        const int32_t bound = h.add(boundDef);
        const Fixed seconds = kLogicDtMs / "1000"_fx;
        auto def = ability(TriggerPoint::AfterHit);
        def.endedType = 1;
        def.endedValue = seconds * "3"_fx;
        def.ops = {roots({rows[0].id}), apply(bound)};
        h.addAbility(def);
        buff::rules::admitAbility(h.world, h.self, def.id, h.other);
        h.fire(TriggerPoint::AfterHit);
        h.tickWorld();
        const auto live = fact(h.world, h.self, def.id);
        REQUIRE(live.rootEffects.size() == 1);
        REQUIRE(h.world.ecs().alive(live.rootEffects.front()));
        REQUIRE(h.world.ecs().get<EffectInfoComponent>(live.rootEffects.front()).next);
        h.tickWorld();
        REQUIRE(fact(h.world, h.self, def.id).endLeft == seconds);
        h.fire(TriggerPoint::AfterHit);
        REQUIRE(pending(h.world, h.self, live.serial).size() == 1);
        h.tickWorld();
        CHECK(count(h.world, h.self, def.id) == 0);
        CHECK_FALSE(h.world.ecs().alive(live.rootEffects.front()));
        CHECK(birthFacts(h.world, rows[0].id).empty());
        const auto successor = birthFacts(h.world, rows[1].id);
        REQUIRE(successor.size() == 1);
        CHECK(h.world.ecs().alive(successor.front()));
        CHECK(h.world.ecs().get<EffectInfoComponent>(successor.front()).creatorKind == EffectCreatorKind::Capability);
        CHECK(buff::rules::hasBuff(h.world, h.self, bound));
    }
    SUBCASE("inactive existing creator still receives pending delivery after positive natural timeout")
    {
        const auto rows = effectRows();
        EffectOverrides overrides(rows);
        buff_test::Harness h;
        auto boundDef = buff_test::makeBuff(buff_test::nextBuffId());
        boundDef.admission.target = 1;
        const int32_t bound = h.add(boundDef);
        auto def = ability(TriggerPoint::AfterHit);
        def.presentation.spineInterval = 1;
        def.ops = {roots({rows[0].id}), apply(bound)};
        auto high = ability(TriggerPoint::BeforeHit, 3);
        high.ruleId = def.ruleId;
        high.priority = 2;
        for (const auto& row : {def, high})
        {
            h.addAbility(row);
            buff::rules::admitAbility(h.world, h.self, row.id, h.other);
        }
        h.fire(TriggerPoint::AfterHit);
        h.tickWorld();
        const auto live = fact(h.world, h.self, def.id);
        REQUIRE(live.active);
        REQUIRE(live.spineElapsed > Fixed{});
        REQUIRE(live.rootEffects.size() == 1);
        h.fire(TriggerPoint::AfterHit);
        REQUIRE(pending(h.world, h.self, live.serial).size() == 1);
        // 公开计时入口可在下一次整帧交付前观察超时；不声称与即时创建有相同出生时序。
        for (int step = 0; step < 128 && fact(h.world, h.self, def.id).active; ++step)
            h.tickBuff();
        REQUIRE_FALSE(fact(h.world, h.self, def.id).active);
        CHECK(fact(h.world, h.self, def.id).spineElapsed == Fixed{});
        CHECK(fact(h.world, h.self, def.id).rootEffects == live.rootEffects);
        CHECK(h.world.ecs().alive(live.rootEffects.front()));
        CHECK(buff::rules::hasBuff(h.world, h.self, bound));
        REQUIRE(pending(h.world, h.self, live.serial).size() == 1);
        h.fire(TriggerPoint::BeforeHit);
        CHECK_FALSE(fact(h.world, h.self, def.id).active);
        CHECK(fact(h.world, h.self, high.id).active);
        CHECK(buff::rules::hasBuff(h.world, h.self, bound));
        REQUIRE(pending(h.world, h.self, live.serial).size() == 1);
        const auto before = effects(h.world);
        h.tickWorld();
        const auto born = bornSince(h.world, before);
        REQUIRE(born.size() == 1);
        auto expected = live.rootEffects;
        expected.push_back(born.front());
        CHECK(fact(h.world, h.self, def.id).rootEffects == expected);
        CHECK_FALSE(fact(h.world, h.self, def.id).active);
        CHECK(buff::rules::hasBuff(h.world, h.self, bound));
    }
}

TEST_CASE("ability effects: recovery relinquishes the whole missing root group and uses the retained target generation")
{
    SUBCASE("any missing root recreates the group from a rejected member target")
    {
        for (const size_t lostIndex : {size_t{0}, size_t{1}})
            for (const int targetKind : {0, 1, 2})
            {
                INFO("lost=" << lostIndex << " target=" << targetKind << " (live, dead present, recycled)");
                const auto rows = effectRows();
                EffectOverrides overrides(rows);
                buff_test::Harness h;
                const Entity retained = buff_test::spawnActor(h.world, 4, 4, 2);
                h.world.ecs().get<TransformComponent>(retained).position = {"400"_fx, "20"_fx, "600"_fx};
                h.world.ecs().get<ComboMeterComponent>(h.self).grade = 2;
                auto def = ability(TriggerPoint::AfterHit);
                // 源 effectCheck 只在活动、CD 已就绪、默认 CD/周期均为 -1 时运行。
                def.cd = "-1"_fx;
                Predicate gate;
                gate.kind = PredKind::Misc;
                gate.sourceId = 2;
                gate.subKind = static_cast<int32_t>(MiscCheck::ComboEval);
                gate.hasMin = true;
                gate.min = "2"_fx;
                def.conditions = {gate};
                def.ops = {roots({rows[0].id, rows[1].id}, 3)};
                h.addAbility(def);
                buff::rules::admitAbility(h.world, h.self, def.id, h.other);
                BuffContext event;
                event.target = h.other;
                h.fire(TriggerPoint::AfterHit, event);
                REQUIRE(h.world.ecs().singleton<EventQueue<SpawnRequest>>().items.size() == 2);
                // 尚无任何物化根，公开推进不能把待交付状态误认为丢失。
                h.tickBuff(2);
                CHECK(fact(h.world, h.self, def.id).rootEffects.empty());
                CHECK(h.world.ecs().singleton<EventQueue<SpawnRequest>>().items.size() == 2);
                const auto before = effects(h.world);
                h.tickWorld();
                const auto original = bornSince(h.world, before);
                REQUIRE(original.size() == 2);
                REQUIRE(fact(h.world, h.self, def.id).rootEffects == original);
                const Entity survivor = original[1 - lostIndex];
                // 当前规范 Health.dead 是更新门控；不复制显示层采样的死亡缓存。
                h.world.ecs().get<HealthComponent>(h.self).dead = true;
                life::rules::despawn(h.world, original[lostIndex], DespawnReason::Interrupted);
                h.tickWorld();
                REQUIRE_FALSE(h.world.ecs().alive(original[lostIndex]));
                REQUIRE(h.world.ecs().alive(survivor));
                CHECK(fact(h.world, h.self, def.id).rootEffects == original);
                const Entity replacement = ordinary(h.world, h.self, rows[lostIndex].id);
                REQUIRE(replacement.index() == original[lostIndex].index());
                REQUIRE(replacement.generation() != original[lostIndex].generation());
                h.world.ecs().get<ComboMeterComponent>(h.self).grade = 0;
                event.target = retained;
                h.fire(TriggerPoint::AfterHit, event);
                REQUIRE(fact(h.world, h.self, def.id).target == retained);
                CHECK(fact(h.world, h.self, def.id).rootEffects == original);
                CHECK(h.world.ecs().singleton<EventQueue<SpawnRequest>>().empty());
                const auto retainedTransform = h.world.ecs().get<TransformComponent>(retained);
                Entity recycledTarget;
                if (targetKind == 1)
                    h.world.ecs().get<HealthComponent>(retained).dead = true;
                if (targetKind == 2)
                {
                    // 出生/授予事实已在前帧消费，才有意直接回收目标槽位。
                    h.world.ecs().destroy(retained);
                    h.world.ecs().flushDestroyed();
                    REQUIRE_FALSE(h.world.ecs().alive(retained));
                    recycledTarget = buff_test::spawnActor(h.world, 4, 4, 2);
                    REQUIRE(recycledTarget.index() == retained.index());
                    REQUIRE(recycledTarget.generation() != retained.generation());
                    h.world.ecs().get<TransformComponent>(recycledTarget).position = {"-900"_fx, Fixed{}, "-800"_fx};
                }
                h.world.ecs().get<HealthComponent>(h.self).dead = false;
                const auto beforeRecovery = effects(h.world);
                for (int step = 0; step < 3 && fact(h.world, h.self, def.id).rootEffects == original; ++step)
                    h.tickWorld();
                const auto recovered = fact(h.world, h.self, def.id);
                REQUIRE(recovered.rootEffects != original);
                CHECK(recovered.target == retained);
                CHECK(recovered.active);
                CHECK(h.world.ecs().alive(survivor));
                CHECK(h.world.ecs().alive(replacement));
                const auto newRoots = bornSince(h.world, beforeRecovery);
                if (targetKind == 2)
                {
                    CHECK(recovered.rootEffects.empty());
                    CHECK(newRoots.empty());
                    CHECK(h.world.ecs().alive(recycledTarget));
                }
                else
                {
                    REQUIRE(newRoots.size() == 2);
                    CHECK(recovered.rootEffects == newRoots);
                    CHECK(std::find(recovered.rootEffects.begin(), recovered.rootEffects.end(), survivor) == recovered.rootEffects.end());
                    for (size_t index = 0; index < newRoots.size(); ++index)
                    {
                        REQUIRE(h.world.ecs().alive(newRoots[index]));
                        CHECK(h.world.ecs().get<EffectInfoComponent>(newRoots[index]).configId == rows[index].id);
                        CHECK(h.world.ecs().get<EffectInfoComponent>(newRoots[index]).owner == h.self);
                        const auto transform = h.world.ecs().get<TransformComponent>(newRoots[index]);
                        CHECK(transform.position.x == retainedTransform.position.x + "7"_fx);
                        // 出生先解析目标高度，再执行同帧位移；此处核对出生坐标。
                        const auto displacement = h.world.ecs().get<DisplacementComponent>(newRoots[index]);
                        CHECK(displacement.elapsedMs == h.world.ecs().singleton<WorldClock>().dtMs * displacement.extraTimeScale);
                        CHECK(transform.position.y - displacement.offset.y == retainedTransform.position.y);
                        CHECK(transform.position.z == retainedTransform.position.z + "4"_fx);
                    }
                    if (targetKind == 1)
                    {
                        REQUIRE(h.world.ecs().alive(retained));
                        CHECK(h.world.ecs().get<HealthComponent>(retained).dead);
                    }
                }
                const auto settled = recovered.rootEffects;
                const auto settledEffects = effects(h.world);
                h.tickWorld(2);
                CHECK(fact(h.world, h.self, def.id).rootEffects == settled);
                CHECK(effects(h.world) == settledEffects);
                CHECK(h.world.ecs().alive(survivor));
            }
    }
    SUBCASE("recovery detaches matching pending registrations and keeps an ordinary identical request")
    {
        const auto rows = effectRows();
        EffectOverrides overrides(rows);
        buff_test::Harness h;
        auto def = ability(TriggerPoint::AfterHit);
        def.cd = "-1"_fx;
        def.ops = {roots({rows[0].id, rows[1].id})};
        h.addAbility(def);
        buff::rules::admitAbility(h.world, h.self, def.id, h.other);
        h.fire(TriggerPoint::AfterHit);
        h.tickWorld();
        const auto original = fact(h.world, h.self, def.id);
        REQUIRE(original.rootEffects.size() == 2);
        h.world.ecs().get<HealthComponent>(h.self).dead = true;
        life::rules::despawn(h.world, original.rootEffects.front(), DespawnReason::Interrupted);
        h.tickWorld();
        REQUIRE_FALSE(h.world.ecs().alive(original.rootEffects.front()));
        REQUIRE(h.world.ecs().alive(original.rootEffects.back()));
        h.world.ecs().get<HealthComponent>(h.self).dead = false;
        h.fire(TriggerPoint::AfterHit);
        REQUIRE(pending(h.world, h.self, original.serial).size() == 2);
        effect::rules::spawnFromRole(h.world, h.self, rows[0].id, {});
        REQUIRE(h.world.ecs().singleton<EventQueue<SpawnRequest>>().items.size() == 3);
        // 原有根组已丢失，恢复必须同时放弃旧的待登记项；普通请求保留原队列位置。
        h.tickBuff();
        REQUIRE(fact(h.world, h.self, def.id).rootEffects.empty());
        REQUIRE(pending(h.world, h.self, original.serial).size() == 2);
        const auto requests = h.world.ecs().singleton<EventQueue<SpawnRequest>>().items;
        REQUIRE(requests.size() == 3);
        CHECK(requests.front().abilityRootCreator.serial == 0);
        CHECK(requests[1].abilityRootCreator.serial == original.serial);
        CHECK(requests[2].abilityRootCreator.serial == original.serial);
        h.tickBuff();
        CHECK(h.world.ecs().singleton<EventQueue<SpawnRequest>>().items.size() == 3);
        const auto before = effects(h.world);
        h.tickWorld();
        const auto born = bornSince(h.world, before);
        REQUIRE(born.size() == 3);
        const std::vector<Entity> expected{born[1], born[2]};
        CHECK(fact(h.world, h.self, def.id).rootEffects == expected);
        CHECK(h.world.ecs().get<EffectInfoComponent>(born.front()).creatorKind == EffectCreatorKind::Ordinary);
        CHECK(h.world.ecs().alive(original.rootEffects.back()));
        CHECK(std::find(expected.begin(), expected.end(), original.rootEffects.back()) == expected.end());
        CHECK(pending(h.world, h.self, original.serial).empty());
    }
    SUBCASE("zero default cooldown or zero interval does not gain source effectCheck eligibility")
    {
        for (const bool zeroCooldown : {false, true})
        {
            const auto rows = effectRows();
            EffectOverrides overrides(rows);
            buff_test::Harness h;
            auto def = ability(TriggerPoint::AfterHit);
            def.cd = zeroCooldown ? Fixed{} : "-1"_fx;
            def.intervalSec = zeroCooldown ? "-1"_fx : Fixed{};
            def.ops = {roots({rows[0].id, rows[1].id})};
            h.addAbility(def);
            buff::rules::admitAbility(h.world, h.self, def.id, h.other);
            h.fire(TriggerPoint::AfterHit);
            h.tickWorld();
            const auto old = fact(h.world, h.self, def.id);
            REQUIRE(old.rootEffects.size() == 2);
            life::rules::despawn(h.world, old.rootEffects.front(), DespawnReason::Interrupted);
            h.tickWorld(3);
            CHECK(fact(h.world, h.self, def.id).rootEffects == old.rootEffects);
            CHECK_FALSE(h.world.ecs().alive(old.rootEffects.front()));
            CHECK(h.world.ecs().alive(old.rootEffects.back()));
            CHECK(effects(h.world).size() == 1);
        }
    }
}

TEST_CASE("ability effects: Capability successors and reused combat hit effects inherit classification without root ownership")
{
    auto rows = effectRows();
    const int32_t hit = damagingHit();
    rows[0].hitId = hit;
    rows[0].nextEffectId = rows[1].id;
    rows[0].hitEffectIds = {rows[2].id};
    rows[3].hitId = hit;
    rows[3].hitEffectIds = {rows[2].id};
    EffectOverrides overrides(rows);
    buff_test::Harness h;
    buff_test::BuffDefGuard buffs;
    const Entity attacker = actor(h.world, EntityCamp::Our);
    const Entity target = actor(h.world, EntityCamp::Enemy);
    combatResources(h.world, attacker, target);
    armor(h.world, target, buffs);
    auto def = ability(TriggerPoint::AfterCrazy);
    def.ops = {roots({rows[0].id, rows[0].id}, 3)};
    h.addAbility(def);
    buff::rules::admitAbility(h.world, attacker, def.id, attacker);
    BuffContext event;
    event.target = target;
    buff::rules::fire(h.world, attacker, TriggerPoint::AfterCrazy, event);
    const auto before = effects(h.world);
    h.tickWorld();
    const auto created = bornSince(h.world, before);
    REQUIRE(created.size() == 2);
    REQUIRE(fact(h.world, attacker, def.id).rootEffects == created);
    const Entity root = created.front();
    CHECK(h.world.ecs().get<EffectInfoComponent>(root).owner == attacker);
    CHECK(h.world.ecs().get<TransformComponent>(root).position.x ==
          h.world.ecs().get<TransformComponent>(target).position.x + "7"_fx);
    REQUIRE(h.world.ecs().get<EffectInfoComponent>(root).creatorKind == EffectCreatorKind::Capability);
    const Entity firstOrdinary = ordinary(h.world, attacker, rows[3].id);
    REQUIRE(h.world.ecs().get<EffectInfoComponent>(firstOrdinary).creatorKind == EffectCreatorKind::Ordinary);
    Fixed beforeHp = hp(h.world, target);
    contact(h.world, firstOrdinary, target);
    h.tickWorld();
    REQUIRE(h.world.ecs().get<HitTrackerComponent>(firstOrdinary).hitCount == 1);
    REQUIRE(hp(h.world, target) < beforeHp);
    const auto sparks = birthFacts(h.world, rows[2].id);
    REQUIRE(sparks.size() == 1);
    const Entity spark = sparks.front();
    REQUIRE(h.world.ecs().alive(spark));
    CHECK(h.world.ecs().get<EffectInfoComponent>(spark).hitEntity == target);
    CHECK(h.world.ecs().get<EffectInfoComponent>(spark).creatorKind == EffectCreatorKind::Ordinary);
    beforeHp = hp(h.world, target);
    contact(h.world, root, target);
    h.tickWorld();
    REQUIRE(h.world.ecs().get<HitTrackerComponent>(root).hitCount == 1);
    REQUIRE(hp(h.world, target) < beforeHp);
    REQUIRE(h.world.ecs().alive(spark));
    CHECK(birthFacts(h.world, rows[2].id).empty());
    CHECK(h.world.ecs().get<EffectInfoComponent>(spark).creatorKind == EffectCreatorKind::Capability);
    CHECK(fact(h.world, attacker, def.id).rootEffects == created);
    const Entity nextOrdinary = ordinary(h.world, attacker, rows[3].id);
    beforeHp = hp(h.world, target);
    contact(h.world, nextOrdinary, target);
    h.tickWorld();
    REQUIRE(h.world.ecs().get<HitTrackerComponent>(nextOrdinary).hitCount == 1);
    REQUIRE(hp(h.world, target) < beforeHp);
    CHECK(birthFacts(h.world, rows[2].id).empty());
    REQUIRE(h.world.ecs().alive(spark));
    CHECK(h.world.ecs().get<EffectInfoComponent>(spark).creatorKind == EffectCreatorKind::Ordinary);
    // 新目标上的第一次 Capability 命中也必须给新建火花分类，不能只覆盖复用分支。
    const Entity otherTarget = actor(h.world, EntityCamp::Enemy);
    combatResources(h.world, attacker, otherTarget);
    armor(h.world, otherTarget, buffs);
    beforeHp = hp(h.world, otherTarget);
    contact(h.world, created.back(), otherTarget);
    h.tickWorld();
    REQUIRE(h.world.ecs().get<HitTrackerComponent>(created.back()).hitCount == 1);
    REQUIRE(hp(h.world, otherTarget) < beforeHp);
    const auto capabilitySparks = birthFacts(h.world, rows[2].id);
    REQUIRE(capabilitySparks.size() == 1);
    REQUIRE(h.world.ecs().alive(capabilitySparks.front()));
    CHECK(h.world.ecs().get<EffectInfoComponent>(capabilitySparks.front()).creatorKind == EffectCreatorKind::Capability);
    CHECK(fact(h.world, attacker, def.id).rootEffects == created);
    life::rules::despawn(h.world, root, DespawnReason::Interrupted);
    h.tickWorld();
    CHECK_FALSE(h.world.ecs().alive(root));
    const auto successors = birthFacts(h.world, rows[1].id);
    REQUIRE(successors.size() == 1);
    REQUIRE(h.world.ecs().alive(successors.front()));
    CHECK(h.world.ecs().get<EffectInfoComponent>(successors.front()).creatorKind == EffectCreatorKind::Capability);
    CHECK(fact(h.world, attacker, def.id).rootEffects == created);
    CHECK(h.world.ecs().alive(spark));
}

TEST_CASE("ability effects: Combat scopes current holder critical through Buff callbacks and suppresses only Capability Ability AfterHit")
{
    for (const bool capability : {false, true})
        for (const bool crit : {false, true})
        {
            INFO("capability=" << capability << " critical=" << crit);
            auto rows = effectRows();
            rows[0].hitId = damagingHit();
            EffectOverrides overrides(rows);
            buff_test::Harness h;
            h.policy.crit = crit ? Fixed{} : "101"_fx;
            buff_test::BuffDefGuard buffs;
            const Entity attacker = actor(h.world, EntityCamp::Our);
            const Entity target = actor(h.world, EntityCamp::Enemy);
            combatResources(h.world, attacker, target);
            armor(h.world, target, buffs);
            auto resources = buff_test::makeBuff(buff_test::nextBuffId());
            resources.persistent = {buff_test::statOp(BuffStat::MpRecoveryScale, buff_test::constVal("-1"_fx))};
            const int32_t resourcesId = buffs.add(std::move(resources));
            for (const Entity entity : {attacker, target})
            {
                buff::rules::admit(h.world, entity, resourcesId);
                REQUIRE(h.world.ecs().get<StatsComponent>(entity).finalStat(BuffStat::MpRecoveryScale) == Fixed{});
            }
            auto after = ability(TriggerPoint::AfterHit);
            after.ops = {buff_test::resourceOp(ResourceId::Mp, buff_test::constVal("-5"_fx))};
            auto critAfter = ability(TriggerPoint::AfterHit);
            critAfter.events = {TriggerPoint::AfterHit, TriggerPoint::AbilityTime, TriggerPoint::GetUp};
            critAfter.conditions = {critical(true)};
            critAfter.ops = {buff_test::resourceOp(ResourceId::Mp, buff_test::constVal("-7"_fx))};
            auto before = ability(TriggerPoint::BeforeHit);
            before.conditions = {critical(true)};
            before.ops = {buff_test::resourceOp(ResourceId::Mp, buff_test::constVal("-13"_fx))};
            auto nested = ability(TriggerPoint::InitAbility);
            nested.subType = -1;
            nested.conditions = {critical(true)};
            nested.ops = {buff_test::resourceOp(ResourceId::Mp, buff_test::constVal("-11"_fx))};
            auto beforeNested = nested;
            beforeNested.id = buff_test::nextAbilityId();
            beforeNested.ruleId = beforeNested.id;
            auto receiverAbility = ability(TriggerPoint::AfterToBeHit);
            receiverAbility.conditions = {critical(true)};
            receiverAbility.ops = {buff_test::resourceOp(ResourceId::Mp, buff_test::constVal("-23"_fx))};
            for (const auto& def : {after, critAfter, before, nested, beforeNested, receiverAbility})
                h.addAbility(def);
            for (const auto& def : {after, critAfter, before})
                buff::rules::admitAbility(h.world, attacker, def.id, attacker);
            buff::rules::admitAbility(h.world, target, receiverAbility.id, target);
            // Buff 事件 Crit 保留真实载荷；嵌套 INIT 自己没有暴击载荷。
            const auto listener = [&](Entity holder, TriggerPoint point, Fixed cost, bool needsCrit, int32_t child) {
                auto def = buff_test::makeBuff(buff_test::nextBuffId());
                def.lifecycle.executeType = 3;
                def.activation.beginOn = point;
                if (needsCrit)
                    def.activation.conditions = {critical(false)};
                def.onBegin = {buff_test::resourceOp(ResourceId::Mp, buff_test::constVal(-cost))};
                if (child > 0)
                    def.onBegin.push_back(grant(child));
                const int32_t id = buffs.add(std::move(def));
                buff::rules::admit(h.world, holder, id);
                REQUIRE(buff_test::findBuff(h.world, holder, id) != nullptr);
                return id;
            };
            const int32_t afterBuff = listener(attacker, TriggerPoint::AfterHit, "2"_fx, false, nested.id);
            const int32_t buffCrit = listener(attacker, TriggerPoint::AfterHit, "3"_fx, true, 0);
            listener(attacker, TriggerPoint::BeforeHit, "29"_fx, false, beforeNested.id);
            listener(target, TriggerPoint::AfterToBeHit, "17"_fx, false, 0);
            listener(target, TriggerPoint::AfterToBeHit, "19"_fx, true, 0);
            auto producer = ability(TriggerPoint::BeforeCrazy);
            producer.ops = {roots({rows[0].id})};
            h.addAbility(producer);
            Entity carrier;
            if (capability)
            {
                buff::rules::admitAbility(h.world, attacker, producer.id, attacker);
                buff::rules::fire(h.world, attacker, TriggerPoint::BeforeCrazy);
                const auto old = effects(h.world);
                h.tickWorld();
                const auto born = bornSince(h.world, old);
                REQUIRE(born.size() == 1);
                carrier = born.front();
                CHECK(fact(h.world, attacker, producer.id).rootEffects == born);
                CHECK(h.world.ecs().get<EffectInfoComponent>(carrier).creatorKind == EffectCreatorKind::Capability);
            }
            else
            {
                carrier = ordinary(h.world, attacker, rows[0].id);
                h.tickWorld();
                CHECK(h.world.ecs().get<EffectInfoComponent>(carrier).creatorKind == EffectCreatorKind::Ordinary);
            }
            REQUIRE(mp(h.world, attacker) == "1000"_fx);
            REQUIRE(mp(h.world, target) == "1000"_fx);
            REQUIRE_FALSE(h.world.ecs().get<AbilityListComponent>(attacker).hitCritical);
            const Fixed beforeHp = hp(h.world, target);
            contact(h.world, carrier, target);
            h.tickWorld();
            REQUIRE(h.world.ecs().alive(carrier));
            REQUIRE(h.world.ecs().get<HitTrackerComponent>(carrier).hitCount == 1);
            REQUIRE(hp(h.world, target) < beforeHp);
            REQUIRE_FALSE(h.world.ecs().get<HealthComponent>(target).dead);
            size_t impacts = 0;
            for (const auto& event : h.world.ecs().singleton<PresentationEvents>().events)
                if (const auto* hit = std::get_if<HitImpact>(&event.payload); hit && event.entity == target)
                {
                    ++impacts;
                    CHECK(hit->critical == crit);
                }
            REQUIRE(impacts == 1);
            const Fixed expected = "1000"_fx - "29"_fx - "2"_fx - (crit ? "14"_fx : Fixed{}) -
                                   (capability ? Fixed{} : "5"_fx) - (crit && !capability ? "7"_fx : Fixed{});
            CHECK(mp(h.world, attacker) == expected);
            CHECK(mp(h.world, target) == "1000"_fx - "17"_fx - (crit ? "19"_fx : Fixed{}));
            REQUIRE(buff_test::findBuff(h.world, attacker, afterBuff) != nullptr);
            CHECK(buff_test::findBuff(h.world, attacker, afterBuff)->active);
            CHECK(buff_test::findBuff(h.world, attacker, afterBuff)->critical == crit);
            REQUIRE(buff_test::findBuff(h.world, attacker, buffCrit) != nullptr);
            CHECK(buff_test::findBuff(h.world, attacker, buffCrit)->active == crit);
            REQUIRE(count(h.world, attacker, nested.id) == 1);
            CHECK(fact(h.world, attacker, nested.id).active == crit);
            REQUIRE(count(h.world, attacker, beforeNested.id) == 1);
            CHECK_FALSE(fact(h.world, attacker, beforeNested.id).active);
            CHECK_FALSE(fact(h.world, attacker, before.id).active);
            CHECK_FALSE(fact(h.world, target, receiverAbility.id).active);
            CHECK_FALSE(h.world.ecs().get<AbilityListComponent>(attacker).hitCritical);
            CHECK_FALSE(h.world.ecs().get<AbilityListComponent>(target).hitCritical);

            // 手动事件载荷可被普通 Buff 消费，但不是命中作用域或最近暴击记忆。
            const Fixed afterContact = mp(h.world, attacker);
            BuffContext outside;
            outside.target = target;
            outside.critical = true;
            buff::rules::fire(h.world, attacker, TriggerPoint::AfterHit, outside);
            CHECK(mp(h.world, attacker) == afterContact - "10"_fx);
            CHECK(count(h.world, attacker, nested.id) == 2);
            CHECK_FALSE(h.world.ecs().get<AbilityListComponent>(attacker).hitCritical);
            const Fixed neutralMp = mp(h.world, attacker);
            buff::rules::admitAbility(h.world, attacker, nested.id, attacker);
            CHECK(count(h.world, attacker, nested.id) == 3);
            buff::rules::fireAbility(h.world, attacker, critAfter.id, TriggerPoint::AbilityTime);
            buff::rules::fire(h.world, attacker, TriggerPoint::GetUp);
            h.tickWorld();
            CHECK(mp(h.world, attacker) == neutralMp);
            CHECK_FALSE(h.world.ecs().get<AbilityListComponent>(attacker).hitCritical);
        }
}

TEST_CASE("ability effects: public mixed root history and outstanding delivery continue canonically through clone and snapshot")
{
    const auto rows = effectRows();
    EffectOverrides overrides(rows);
    buff_test::Harness h;
    h.world.setDrawPolicy(nullptr);
    REQUIRE_FALSE(conf::Config::instance().table<SkillDef>().empty());
    const int32_t bound = conf::Config::instance().table<SkillDef>().front().id;
    REQUIRE(bound > 0);
    auto def = ability(TriggerPoint::AfterHit, 2);
    def.bindSkillType = 1;
    def.ops.push_back(roots({rows[0].id, rows[1].id}, 3));
    auto stop = ability(TriggerPoint::BeforeHit, 3);
    stop.ruleId = def.ruleId;
    stop.priority = 2;
    auto expiring = ability(TriggerPoint::AfterCrazy, 5);
    expiring.endedType = 1;
    expiring.endedValue = kLogicDtMs / "1000"_fx / "2"_fx;
    expiring.ops.push_back(roots({rows[3].id}));
    for (const auto& row : {def, stop, expiring})
        h.addAbility(row);
    buff::rules::admitAbility(h.world, h.self, def.id, h.other, bound);
    buff::rules::admitAbility(h.world, h.self, stop.id, h.other);
    BuffContext event;
    event.target = h.other;
    event.skillId = bound;
    h.fire(TriggerPoint::AfterHit, event);
    const auto before = effects(h.world);
    h.tickWorld();
    const auto initialRoots = bornSince(h.world, before);
    REQUIRE(initialRoots.size() == 2);
    REQUIRE(fact(h.world, h.self, def.id).rootEffects == initialRoots);
    life::rules::despawn(h.world, initialRoots.front(), DespawnReason::Interrupted);
    h.tickWorld();
    REQUIRE_FALSE(h.world.ecs().alive(initialRoots.front()));
    REQUIRE(h.world.ecs().alive(initialRoots.back()));
    CHECK(fact(h.world, h.self, def.id).rootEffects == initialRoots);
    h.fire(TriggerPoint::AfterHit, event);
    const auto mixed = fact(h.world, h.self, def.id);
    REQUIRE(mixed.active);
    REQUIRE(mixed.boundSkill == bound);
    REQUIRE(mixed.target == h.other);
    REQUIRE(mixed.rootEffects == initialRoots);
    const auto queued = pending(h.world, h.self, mixed.serial);
    REQUIRE(queued.size() == 2);
    CHECK(queued[0].configId == rows[0].id);
    CHECK(queued[1].configId == rows[1].id);
    for (const auto& request : queued)
        CHECK(request.source.creatorKind == EffectCreatorKind::Capability);
    World cloned = h.world.clone();
    ByteBuffer snapshot;
    h.world.serialize(snapshot);
    CHECK(xxh64(snapshot.data(), snapshot.len()) == h.world.hash());
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    matched(h.world, cloned);
    matched(h.world, restored);
    for (World* branch : {&cloned, &restored})
    {
        CHECK(fact(*branch, h.self, def.id).rootEffects == mixed.rootEffects);
        CHECK(hashCanonical(pending(*branch, h.self, mixed.serial)) == hashCanonical(queued));
    }
    std::vector<Entity> delivered;
    for (int step = 0; step < 5; ++step)
    {
        for (World* branch : {&h.world, &cloned, &restored})
        {
            if (step == 1)
                buff::rules::fire(*branch, h.self, TriggerPoint::BeforeHit, event);
            if (step == 2)
            {
                buff::rules::admitAbility(*branch, h.self, expiring.id, h.other);
                buff::rules::fire(*branch, h.self, TriggerPoint::AfterCrazy, event);
                REQUIRE(pending(*branch, h.self, fact(*branch, h.self, expiring.id).serial).size() == 1);
            }
        }
        matched(h.world, cloned);
        matched(h.world, restored);
        const auto previous = effects(h.world);
        const FrameInput input{h.world.frame() + 1, {}, {}, {}};
        h.world.tick(input);
        cloned.tick(input);
        restored.tick(input);
        matched(h.world, cloned);
        matched(h.world, restored);
        if (step == 0)
        {
            delivered = bornSince(h.world, previous);
            REQUIRE(delivered.size() == 2);
            auto expected = initialRoots;
            expected.insert(expected.end(), delivered.begin(), delivered.end());
            for (World* branch : {&h.world, &cloned, &restored})
            {
                CHECK(fact(*branch, h.self, def.id).rootEffects == expected);
                CHECK(pending(*branch, h.self, mixed.serial).empty());
                for (const Entity root : delivered)
                    CHECK(branch->ecs().alive(root));
            }
            CHECK(delivered.front().index() == initialRoots.front().index());
            CHECK(delivered.front().generation() != initialRoots.front().generation());
        }
        if (step >= 1)
            for (World* branch : {&h.world, &cloned, &restored})
            {
                CHECK_FALSE(fact(*branch, h.self, def.id).active);
                CHECK(fact(*branch, h.self, def.id).boundSkill == bound);
                CHECK(fact(*branch, h.self, def.id).target == h.other);
                CHECK(fact(*branch, h.self, def.id).rootEffects.size() == 4);
                CHECK_FALSE(branch->ecs().alive(initialRoots.back()));
                for (const Entity root : delivered)
                    CHECK_FALSE(branch->ecs().alive(root));
            }
        if (step >= 2)
            for (World* branch : {&h.world, &cloned, &restored})
            {
                CHECK(count(*branch, h.self, expiring.id) == 0);
                CHECK(birthFacts(*branch, rows[3].id).empty());
            }
    }
}
