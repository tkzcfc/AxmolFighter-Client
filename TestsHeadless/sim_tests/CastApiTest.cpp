#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/ai/AiRules.h"

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;
using skill::rules::CastAvailability;

namespace
{
// 独立技能配置使失败原因不依赖内容表的资源数值。
class SkillDefScope
{
public:
    // 测试技能需要同时消耗 MP 和 EP，且受普通受击限制。
    SkillDefScope()
    {
        auto& rows = table();
        SkillDef def;
        def.id = m_id;
        def.type = -1;
        def.costMp = 10;
        def.costEp = 20;
        const auto it = std::lower_bound(rows.begin(), rows.end(), m_id,
                                        [](const SkillDef& row, int32_t id) { return row.id < id; });
        rows.insert(it, def);
    }
    // 撤销临时配置，避免影响后续回归。
    ~SkillDefScope()
    {
        std::erase_if(table(), [this](const SkillDef& row) { return row.id == m_id; });
    }
    int32_t id() const { return m_id; }

private:
    // 避开内容表和其他测试的技能 id。
    int32_t m_id = 99040001;
    // 配置测试沿用已排序表的插入约定。
    static std::vector<SkillDef>& table()
    {
        return const_cast<std::vector<SkillDef>&>(conf::Config::instance().table<SkillDef>());
    }
};

// 固定概率与优先级使候选回退、平级顺序和共享间隔都能独立验证。
class AiDefScope
{
public:
    // 中间槽优先尝试但必定失败，其余槽按原索引顺序继续。
    explicit AiDefScope(int32_t skillId)
    {
        auto& gates = gateTable();
        for (int32_t i = 0; i < 2; ++i)
        {
            SkillAiDef gate;
            gate.id = m_gateId + i;
            gate.prob = i == 0 ? 0 : 100;
            gate.checkCd = i == 0 ? 11 : 22;
            gate.useCount = 2;
            const auto it = std::lower_bound(gates.begin(), gates.end(), gate.id,
                                            [](const SkillAiDef& row, int32_t id) { return row.id < id; });
            gates.insert(it, gate);
        }
        AiDef ai;
        ai.id = m_aiId;
        ai.treeId = 1;
        ai.skillIds = {{skillId}, {skillId}, {skillId}};
        ai.skillPriorityLevel = {{5}, {10}, {5}};
        ai.skillPriorityLevelCd = {{111}, {222}, {333}};
        ai.targetScopeX = {0, 1000};
        ai.targetScopeZ = {0, 1000};
        auto& rows = aiTable();
        const auto it = std::lower_bound(rows.begin(), rows.end(), ai.id,
                                        [](const AiDef& row, int32_t id) { return row.id < id; });
        rows.insert(it, ai);
    }
    // 临时配置不得影响其它 AI 用例。
    ~AiDefScope()
    {
        std::erase_if(aiTable(), [this](const AiDef& row) { return row.id == m_aiId; });
        std::erase_if(gateTable(), [this](const SkillAiDef& row) { return row.id == m_gateId || row.id == m_gateId + 1; });
    }
    int32_t aiId() const { return m_aiId; }
    int32_t failingGateId() const { return m_gateId; }
    int32_t passingGateId() const { return m_gateId + 1; }

private:
    // 测试独占的决策与概率配置 id。
    int32_t m_aiId = 99060001;
    int32_t m_gateId = 99050001;
    // 保持测试配置与运行表相同的排序约定。
    static std::vector<AiDef>& aiTable()
    {
        return const_cast<std::vector<AiDef>&>(conf::Config::instance().table<AiDef>());
    }
    // 概率配置由作用域退出时统一清理。
    static std::vector<SkillAiDef>& gateTable()
    {
        return const_cast<std::vector<SkillAiDef>&>(conf::Config::instance().table<SkillAiDef>());
    }
};

// 构造一个可施放的最小技能，并补齐请求系统读取的组件。
void addSkill(World& world, Entity entity, int32_t configId)
{
    auto& book = world.ecs().get<SkillBookComponent>(entity);
    book.entries = {basicActionKey(conf::EnumBasicAction::Attack)};
    SkillRuntime skill;
    skill.slot = 0;
    skill.configId = configId;
    skill.releaseMax = 1;
    skill.releaseCount = 1;
    book.skills = {skill};
    world.ecs().add(entity, IntentComponent{});
    world.ecs().add(entity, HitStateComponent{});
}

// 计数型准备 Buff：只有触发准备事件才恢复 MP。
int32_t addPrepareBuff(buff_test::Harness& h)
{
    auto def = buff_test::makeBuff(buff_test::nextBuffId());
    def.lifecycle.executeType = 3;
    def.activation.beginOn = TriggerPoint::BeforePrepareSkill;
    def.activation.latchOn = static_cast<int32_t>(BuffHook::Begin);
    def.onBegin.push_back(buff_test::resourceOp(ResourceId::Mp, buff_test::constVal(Fixed::fromInt(10))));
    const int32_t id = h.add(def);
    h.admit(id);
    return id;
}
}  // namespace

