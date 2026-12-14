#include "BuffTestSupport.h"
#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/rollback/RollbackSession.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/BuffDef.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/core/serialize/Hash.h"
#include <algorithm>
#include <cstring>
#include <variant>

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 挂载 VFS 并加载配置（幂等）。
void loadAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
}

// 构造指定房间的战斗世界（职业 1 / 角色 101，等级 1000，关 AI）。
World makeWorld(int32_t roomId)
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed   = 31;
    setup.mode   = WorldMode::Battle;
    setup.roomId = roomId;
    const auto* room = conf::Config::instance().find<conf::RoomConfig>(roomId);
    REQUIRE(room != nullptr);
    PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level  = 1;
    player.camp   = 2;
    player.slot   = 0;
    player.isAi   = false;
    setup.players.push_back(player);
    setup.aiEnabled = false;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

// 推进一帧空输入。
void tickOnce(World& world)
{
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

// 在队列里查找指定载荷。
template <typename T>
bool hasPayload(const PresentationEvents& queue)
{
    for (const auto& event : queue.events)
        if (std::holds_alternative<T>(event.payload))
            return true;
    return false;
}

template <typename T>
const T* findPayload(const PresentationEvents& queue)
{
    for (const auto& event : queue.events)
        if (const T* payload = std::get_if<T>(&event.payload))
            return payload;
    return nullptr;
}

// 同目标的多击也必须逐条保留，不能按实体或载荷内容合并。
template <typename T>
size_t countPayloads(const std::vector<PresentationEvent>& events)
{
    return static_cast<size_t>(std::count_if(events.begin(), events.end(), [](const PresentationEvent& event) {
        return std::holds_alternative<T>(event.payload);
    }));
}
}  // namespace

TEST_CASE("presentation ordinal resets each frame and seq is monotonic")
{
    Harness h;
    CueEvent white;
    white.entity = h.self;
    white.kind   = CueKind::WhiteFrame;
    white.param  = 1;
    CueEvent stealth;
    stealth.entity = h.self;
    stealth.kind   = CueKind::StealthView;
    stealth.param  = 1;
    h.world.ecs().singleton<EventQueue<CueEvent>>().push(white);
    h.world.ecs().singleton<EventQueue<CueEvent>>().push(stealth);
    h.tickWorld();

    const auto& queue = h.world.ecs().singleton<PresentationEvents>();
    REQUIRE(queue.events.size() >= 2);
    for (size_t i = 0; i < queue.events.size(); ++i)
    {
        CHECK(queue.events[i].ordinal == i);
        CHECK(queue.events[i].frame == h.world.frame());
        if (i > 0)
            CHECK(queue.events[i].seq == queue.events[i - 1].seq + 1);
    }
    CHECK(queue.events.front().seq == 0);
    const uint64_t seqAfterFirst = queue.nextSeq;
    CHECK(seqAfterFirst == queue.events.size());
    CHECK(hasPayload<WhiteFrame>(queue));
    CHECK(hasPayload<StealthView>(queue));

    CueEvent armor;
    armor.entity = h.self;
    armor.kind   = CueKind::SuperArmorOutline;
    armor.param  = 1;
    h.world.ecs().singleton<EventQueue<CueEvent>>().push(armor);
    h.tickWorld();
    REQUIRE_FALSE(queue.events.empty());
    CHECK(queue.events.front().ordinal == 0);
    CHECK(queue.events.front().seq == seqAfterFirst);
    CHECK_FALSE(hasPayload<WhiteFrame>(queue));
    CHECK(hasPayload<SuperArmorBorder>(queue));
}