TEST_CASE("cast API query reports each rejection without changing the world")
{
    buff_test::Harness h;
    SkillDefScope def;
    addSkill(h.world, h.self, def.id());
    auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
    auto& skill = book.skills.front();
    auto& cast = h.world.ecs().get<SkillCastComponent>(h.self);
    auto& flags = h.world.ecs().get<StatusFlagsComponent>(h.self);
    auto& state = h.world.ecs().get<RoleStateComponent>(h.self);
    auto& health = h.world.ecs().get<HealthComponent>(h.self);
    int32_t index = 0;
    CastAvailability expected = CastAvailability::Ok;
    test::ScopedConfigOverride leafOverride(conf::Config::instance().getById<conf::SkillLeafConfig>(buff_test::baseSkillLeafId()));
    auto& leaf = leafOverride.value();

    SUBCASE("available") {}
    SUBCASE("missing skill")
    {
        index = kNoSkill;
        expected = CastAvailability::NoSkill;
    }
    SUBCASE("already in rage")
    {
        book.entries[0] = basicActionKey(conf::EnumBasicAction::Crazy);
        cast.crazy = true;
        expected = CastAvailability::CrazyActive;
    }
    SUBCASE("casting rage")
    {
        book.entries[0] = basicActionKey(conf::EnumBasicAction::Crazy);
        cast.skill = 0;
        expected = CastAvailability::CrazyCasting;
    }
    SUBCASE("hit restriction")
    {
        state.state = RoleStateId::Hit;
        expected = CastAvailability::HitRestricted;
    }
    SUBCASE("cannot break")
    {
        book.entries[0] = SkillEntryKey{SkillEntryKind::Hotbar, 9};
        skill.leafId = leaf.id;
        leaf.castWhileHit = true;
        state.state = RoleStateId::GetUp;
        expected = CastAvailability::CannotBreak;
    }
    SUBCASE("cannot control")
    {
        flags.add(ExtraState::Stun);
        expected = CastAvailability::CannotControl;
    }
    SUBCASE("silenced")
    {
        flags.add(ExtraState::Silence);
        expected = CastAvailability::Silenced;
    }
    SUBCASE("cooldown")
    {
        skill.releaseCount = 0;
        skill.cd = Fixed::fromInt(1);
        expected = CastAvailability::Cooldown;
    }
    SUBCASE("disabled slot")
    {
        SkillMod mod;
        mod.field = SkillModField::DisableSlot;
        mod.scope = SkillScope::Slots;
        mod.target = book.entries[0];
        mod.value = Fixed::fromInt(1);
        book.mods.push_back(mod);
        expected = CastAvailability::SlotDisabled;
    }
    SUBCASE("insufficient MP")
    {
        health.mp = {};
        expected = CastAvailability::InsufficientMp;
    }
    SUBCASE("insufficient EP")
    {
        health.ep = {};
        expected = CastAvailability::InsufficientEp;
    }
    SUBCASE("AI gate")
    {
        const auto& rows = conf::Config::instance().table<SkillAiDef>();
        REQUIRE_FALSE(rows.empty());
        skill.aiConfigId = rows.front().id;
        skill.aiLoadCd = Fixed::fromInt(1);
        expected = CastAvailability::SkillAiRejected;
    }
    const auto hash = h.world.hash();
    for (int i = 0; i < 3; ++i)
        CHECK(skill::rules::queryCastAvailability(h.world, h.self, index, CastSource::AiDirect) == expected);
    CHECK(h.world.hash() == hash);
    CHECK(h.world.ecs().singleton<EventQueue<CastEvent>>().items.empty());
}

TEST_CASE("castWhileHit follows the leaf on hotbar and command entries")
{
    buff_test::Harness h;
    SkillDefScope def;
    addSkill(h.world, h.self, def.id());
    auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
    test::ScopedConfigOverride leafOverride(conf::Config::instance().getById<conf::SkillLeafConfig>(buff_test::baseSkillLeafId()));
    auto& leaf = leafOverride.value();
    book.skills.front().leafId = leaf.id;
    h.world.ecs().get<RoleStateComponent>(h.self).state = RoleStateId::Hit;
    for (const SkillEntryKey key : {SkillEntryKey{SkillEntryKind::Hotbar, 9},
                                    SkillEntryKey{SkillEntryKind::Hotbar, 2},
                                    SkillEntryKey{SkillEntryKind::Command, static_cast<int32_t>(leaf.id)}})
    {
        book.entries[0] = key;
        leaf.castWhileHit = false;
        CHECK(skill::rules::queryCastAvailability(h.world, h.self, 0, CastSource::PlayerKey) == CastAvailability::HitRestricted);
        leaf.castWhileHit = true;
        CHECK(skill::rules::queryCastAvailability(h.world, h.self, 0, CastSource::PlayerKey) == CastAvailability::Ok);
        CHECK(skill::rules::queryCastAvailability(h.world, h.self, 0, CastSource::Command) == CastAvailability::Ok);
    }
}

TEST_CASE("cast API PVP restriction rejects before preparation")
{
    buff_test::loadAssets();
    SkillDefScope def;
    World world;
    WorldSetup setup;
    setup.pvp = true;
    REQUIRE(world.init(setup));
    const Entity entity = buff_test::spawnActor(world, 1, 2, 4);
    addSkill(world, entity, def.id());
    const auto& leaves = conf::Config::instance().table<conf::SkillLeafConfig>();
    const auto leaf = std::find_if(leaves.begin(), leaves.end(), [](const auto& row) { return row.pvpForbidden; });
    REQUIRE(leaf != leaves.end());
    world.ecs().get<SkillBookComponent>(entity).skills.front().leafId = leaf->id;
    const auto hash = world.hash();
    CHECK(skill::rules::queryCastAvailability(world, entity, 0, CastSource::PlayerKey) == CastAvailability::PvpForbidden);
    CHECK_FALSE(skill::rules::prepareCast(world, entity, 0, CastSource::PlayerKey));
    CHECK(world.hash() == hash);
}

TEST_CASE("cast API query never triggers preparation and prepare queries after buffs")
{
    buff_test::Harness h;
    SkillDefScope def;
    addSkill(h.world, h.self, def.id());
    const int32_t buffId = addPrepareBuff(h);
    auto& health = h.world.ecs().get<HealthComponent>(h.self);
    health.mp = {};
    const auto hash = h.world.hash();
    const auto buffEvents = h.world.ecs().singleton<EventQueue<BuffEvent>>().items.size();
    CHECK(skill::rules::queryCastAvailability(h.world, h.self, 0, CastSource::PlayerKey) == CastAvailability::InsufficientMp);
    CHECK(h.world.hash() == hash);
    CHECK_FALSE(buff_test::findBuff(h.world, h.self, buffId)->latched);
    CHECK(h.world.ecs().singleton<EventQueue<BuffEvent>>().items.size() == buffEvents);
    CHECK(h.world.ecs().singleton<EventQueue<CastEvent>>().items.empty());
    const auto prepared = skill::rules::prepareCast(h.world, h.self, 0, CastSource::PlayerKey, InputKey::Attack);
    REQUIRE(prepared.has_value());
    CHECK(prepared->skillIndex == 0);
    CHECK(prepared->key == InputKey::Attack);
    CHECK(health.mp == Fixed::fromInt(10));
    CHECK(buff_test::findBuff(h.world, h.self, buffId)->latched);
    CHECK(h.world.ecs().singleton<EventQueue<CastEvent>>().items.empty());
    REQUIRE(skill::rules::commitCast(h.world, h.self, *prepared));
    CHECK(health.mp == Fixed{});
    CHECK(health.ep == health.maxEp - Fixed::fromInt(20));
    const auto& events = h.world.ecs().singleton<EventQueue<CastEvent>>().items;
    REQUIRE_FALSE(events.empty());
    CHECK(events.front().phase == CastPhase::Began);
}