TEST_CASE("presentation room startup emits RoomStateChanged, FightTip and SceneTitle")
{
    World world = makeWorld(2010101);
    auto& room  = world.ecs().singleton<sim::RoomState>();
    bool sawState = false;
    bool sawFightTip = false;
    bool sawSceneTitle = false;
    for (int i = 0; i < 16; ++i)
    {
        tickOnce(world);
        const auto& queue = world.ecs().singleton<PresentationEvents>();
        sawState |= hasPayload<RoomStateChanged>(queue);
        sawFightTip |= hasPayload<FightTip>(queue);
        sawSceneTitle |= hasPayload<SceneTitle>(queue);
    }
    CHECK(sawState);
    if (room.config.openTips != -1)
        CHECK(sawFightTip);
    if (room.config.sceneName > 0)
        CHECK(sawSceneTitle);
}

TEST_CASE("presentation hit emits HitImpact, HurtNumber and RoleIntensity")
{
    Harness h;
    HitEvent hit;
    hit.target   = h.self;
    hit.result   = HitResult::Hit;
    hit.damage   = Fixed::fromInt(12);
    hit.critical = true;
    hit.contact  = {Fixed::fromInt(10), Fixed::fromInt(20), Fixed::fromInt(5)};
    h.world.ecs().singleton<EventQueue<HitEvent>>().push(hit);
    StateEvent state;
    state.entity = h.self;
    state.from   = static_cast<int32_t>(RoleStateId::Idle);
    state.to     = static_cast<int32_t>(RoleStateId::Hit);
    h.world.ecs().singleton<EventQueue<StateEvent>>().push(state);
    h.tickWorld();

    const auto& queue = h.world.ecs().singleton<PresentationEvents>();
    const auto* impact = findPayload<HitImpact>(queue);
    REQUIRE(impact != nullptr);
    CHECK(impact->critical);
    const auto* hurt  = findPayload<HurtNumber>(queue);
    REQUIRE(hurt != nullptr);
    CHECK(hurt->value == 12);
    CHECK(hurt->critical);
    CHECK(hurt->hasContact);
    CHECK(hurt->contact.x == Fixed::fromInt(10));
    CHECK(hurt->contact.y == Fixed::fromInt(25));
    const auto* intensity = findPayload<RoleIntensity>(queue);
    REQUIRE(intensity != nullptr);
    CHECK(intensity->value == "1.3"_fx);
}

TEST_CASE("presentation only confirmed direct hits emit HitImpact including zero damage")
{
    Harness h;
    HitEvent hit;
    hit.attacker = h.other;
    hit.target = h.self;
    hit.result = HitResult::Hit;
    hit.damage = "12"_fx;
    bool expectedImpact = true;
    size_t expectedHurtNumbers = 1;
    std::string expectedTip;
    SUBCASE("normal hit") {}
    SUBCASE("critical hit") { hit.critical = true; }
    SUBCASE("zero damage hit")
    {
        hit.damage = {};
        expectedHurtNumbers = 0;
    }
    SUBCASE("zero damage critical hit")
    {
        hit.damage = {};
        hit.critical = true;
        expectedHurtNumbers = 0;
    }
    SUBCASE("miss")
    {
        hit.result = HitResult::Miss;
        expectedImpact = false;
        expectedHurtNumbers = 0;
        expectedTip = "MISS";
    }
    SUBCASE("evade")
    {
        hit.result = HitResult::Evade;
        expectedImpact = false;
        expectedHurtNumbers = 0;
        expectedTip = "DODGE";
    }
    SUBCASE("invincibility rejection")
    {
        hit.result = HitResult::NoDamage;
        expectedImpact = false;
        expectedHurtNumbers = 0;
    }
    h.world.ecs().singleton<EventQueue<HitEvent>>().push(hit);
    h.tickWorld();

    const auto& queue = h.world.ecs().singleton<PresentationEvents>();
    CHECK(countPayloads<HitImpact>(queue.events) == (expectedImpact ? 1 : 0));
    CHECK(countPayloads<HurtNumber>(queue.events) == expectedHurtNumbers);
    CHECK_FALSE(hasPayload<RoleIntensity>(queue));
    for (const auto& event : queue.events)
    {
        if (const auto* impact = std::get_if<HitImpact>(&event.payload))
        {
            CHECK(event.entity == h.self);
            CHECK(impact->critical == hit.critical);
        }
        if (const auto* hurt = std::get_if<HurtNumber>(&event.payload))
        {
            CHECK(event.entity == h.self);
            CHECK(hurt->value == 12);
            CHECK(hurt->critical == hit.critical);
            CHECK(hurt->hasContact);
        }
    }
    CHECK(countPayloads<HurtNumberTips>(queue.events) == (expectedTip.empty() ? 0 : 1));
    if (!expectedTip.empty())
    {
        const auto* tip = findPayload<HurtNumberTips>(queue);
        REQUIRE(tip != nullptr);
        CHECK(tip->text == expectedTip);
    }
}

TEST_CASE("presentation DOT and healing retain HurtNumber without HitImpact")
{
    Harness h;
    health::rules::applyDelta(h.world, h.self, "-7"_fx, HpCause::Dot, h.other);
    health::rules::applyDelta(h.world, h.self, "3"_fx, HpCause::Heal, h.self);
    h.tickWorld();

    const auto& queue = h.world.ecs().singleton<PresentationEvents>();
    CHECK_FALSE(hasPayload<HitImpact>(queue));
    REQUIRE(countPayloads<HurtNumber>(queue.events) == 2);
    size_t index = 0;
    for (const auto& event : queue.events)
    {
        const auto* hurt = std::get_if<HurtNumber>(&event.payload);
        if (!hurt)
            continue;
        CHECK(event.entity == h.self);
        CHECK(hurt->value == (index == 0 ? 7 : -3));
        CHECK_FALSE(hurt->critical);
        CHECK_FALSE(hurt->hasContact);
        ++index;
    }
}

TEST_CASE("presentation retains every hit during hitstop with stable frame order")
{
    Harness h;
    h.world.ecs().get<PauseComponent>(h.self).freezeMs = "1000"_fx;
    HitEvent hit;
    hit.attacker = h.other;
    hit.target = h.self;
    hit.damage = "12"_fx;
    auto& hits = h.world.ecs().singleton<EventQueue<HitEvent>>();
    hits.push(hit);
    hits.push(hit);
    hit.critical = true;
    hits.push(hit);
    h.tickWorld();

    const auto& queue = h.world.ecs().singleton<PresentationEvents>();
    REQUIRE(queue.events.size() == 6);
    CHECK(h.world.ecs().get<PauseComponent>(h.self).paused);
    CHECK_FALSE(hasPayload<RoleIntensity>(queue));
    for (size_t i = 0; i < queue.events.size(); ++i)
    {
        const auto& event = queue.events[i];
        CHECK(event.frame == 1);
        CHECK(event.entity == h.self);
        CHECK(event.ordinal == i);
        CHECK(event.seq == i);
        if (i % 2 == 0)
        {
            const auto* impact = std::get_if<HitImpact>(&event.payload);
            REQUIRE(impact != nullptr);
            CHECK(impact->critical == (i == 4));
        }
        else
            CHECK(std::holds_alternative<HurtNumber>(event.payload));
    }
    const uint64_t nextSeq = queue.nextSeq;
    hit.damage = {};
    hits.push(hit);
    h.tickWorld();
    REQUIRE(queue.events.size() == 1);
    const auto& event = queue.events.front();
    CHECK(event.frame == 2);
    CHECK(event.entity == h.self);
    CHECK(event.ordinal == 0);
    CHECK(event.seq == nextSeq);
    const auto* impact = std::get_if<HitImpact>(&event.payload);
    REQUIRE(impact != nullptr);
    CHECK(impact->critical);
    CHECK(h.world.ecs().get<PauseComponent>(h.self).paused);
    h.tickWorld();
    CHECK(queue.events.empty());
    CHECK(queue.nextSeq == nextSeq + 1);
}