TEST_CASE("cast API: a queued HoldRelease tap starts only on natural attack end, including after restore")
{
    buff_test::Harness h;
    SkillDefScope attack;
    addSkill(h.world, h.self, attack.id());
    const auto& config = conf::Config::instance();
    test::ScopedConfigOverride leaf(config.getById<conf::SkillLeafConfig>(buff_test::baseSkillLeafId()));
    leaf.value().castMode = conf::EnumSkillCastMode::HoldRelease;
    test::ScopedConfigOverride opener(config.get<SkillDef>(attack.id()));
    test::ScopedConfigOverride followup(config.getById<SkillDef>(leaf.value().skillId));

    // 只借用三个不同的片段 ID，隔离原配置的位移、提示和 Buff。
    const auto& clips = config.table<ClipDef>();
    REQUIRE(clips.size() >= 3);
    test::ScopedConfigOverride first(clips[0]);
    test::ScopedConfigOverride hold(clips[1]);
    test::ScopedConfigOverride release(clips[2]);
    for (auto* clip : {&first.value(), &hold.value(), &release.value()})
    {
        const int32_t id = clip->id;
        *clip = ClipDef{};
        clip->id = id;
        clip->rate = clip->loops = "1"_fx;
        clip->displacementId = -1;
    }
    const int32_t buffId = h.add(buff_test::makeBuff(buff_test::nextBuffId()));
    first.value().clipBuffs = {buffId};
    opener.value().sequences = {{first.value().id}};
    followup.value().sequences = {{hold.value().id}};
    followup.value().releaseSequences = {{release.value().id}};
    followup.value().cdMs = 600;
    followup.value().costMp = 12;
    followup.value().costEp = 15;
    auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
    book.entries.push_back(hotbarEntryKeyAtIndex(0));
    auto& queued = book.skills.emplace_back();
    queued.slot = 1;
    queued.configId = followup.value().id;
    queued.leafId = leaf.value().id;

    REQUIRE(skill::rules::resolveKeyPress(h.world, h.self, InputKey::Attack, KeyEdge::Pressed));
    REQUIRE(buff_test::findBuff(h.world, h.self, buffId) != nullptr);
    const auto afterAttack = h.world.ecs().get<HealthComponent>(h.self);
    REQUIRE(skill::rules::resolveKeyPress(h.world, h.self, InputKey::Hotbar1, KeyEdge::Pressed));
    skill::rules::resolveKeyPress(h.world, h.self, InputKey::Hotbar1, KeyEdge::Released);
    REQUIRE(h.world.ecs().get<SkillCastComponent>(h.self).nextKeyReleased);
    REQUIRE(queued.releaseCount == 1);
    REQUIRE_FALSE(queued.timing);
    REQUIRE(h.world.ecs().get<HealthComponent>(h.self).mp == afterAttack.mp);
    REQUIRE(h.world.ecs().get<HealthComponent>(h.self).ep == afterAttack.ep);

    // 从排队完成处开始记录事件，保留正在生效的片段 Buff。
    h.world.ecs().singleton<EventQueue<CastEvent>>().clear();
    h.world.ecs().singleton<EventQueue<ActionEvent>>().clear();
    ByteBuffer snapshot;
    h.world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    bool interrupt = false;
    SUBCASE("natural end") {}
    SUBCASE("forced interruption") { interrupt = true; }
    for (World* branch : {&h.world, &restored})
    {
        CAPTURE((branch == &restored));
        auto& ecs = branch->ecs();
        const auto& cast = ecs.get<SkillCastComponent>(h.self);
        REQUIRE(cast.nextSkill == 1);
        REQUIRE(cast.nextKeyReleased);
        if (interrupt)
            skill::rules::forceInterrupt(*branch, h.self);
        else
            skill::rules::endCast(*branch, h.self);
        const auto& casts = ecs.singleton<EventQueue<CastEvent>>().items;
        const auto& actions = ecs.singleton<EventQueue<ActionEvent>>().items;
        const auto& timeline = ecs.get<ActionTimelineComponent>(h.self);
        const auto& health = ecs.get<HealthComponent>(h.self);
        const auto& next = ecs.get<SkillBookComponent>(h.self).skills[1];
        CHECK(cast.nextSkill == kNoSkill);
        CHECK(cast.nextCastKey == InputKey::None);
        CHECK_FALSE(cast.nextKeyReleased);
        CHECK(cast.castKey == InputKey::None);
        CHECK(buff_test::findBuff(*branch, h.self, buffId) == nullptr);
        CHECK(buff_test::eventCount(*branch, BuffPhase::Removed, buffId) == 1);
        REQUIRE(casts.size() == (interrupt ? 1 : 2));
        CHECK(casts[0].skillId == attack.id());
        REQUIRE(actions.size() == (interrupt ? 1 : 4));
        CHECK(actions[0].actionId == first.value().id);
        CHECK(actions[0].phase == ActionPhase::End);
        if (interrupt)
        {
            CHECK(casts[0].phase == CastPhase::Cancelled);
            CHECK(cast.skill == kNoSkill);
            CHECK(cast.interrupted);
            CHECK(timeline.finished);
            CHECK(next.releaseCount == 1);
            CHECK_FALSE(next.timing);
            CHECK(next.cd == Fixed{});
            CHECK(health.mp == afterAttack.mp);
            CHECK(health.ep == afterAttack.ep);
            continue;
        }
        CHECK(casts[0].phase == CastPhase::Ended);
        CHECK(casts[1].skillId == next.configId);
        CHECK(casts[1].phase == CastPhase::Began);
        CHECK(cast.skill == 1);
        CHECK(actions[1].actionId == hold.value().id);
        CHECK(actions[1].phase == ActionPhase::Begin);
        CHECK(actions[2].actionId == hold.value().id);
        CHECK(actions[2].phase == ActionPhase::End);
        CHECK(actions[3].actionId == release.value().id);
        CHECK(actions[3].phase == ActionPhase::Begin);
        CHECK(timeline.clipId == release.value().id);
        CHECK(timeline.deferAdvance);
        CHECK(next.releaseCount == 0);
        CHECK(next.timing);
        CHECK(next.cd == "600"_fx);
        CHECK(health.mp == afterAttack.mp - "12"_fx);
        CHECK(health.ep == afterAttack.ep - "15"_fx);
    }
    CHECK(restored.hash() == h.world.hash());
}