TEST_CASE("presentation buff Added alone emits only spine even with a mapped hurt word")
{
    Harness h;
    auto& buffs = h.world.ecs().singleton<EventQueue<BuffEvent>>();
    buffs.push(BuffEvent{h.self, 114, 1, BuffPhase::Added});
    buffs.push(BuffEvent{h.self, 71, 2, BuffPhase::Added});
    runPresentation(h.world);
    const auto& queue = h.world.ecs().singleton<PresentationEvents>();
    CHECK_FALSE(hasPayload<HurtNumberTips>(queue));
    REQUIRE(countPayloads<BuffSpine>(queue.events) == 1);
    CHECK(findPayload<BuffSpine>(queue)->buffId == 114);
}

TEST_CASE("presentation packed timer-only durance expires without applying control or emitting a tip")
{
    Harness h;
    constexpr int32_t id = 20000402;
    const auto* def = conf::Config::instance().find<BuffDef>(id);
    REQUIRE(def != nullptr);
    REQUIRE(def->presentation.showTips == 0);
    REQUIRE(def->lifecycle.executeType == 2);
    REQUIRE(def->lifecycle.times == 0);
    REQUIRE(def->activation.beginOn == TriggerPoint::None);
    h.admit(id);
    const auto* instance = findBuff(h.world, h.self, id);
    REQUIRE(instance != nullptr);
    CHECK_FALSE(instance->latched);
    h.setTickSeconds(1);
    h.tickBuff();
    CHECK_FALSE(hasFlag(h.world, h.self, ExtraState::Durance));
    h.tickBuff();
    CHECK(findBuff(h.world, h.self, id) == nullptr);
    runPresentation(h.world);
    const auto& queue = h.world.ecs().singleton<PresentationEvents>();
    CHECK(countPayloads<BuffSpine>(queue.events) == 2);
    CHECK_FALSE(hasPayload<HurtNumberTips>(queue));
}

TEST_CASE("presentation packed durance emits a tip only on activation")
{
    Harness h;
    constexpr int32_t id = 11230;
    const auto* def = conf::Config::instance().find<BuffDef>(id);
    REQUIRE(def != nullptr);
    REQUIRE(def->admission.resetType == 3);
    h.admit(id);
    REQUIRE(hasFlag(h.world, h.self, ExtraState::Durance));
    h.tickWorld();
    const auto& queue = h.world.ecs().singleton<PresentationEvents>();
    REQUIRE(countPayloads<HurtNumberTips>(queue.events) == 1);
    CHECK(findPayload<HurtNumberTips>(queue)->text == "BIND");
    const auto* added = findPayload<BuffSpine>(queue);
    REQUIRE(added != nullptr);
    const auto serial = added->serial;

    h.admit(id);
    h.tickWorld();
    CHECK(hasFlag(h.world, h.self, ExtraState::Durance));
    const auto* refreshed = findPayload<BuffSpine>(queue);
    REQUIRE(refreshed != nullptr);
    CHECK(refreshed->serial == serial);
    CHECK_FALSE(hasPayload<HurtNumberTips>(queue));

    h.remove(id);
    h.tickWorld();
    CHECK_FALSE(hasFlag(h.world, h.self, ExtraState::Durance));
    const auto* removed = findPayload<BuffSpine>(queue);
    REQUIRE(removed != nullptr);
    CHECK(removed->serial == serial);
    CHECK(removed->stage == 0);
    CHECK_FALSE(hasPayload<HurtNumberTips>(queue));
}

TEST_CASE("presentation packed poison pairs each actual entry with one damage number and one tip")
{
    Harness h;
    int32_t id = 13;
    SUBCASE("immediate poison repeats on its second entry") {}
    SUBCASE("delayed poison waits for its first entry") { id = 11314; }
    const auto* def = conf::Config::instance().find<BuffDef>(id);
    REQUIRE(def != nullptr);
    REQUIRE(def->presentation.showTips == 0);
    const auto& queue = h.world.ecs().singleton<PresentationEvents>();
    const auto checkPulse = [&](bool active) {
        REQUIRE(countPayloads<HurtNumber>(queue.events) == (active ? 1u : 0u));
        REQUIRE(countPayloads<HurtNumberTips>(queue.events) == (active ? 1u : 0u));
        if (active)
        {
            CHECK(findPayload<HurtNumber>(queue)->value > 0);
            CHECK(findPayload<HurtNumberTips>(queue)->text == "POISON");
        }
    };

    h.admit(id);
    // 周期先比较再累加，满一秒后的下一次推进才触发 Enter。
    for (Fixed elapsed{}; elapsed < "1"_fx; elapsed += kLogicDtMs / "1000"_fx)
    {
        h.tickWorld();
        checkPulse(elapsed == Fixed{} && id == 13);
    }
    h.tickWorld();
    checkPulse(true);
}

TEST_CASE("presentation unmapped packed buff emits no hurt word")
{
    Harness h;
    h.admit(4);
    const auto& facts = h.world.ecs().singleton<EventQueue<BuffEvent>>().items;
    REQUIRE_FALSE(facts.empty());
    CHECK(facts.back().buffId == 4);
    runPresentation(h.world);
    CHECK_FALSE(hasPayload<HurtNumberTips>(h.world.ecs().singleton<PresentationEvents>()));
}

TEST_CASE("presentation packed buff activation tips follow hits and spines in cue order")
{
    Harness h;
    auto& ecs = h.world.ecs();
    HitEvent hit;
    hit.attacker = h.other;
    hit.target = h.self;
    hit.result = HitResult::Miss;
    ecs.singleton<EventQueue<HitEvent>>().push(hit);
    hit.result = HitResult::Evade;
    ecs.singleton<EventQueue<HitEvent>>().push(hit);

    h.admit(114);
    h.admitTo(h.other, 70550);
    h.admitTo(h.other, 71);
    h.admit(11230);
    runPresentation(h.world);

    std::vector<const PresentationEvent*> batch;
    for (const auto& event : ecs.singleton<PresentationEvents>().events)
        if (std::holds_alternative<HurtNumberTips>(event.payload) || std::holds_alternative<BuffSpine>(event.payload))
            batch.push_back(&event);
    REQUIRE(batch.size() == 8);
    for (size_t i = 1; i < batch.size(); ++i)
    {
        CHECK(batch[i]->ordinal > batch[i - 1]->ordinal);
        CHECK(batch[i]->seq > batch[i - 1]->seq);
    }
    const auto checkTip = [&](size_t index, Entity entity, const char* text) {
        const auto* tip = std::get_if<HurtNumberTips>(&batch[index]->payload);
        REQUIRE(tip != nullptr);
        CHECK(batch[index]->entity == entity);
        CHECK(tip->text == text);
    };
    const auto checkSpine = [&](size_t index, int32_t id) {
        const auto* spine = std::get_if<BuffSpine>(&batch[index]->payload);
        REQUIRE(spine != nullptr);
        CHECK(batch[index]->entity == h.self);
        CHECK(spine->buffId == id);
        CHECK(spine->stage == 1);
    };
    checkTip(0, h.self, "MISS");
    checkTip(1, h.self, "DODGE");
    checkSpine(2, 114);
    checkSpine(3, 11230);
    checkTip(4, h.self, "STUN");
    checkTip(5, h.other, "POISON");
    checkTip(6, h.other, "ICE");
    checkTip(7, h.self, "BIND");
}