TEST_CASE("cast API only AI direct applies SkillAi and player requests prepare in the request system")
{
    buff_test::Harness h;
    SkillDefScope def;
    addSkill(h.world, h.self, def.id());
    const int32_t buffId = addPrepareBuff(h);
    const auto& rows = conf::Config::instance().table<SkillAiDef>();
    REQUIRE_FALSE(rows.empty());
    auto& runtime = h.world.ecs().get<SkillBookComponent>(h.self).skills.front();
    runtime.aiConfigId = rows.front().id;
    runtime.aiLoadCd = Fixed::fromInt(1);
    CHECK(skill::rules::queryCastAvailability(h.world, h.self, 0, CastSource::AiDirect) == CastAvailability::SkillAiRejected);
    CHECK(skill::rules::queryCastAvailability(h.world, h.self, 0, CastSource::PlayerKey) == CastAvailability::Ok);
    CHECK(skill::rules::queryCastAvailability(h.world, h.self, 0, CastSource::Command) == CastAvailability::Ok);
    auto& intent = h.world.ecs().get<IntentComponent>(h.self);
    CHECK_FALSE(buff_test::findBuff(h.world, h.self, buffId)->latched);
    CHECK_FALSE(skill::rules::prepareCast(h.world, h.self, 0, CastSource::AiDirect));
    CHECK(buff_test::findBuff(h.world, h.self, buffId)->latched);
    CHECK(h.world.ecs().singleton<EventQueue<CastEvent>>().items.empty());
    CHECK(intent.aiCastCandidateCount == 0);
    intent.presetSkillIndex = 0;
    intent.castSource = CastSource::PlayerKey;
    runSkillRequest(h.world);
    CHECK_FALSE(h.world.ecs().singleton<EventQueue<CastEvent>>().items.empty());
    const auto eventCount = h.world.ecs().singleton<EventQueue<CastEvent>>().items.size();
    runSkillRequest(h.world);
    CHECK(h.world.ecs().singleton<EventQueue<CastEvent>>().items.size() == eventCount);
}