TEST_CASE("presentation buff spine and visual cues")
{
    Harness h;
    BuffDef def = makeBuff(nextBuffId());
    def.presentation.spineId   = 77;
    def.presentation.spineStep = {1, 1, 1};
    const int32_t id           = h.add(def);
    h.admit(id);
    h.tickWorld();
    const auto* added = findPayload<BuffSpine>(h.world.ecs().singleton<PresentationEvents>());
    REQUIRE(added != nullptr);
    CHECK(added->spineId == 77);
    CHECK(added->stage == 1);
    CHECK(added->buffId == id);

    CueEvent white;
    white.entity = h.self;
    white.kind   = CueKind::WhiteFrame;
    white.param  = 1;
    CueEvent stealth;
    stealth.entity = h.self;
    stealth.kind   = CueKind::StealthView;
    stealth.param  = 0;
    CueEvent armor;
    armor.entity = h.self;
    armor.kind   = CueKind::SuperArmorOutline;
    armor.param  = 1;
    h.world.ecs().singleton<EventQueue<CueEvent>>().push(white);
    h.world.ecs().singleton<EventQueue<CueEvent>>().push(stealth);
    h.world.ecs().singleton<EventQueue<CueEvent>>().push(armor);
    h.remove(id);
    h.tickWorld();
    const auto& queue = h.world.ecs().singleton<PresentationEvents>();
    const auto* removed = findPayload<BuffSpine>(queue);
    REQUIRE(removed != nullptr);
    CHECK(removed->stage == 3);
    const auto* frame = findPayload<WhiteFrame>(queue);
    REQUIRE(frame != nullptr);
    CHECK(frame->enabled);
    const auto* view = findPayload<StealthView>(queue);
    REQUIRE(view != nullptr);
    CHECK_FALSE(view->enabled);
    const auto* border = findPayload<SuperArmorBorder>(queue);
    REQUIRE(border != nullptr);
    CHECK(border->enabled);
}

TEST_CASE("presentation snapshot roundtrips PresentationEvents at the current snapshot version")
{
    CHECK(kWorldSnapshotVersion == 30);
    Harness h;
    HitEvent hit;
    hit.attacker = h.other;
    hit.target = h.self;
    hit.damage = "12"_fx;
    h.world.ecs().singleton<EventQueue<HitEvent>>().push(hit);
    hit.critical = true;
    hit.damage = {};
    h.world.ecs().singleton<EventQueue<HitEvent>>().push(hit);
    CueEvent white;
    white.entity = h.self;
    white.kind   = CueKind::WhiteFrame;
    white.param  = 1;
    h.world.ecs().singleton<EventQueue<CueEvent>>().push(white);
    CueEvent rejected;
    rejected.entity = h.self;
    rejected.kind   = CueKind::CastRejected;
    rejected.param  = static_cast<int32_t>(InputKey::Hotbar3);
    h.world.ecs().singleton<EventQueue<CueEvent>>().push(rejected);
    h.tickWorld();
    const auto& src = h.world.ecs().singleton<PresentationEvents>();
    REQUIRE_FALSE(src.events.empty());
    REQUIRE(countPayloads<HitImpact>(src.events) == 2);

    ByteBuffer buffer;
    h.world.serialize(buffer);
    BinaryReader header(buffer);
    uint32_t version = 0;
    REQUIRE(header.read(version));
    CHECK(version == 30);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    CHECK(restored.hash() == h.world.hash());
    ByteBuffer reserialized;
    restored.serialize(reserialized);
    REQUIRE(reserialized.len() == buffer.len());
    CHECK(std::memcmp(reserialized.data(), buffer.data(), buffer.len()) == 0);
    const auto& dst = restored.ecs().singleton<PresentationEvents>();
    REQUIRE(dst.events.size() == src.events.size());
    CHECK(dst.nextSeq == src.nextSeq);
    for (size_t i = 0; i < src.events.size(); ++i)
    {
        CHECK(dst.events[i].frame == src.events[i].frame);
        CHECK(dst.events[i].entity.value == src.events[i].entity.value);
        CHECK(dst.events[i].ordinal == src.events[i].ordinal);
        CHECK(dst.events[i].seq == src.events[i].seq);
        CHECK(dst.events[i].payload.index() == src.events[i].payload.index());
        if (const auto* impact = std::get_if<HitImpact>(&src.events[i].payload))
        {
            const auto* restoredImpact = std::get_if<HitImpact>(&dst.events[i].payload);
            REQUIRE(restoredImpact != nullptr);
            CHECK(restoredImpact->critical == impact->critical);
        }
    }
    CHECK(hasPayload<WhiteFrame>(dst));
    const auto* castRejected = findPayload<CastRejected>(dst);
    REQUIRE(castRejected != nullptr);
    CHECK(castRejected->key == InputKey::Hotbar3);

    World changed = restored.clone();
    for (auto& event : changed.ecs().singleton<PresentationEvents>().events)
        if (auto* impact = std::get_if<HitImpact>(&event.payload))
        {
            impact->critical = !impact->critical;
            break;
        }
    CHECK(changed.hash() != restored.hash());

    const uint64_t restoredHash = restored.hash();
    buffer.resetPosition();
    buffer.writeUint32(24);
    buffer.resetPosition();
    CHECK_FALSE(restored.deserialize(buffer));
    CHECK(restored.hash() == restoredHash);

    // 恢复后的下一帧继续使用快照中的序号，旧帧事件由时钟清空。
    const uint64_t nextSeq = dst.nextSeq;
    restored.ecs().singleton<EventQueue<HitEvent>>().push(hit);
    tickOnce(restored);
    REQUIRE(dst.events.size() == 1);
    CHECK(dst.events.front().frame == h.world.frame() + 1);
    CHECK(dst.events.front().ordinal == 0);
    CHECK(dst.events.front().seq == nextSeq);
    CHECK(dst.events.front().entity == h.self);
    const auto* nextImpact = std::get_if<HitImpact>(&dst.events.front().payload);
    REQUIRE(nextImpact != nullptr);
    CHECK(nextImpact->critical);
}