TEST_CASE("cast API AI probability failure falls through to the second candidate in the same frame")
{
    buff_test::Harness h;
    SkillDefScope skillDef;
    AiDefScope aiDef(skillDef.id());
    addSkill(h.world, h.self, skillDef.id());
    auto& book = h.world.ecs().get<SkillBookComponent>(h.self);
    book.entries = {SkillEntryKey{SkillEntryKind::Monster, 0}, SkillEntryKey{SkillEntryKind::Monster, 1}, SkillEntryKey{SkillEntryKind::Monster, 2}};
    book.skills.resize(3, book.skills.front());
    for (size_t i = 0; i < book.skills.size(); ++i)
    {
        auto& runtime = book.skills[i];
        runtime.slot = static_cast<int32_t>(i);
        runtime.aiConfigId = i == 1 ? aiDef.failingGateId() : aiDef.passingGateId();
        runtime.aiUseCount = 2;
    }
    AiBrainComponent brain;
    brain.aiId = aiDef.aiId();
    brain.alerted = true;
    brain.target = h.other;
    brain.skillIntervalMs.resize(3);
    h.world.ecs().add(h.self, brain);
    h.world.ecs().get<IdentityComponent>(h.self).camp = EntityCamp::Enemy;
    h.world.ecs().get<IdentityComponent>(h.other).camp = EntityCamp::Our;
    h.world.ecs().get<TransformComponent>(h.self).towardX = -1;
    h.world.ecs().get<TransformComponent>(h.other).position.x = Fixed::fromInt(40);

    for (const auto& runtime : book.skills)
    {
        CHECK(runtime.aiCheckCd == Fixed{});
        CHECK(runtime.aiUseCount == 2);
    }
    for (const auto interval : h.world.ecs().get<AiBrainComponent>(h.self).skillIntervalMs)
        CHECK(interval == Fixed{});
    const auto hash = h.world.hash();
    for (int32_t i = 0; i < 3; ++i)
        CHECK(skill::rules::queryCastAvailability(h.world, h.self, i, CastSource::AiDirect) ==
              CastAvailability::Ok);
    CHECK(h.world.hash() == hash);

    h.world.setDrawPolicy(nullptr);
    auto& random = h.world.ecs().singleton<RngState>().random;
    random.seed(31);
    auto expectedRandom = random;
    (void)expectedRandom.randomN(0, 100);
    REQUIRE(expectedRandom.randomN(0, 100) < 100);
    const auto frame = h.world.frame();
    ai::rules::updateAgent(h.world, h.self);
    const auto& intent = h.world.ecs().get<IntentComponent>(h.self);
    REQUIRE(intent.aiCastCandidateCount == 1);
    CHECK(intent.aiCastCandidates[0] == 0);
    CHECK(intent.presetSkillIndex == kNoSkill);
    CHECK(h.world.ecs().get<TransformComponent>(h.self).towardX == 1);
    CHECK(book.skills[1].aiCheckCd == Fixed::fromInt(11));
    CHECK(book.skills[1].aiUseCount == 2);
    CHECK(book.skills[0].aiCheckCd == Fixed::fromInt(22));
    CHECK(book.skills[0].aiUseCount == 1);
    CHECK(book.skills[2].aiCheckCd == Fixed{});
    auto preparedRandom = random;
    auto expectedPreparedRandom = expectedRandom;
    CHECK(preparedRandom.next() == expectedPreparedRandom.next());
    runSkillRequest(h.world);
    CHECK(h.world.frame() == frame);
    CHECK(intent.aiCastCandidateCount == 0);
    CHECK(book.skills[1].aiCheckCd == Fixed::fromInt(11));
    CHECK(book.skills[1].aiUseCount == 2);
    CHECK(book.skills[1].releaseCount == 1);
    CHECK(book.skills[0].aiCheckCd == Fixed::fromInt(22));
    CHECK(book.skills[0].aiUseCount == 1);
    CHECK(book.skills[0].releaseCount == 0);
    CHECK(book.skills[2].aiCheckCd == Fixed{});
    CHECK(book.skills[2].aiUseCount == 2);
    CHECK(book.skills[2].releaseCount == 1);
    auto actualRandom = random;
    CHECK(actualRandom.next() == expectedRandom.next());
    const auto& intervals = h.world.ecs().get<AiBrainComponent>(h.self).skillIntervalMs;
    CHECK(intervals[0] == Fixed::fromInt(111));
    CHECK(intervals[1] == Fixed{});
    CHECK(intervals[2] == Fixed::fromInt(333));
    CHECK(h.world.ecs().get<TransformComponent>(h.self).towardX == 1);
    const auto& events = h.world.ecs().singleton<EventQueue<CastEvent>>().items;
    CHECK(std::count_if(events.begin(), events.end(), [](const CastEvent& event) { return event.phase == CastPhase::Began; }) == 1);
    REQUIRE_FALSE(events.empty());
    CHECK(events.front().slot == SkillEntryKey{SkillEntryKind::Monster, 0});
}