TEST_CASE("presentation rollback retains identical hits and deduplicates their resimulation")
{
    bool delivered = false;
    SUBCASE("pending hits are replaced by the resimulated branch") {}
    SUBCASE("delivered hits are not delivered again") { delivered = true; }
    Harness h;
    HitEvent hit;
    hit.attacker = h.other;
    hit.target = h.self;
    hit.damage = "12"_fx;
    auto& hits = h.world.ecs().singleton<EventQueue<HitEvent>>();
    hits.push(hit);
    hits.push(hit);
    hit.critical = true;
    hits.push(hit);

    // 帧零快照携带命中事实；无玩家绑定的输入修正确保重推时命中内容保持一致。
    rollback::RollbackSession session(0, 2, 8);
    session.setWorld(h.world.clone());
    REQUIRE(session.advanceTo(3));
    const auto originalEvents = session.eventsToPresent();
    REQUIRE(countPayloads<HitImpact>(originalEvents) == 3);
    const uint64_t originalHash = session.hash();
    if (delivered)
        session.clearEventsToPresent();
    PlayerInput correction;
    correction.slot = 1;
    correction.direction = InputDirection::Left;
    session.addConfirmedInput(1, 1, correction);
    session.flushPendingRollback();

    CHECK(session.stats().rollbacks == 1);
    CHECK(session.stats().resimFrames == 3);
    CHECK(session.hash() == originalHash);
    if (delivered)
        CHECK(session.eventsToPresent().empty());
    else
    {
        const auto& resimulatedEvents = session.eventsToPresent();
        REQUIRE(resimulatedEvents.size() == originalEvents.size());
        CHECK(countPayloads<HitImpact>(resimulatedEvents) == 3);
        for (size_t i = 0; i < originalEvents.size(); ++i)
            CHECK(hashCanonical(resimulatedEvents[i]) == hashCanonical(originalEvents[i]));
    }
}
