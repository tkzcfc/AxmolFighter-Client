#include "BuffTestSupport.h"
#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/BossWarningDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/conf/tables/EntityTables.h"
#include "mugen/conf/tables/MapTables.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/input/ClickRunMode.h"
#include "mugen/sim/net/NetCodec.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/replay/Replay.h"
#include "mugen/sim/room/PortalDenialReason.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/LoadoutRules.h"

#include <algorithm>
#include <concepts>
#include <cstring>
#include <optional>
#include <string>
#include <variant>

using namespace buff_test;
using namespace mugen;
using namespace mugen::sim;

namespace
{
// 新句柄字段的所有访问保持依赖，旧 API 只产生能力断言失败。
template <class Event>
concept HasCapturedPortal = requires(Event& value) {
    { value.portalEntity } -> std::same_as<Entity&>;
};

template <class Event>
void assignCapturedPortal(Event& event, Entity portal)
{
    CHECK_MESSAGE(HasCapturedPortal<Event>, "Portal denial facts require a typed portalEntity handle");
    if constexpr (HasCapturedPortal<Event>)
        event.portalEntity = portal;
}

template <class Event>
void checkCapturedPortal(const Event& event, Entity portal)
{
    CHECK_MESSAGE(HasCapturedPortal<Event>, "Portal denial facts require a typed portalEntity handle");
    if constexpr (HasCapturedPortal<Event>)
        CHECK(event.portalEntity == portal);
}

// 只修改捕获句柄的世代，分别验证事实/完整事件与世界反射哈希。
template <class Payload, class Envelope>
void checkCapturedPortalHashes(World& world, Payload& payload, Envelope& event, Entity portal, Entity stalePortal)
{
    if constexpr (HasCapturedPortal<Payload>)
    {
        REQUIRE(payload.portalEntity == portal);
        const uint64_t eventHash = hashCanonical(event);
        const uint64_t worldHash = world.hash();
        payload.portalEntity = stalePortal;
        CHECK(hashCanonical(event) != eventHash);
        CHECK(world.hash() != worldHash);
        payload.portalEntity = portal;
        CHECK(hashCanonical(event) == eventHash);
        CHECK(world.hash() == worldHash);
    }
}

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

World makeRoomWorld(int32_t roomId)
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
    player.level = 1;
    player.camp  = 2;
    player.slot  = 0;
    player.isAi  = false;
    setup.players.push_back(player);
    setup.aiEnabled = false;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

void tickOnce(World& world)
{
    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
}

void ensureFoundationComponents(World& world, Entity entity)
{
    if (!world.ecs().has<HitStateComponent>(entity))
        world.ecs().add(entity, HitStateComponent{});
    if (!world.ecs().has<PlayerInputStateComponent>(entity))
        world.ecs().add(entity, PlayerInputStateComponent{});
    if (!world.ecs().has<PlayerControlComponent>(entity))
        world.ecs().add(entity, PlayerControlComponent{});
}

template <typename T>
const T* findPayload(const PresentationEvents& queue)
{
    for (const auto& event : queue.events)
        if (const T* payload = std::get_if<T>(&event.payload))
            return payload;
    return nullptr;
}

int32_t roomWithSceneName()
{
    loadAssets();
    const auto* preferred = conf::Config::instance().find<conf::RoomConfig>(2010101);
    if (preferred && preferred->sceneName > 0)
        return preferred->id;
    for (const auto& row : conf::Config::instance().table<conf::RoomConfig>())
        if (row.sceneName > 0 && row.id > 0)
            return row.id;
    FAIL("No RoomConfig row has a positive sceneName");
    return 0;
}

// 按类型与资源引用选择首领骨骼，不从配置编号推断关系。
int32_t bossSpineId()
{
    const auto& config = conf::Config::instance();
    const auto& roles = config.table<conf::battle::RoleDef>();
    const auto found = std::find_if(roles.begin(), roles.end(), [&](const auto& role) {
        return static_cast<EntityRoleType>(role.roleType) == EntityRoleType::kBoss &&
               role.resSpineId > 0 && config.find<conf::ResSpineConfig>(role.resSpineId);
    });
    REQUIRE(found != roles.end());
    return found->resSpineId;
}

// 仅覆盖内存配置；断言提前退出也恢复房间标志和离线编译绑定。
class SceneTitleFixture
{
public:
    explicit SceneTitleFixture(bool bossWarning)
        : m_room(conf::Config::instance().get<conf::RoomConfig>(roomWithSceneName())),
          m_binding(conf::Config::instance().get<conf::battle::BossWarningDef>(conf::battle::kBossWarningId))
    {
        REQUIRE(m_room.value().sceneName > 0);
        m_room.value().isWarning = {0, bossWarning ? bossSpineId() : 0};
        if (bossWarning)
        {
            m_binding.value().durationFrames = 4;
            REQUIRE(m_binding.value().durationFrames > 0);
        }
    }

    World makeWorld() { return makeRoomWorld(m_room.value().id); }
    conf::RoomConfig& room() { return m_room.value(); }

private:
    test::ScopedConfigOverride<conf::RoomConfig> m_room;
    test::ScopedConfigOverride<conf::battle::BossWarningDef> m_binding;
};

const conf::PortalConfig* portalWithContentText()
{
    loadAssets();
    if (const auto* portal = conf::Config::instance().find<conf::PortalConfig>(100))
        if (portal->closeSystemPx.size() >= 2)
            return portal;
    for (const auto& row : conf::Config::instance().table<conf::PortalConfig>())
        if (row.closeSystemPx.size() >= 2)
            return &row;
    return nullptr;
}
}  // namespace

TEST_CASE("Portal denial foundation versions are snapshot30 replay25 with setup envelope 3")
{
    CHECK(kWorldSnapshotVersion == 30);
    CHECK(kReplayVersion == 25);
    CHECK(net::kWorldSetupCodecVersion == 3);
}

TEST_CASE("F2a inert fields use documented defaults and each nondefault changes hash")
{
    Harness h;
    ensureFoundationComponents(h.world, h.self);
    auto& buffs = h.world.ecs().get<BuffListComponent>(h.self);
    buffs.instances.push_back(BuffInstance{});
    const uint64_t baseline = h.world.hash();

    auto& inst = buffs.instances.front();
    CHECK(inst.frontSkillId == 0);
    CHECK(inst.boundSummon.value == 0);
    CHECK_FALSE(inst.summonByeFired);
    inst.frontSkillId = 77;
    CHECK(h.world.hash() != baseline);
    inst.frontSkillId = 0;
    CHECK(h.world.hash() == baseline);
    inst.boundSummon = h.other;
    CHECK(h.world.hash() != baseline);
    inst.boundSummon = {};
    CHECK(h.world.hash() == baseline);
    inst.summonByeFired = true;
    CHECK(h.world.hash() != baseline);
    inst.summonByeFired = false;
    CHECK(h.world.hash() == baseline);

    auto& hit = h.world.ecs().get<HitStateComponent>(h.self);
    CHECK(hit.beHitEffectId == 0);
    hit.beHitEffectId = 12;
    CHECK(h.world.hash() != baseline);
    hit.beHitEffectId = 0;
    CHECK(h.world.hash() == baseline);

    auto& health = h.world.ecs().get<HealthComponent>(h.self);
    CHECK(health.machineHitsRemaining == 0);
    health.machineHitsRemaining = 3;
    CHECK(h.world.hash() != baseline);
    health.machineHitsRemaining = 0;
    CHECK(h.world.hash() == baseline);

    auto& role = h.world.ecs().get<RoleStateComponent>(h.self);
    CHECK_FALSE(role.deathCompleted);
    CHECK(role.jostleDisplacementId == -1);
    role.deathCompleted = true;
    CHECK(h.world.hash() != baseline);
    role.deathCompleted = false;
    CHECK(h.world.hash() == baseline);
    role.jostleDisplacementId = 3001;
    CHECK(h.world.hash() != baseline);
    role.jostleDisplacementId = -1;
    CHECK(h.world.hash() == baseline);

    auto& room = h.world.ecs().singleton<mugen::sim::RoomState>();
    CHECK(room.autoPickRemainingMs == Fixed::fromInt(-1));
    room.autoPickRemainingMs = Fixed::fromInt(40);
    CHECK(h.world.hash() != baseline);
    room.autoPickRemainingMs = Fixed::fromInt(-1);
    CHECK(h.world.hash() == baseline);

    auto& input = h.world.ecs().get<PlayerInputStateComponent>(h.self);
    CHECK(input.moveIntervalMs == Fixed{});
    CHECK(input.lastMoveSide == 0);
    CHECK_FALSE(input.inRunning);
    input.moveIntervalMs = Fixed::fromInt(16);
    CHECK(h.world.hash() != baseline);
    input.moveIntervalMs = {};
    CHECK(h.world.hash() == baseline);
    input.lastMoveSide = 1;
    CHECK(h.world.hash() != baseline);
    input.lastMoveSide = 0;
    CHECK(h.world.hash() == baseline);
    input.inRunning = true;
    CHECK(h.world.hash() != baseline);
    input.inRunning = false;
    CHECK(h.world.hash() == baseline);

    auto& control = h.world.ecs().get<PlayerControlComponent>(h.self);
    CHECK(control.clickMode == ClickRunMode::Run);
    control.clickMode = ClickRunMode::WalkThenRun;
    CHECK(h.world.hash() != baseline);
    control.clickMode = ClickRunMode::Run;
    CHECK(h.world.hash() == baseline);

    h.world.ecs().singleton<EventQueue<DeathCompletedEvent>>().push(DeathCompletedEvent{h.self, h.other});
    CHECK(h.world.hash() != baseline);
    h.world.ecs().singleton<EventQueue<DeathCompletedEvent>>().clear();
    CHECK(h.world.hash() == baseline);
}

TEST_CASE("F2a nondefault foundation state clone serialize deserialize and continuation")
{
    Harness h;
    ensureFoundationComponents(h.world, h.self);
    auto& inst = h.world.ecs().get<BuffListComponent>(h.self).instances.emplace_back();
    inst.frontSkillId = 88;
    inst.boundSummon = h.other;
    inst.summonByeFired = true;
    h.world.ecs().get<HitStateComponent>(h.self).beHitEffectId = 21;
    h.world.ecs().get<HealthComponent>(h.self).machineHitsRemaining = 4;
    auto& role = h.world.ecs().get<RoleStateComponent>(h.self);
    role.deathCompleted = true;
    role.jostleDisplacementId = 3001;
    h.world.ecs().singleton<mugen::sim::RoomState>().autoPickRemainingMs = Fixed::fromInt(90);
    auto& input = h.world.ecs().get<PlayerInputStateComponent>(h.self);
    input.moveIntervalMs = Fixed::fromInt(33);
    input.lastMoveSide = -1;
    input.inRunning = true;
    h.world.ecs().get<PlayerControlComponent>(h.self).clickMode = ClickRunMode::WalkThenRun;
    h.world.ecs().singleton<EventQueue<DeathCompletedEvent>>().push(DeathCompletedEvent{h.self, h.other});

    World cloned = h.world.clone();
    CHECK(cloned.hash() == h.world.hash());
    CHECK(cloned.ecs().get<BuffListComponent>(h.self).instances.front().frontSkillId == 88);
    CHECK(cloned.ecs().get<BuffListComponent>(h.self).instances.front().boundSummon == h.other);
    CHECK(cloned.ecs().get<BuffListComponent>(h.self).instances.front().summonByeFired);
    CHECK(cloned.ecs().get<HitStateComponent>(h.self).beHitEffectId == 21);
    CHECK(cloned.ecs().get<HealthComponent>(h.self).machineHitsRemaining == 4);
    CHECK(cloned.ecs().get<RoleStateComponent>(h.self).deathCompleted);
    CHECK(cloned.ecs().get<RoleStateComponent>(h.self).jostleDisplacementId == 3001);
    CHECK(cloned.ecs().singleton<mugen::sim::RoomState>().autoPickRemainingMs == Fixed::fromInt(90));
    CHECK(cloned.ecs().get<PlayerInputStateComponent>(h.self).moveIntervalMs == Fixed::fromInt(33));
    CHECK(cloned.ecs().get<PlayerInputStateComponent>(h.self).lastMoveSide == -1);
    CHECK(cloned.ecs().get<PlayerInputStateComponent>(h.self).inRunning);
    CHECK(cloned.ecs().get<PlayerControlComponent>(h.self).clickMode == ClickRunMode::WalkThenRun);
    REQUIRE(cloned.ecs().singleton<EventQueue<DeathCompletedEvent>>().items.size() == 1);
    CHECK(cloned.ecs().singleton<EventQueue<DeathCompletedEvent>>().items.front().entity == h.self);
    CHECK(cloned.ecs().singleton<EventQueue<DeathCompletedEvent>>().items.front().killer == h.other);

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
    ByteBuffer again;
    restored.serialize(again);
    REQUIRE(again.len() == buffer.len());
    CHECK(std::memcmp(again.data(), buffer.data(), buffer.len()) == 0);
    CHECK(restored.ecs().get<RoleStateComponent>(h.self).jostleDisplacementId == 3001);
    CHECK(restored.ecs().get<PlayerControlComponent>(h.self).clickMode == ClickRunMode::WalkThenRun);

    tickOnce(h.world);
    tickOnce(restored);
    CHECK(restored.hash() == h.world.hash());
    CHECK(h.world.ecs().singleton<EventQueue<DeathCompletedEvent>>().empty());
    CHECK(restored.ecs().singleton<EventQueue<DeathCompletedEvent>>().empty());
}

TEST_CASE("S4c callback state defaults and hash sensitivity are codec-only representation")
{
    Harness h;
    const BuffCallbackRef empty;
    CHECK(empty.holder.value == 0);
    CHECK(empty.serial == 0);
    auto& slots = h.world.ecs().get<BuffListComponent>(h.self);
    CHECK(slots.summonDeathHook.holder.value == 0);
    CHECK(slots.summonDeathHook.serial == 0);
    CHECK(slots.dummyRattleSerial == 0);
    const uint64_t baseline = h.world.hash();

    // 直接赋值只验证反射表示；不代表玩法已安装或触发回调。
    slots.summonDeathHook.holder = h.other;
    const uint64_t otherHolder = h.world.hash();
    CHECK(otherHolder != baseline);
    slots.summonDeathHook.holder = h.self;
    CHECK(h.world.hash() != otherHolder);
    slots.summonDeathHook.holder = h.other;
    slots.summonDeathHook.serial = 1;
    const uint64_t firstSerial = h.world.hash();
    CHECK(firstSerial != otherHolder);
    slots.summonDeathHook.serial = 2;
    CHECK(h.world.hash() != firstSerial);
    slots.summonDeathHook = {};
    CHECK(h.world.hash() == baseline);
    slots.summonDeathHook.serial = 1;
    CHECK(h.world.hash() != baseline);
    slots.summonDeathHook = {};
    CHECK(h.world.hash() == baseline);
    slots.dummyRattleSerial = 1;
    const uint64_t firstRattle = h.world.hash();
    CHECK(firstRattle != baseline);
    slots.dummyRattleSerial = 0xfedcba98u;
    CHECK(h.world.hash() != firstRattle);
    slots.dummyRattleSerial = 0;
    CHECK(h.world.hash() == baseline);
}

TEST_CASE("S4c callback state clone serialize clear and continuation are codec-only representation")
{
    Harness h;
    const Entity stale = h.world.ecs().create();
    h.world.ecs().destroy(stale);
    h.world.ecs().flushDestroyed();
    const Entity reused = h.world.ecs().create();
    REQUIRE(reused.index() == stale.index());
    REQUIRE(reused.generation() != stale.generation());
    CHECK_FALSE(h.world.ecs().alive(stale));
    CHECK(h.world.ecs().alive(reused));
    const uint64_t baseline = h.world.hash();
    ByteBuffer baselineBytes;
    h.world.serialize(baselineBytes);

    // 复用完成后才取得组件；哈希比较期间除回调槽外的状态完全相同。
    h.world.ecs().get<BuffListComponent>(h.self).summonDeathHook = {stale, 17};
    const uint64_t staleHash = h.world.hash();
    h.world.ecs().get<BuffListComponent>(h.self).summonDeathHook = {reused, 17};
    CHECK(h.world.hash() != staleHash);

    Entity holder = h.other;
    SUBCASE("live cross-entity holder") {}
    SUBCASE("stale holder generation is preserved") { holder = stale; }
    SUBCASE("reused holder generation is preserved") { holder = reused; }
    // 直接填充仅证明编码保留句柄与序号，不证明绑定或通知资格。
    h.world.ecs().get<BuffListComponent>(h.self).summonDeathHook = {holder, 17};
    h.world.ecs().get<BuffListComponent>(h.self).dummyRattleSerial = 23;
    World cloned = h.world.clone();
    ByteBuffer buffer;
    h.world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    for (const World* copy : {&cloned, &restored})
    {
        const auto& slots = copy->ecs().get<BuffListComponent>(h.self);
        CHECK(slots.summonDeathHook.holder.value == holder.value);
        CHECK(slots.summonDeathHook.serial == 17);
        CHECK(slots.dummyRattleSerial == 23);
        CHECK(copy->hash() == h.world.hash());
        ByteBuffer again;
        copy->serialize(again);
        REQUIRE(again.len() == buffer.len());
        CHECK(std::memcmp(again.data(), buffer.data(), buffer.len()) == 0);
    }

    World cleared = restored.clone();
    cleared.ecs().get<BuffListComponent>(h.self).summonDeathHook = {};
    cleared.ecs().get<BuffListComponent>(h.self).dummyRattleSerial = 0;
    CHECK(cleared.hash() == baseline);
    ByteBuffer clearedBytes;
    cleared.serialize(clearedBytes);
    REQUIRE(clearedBytes.len() == baselineBytes.len());
    CHECK(std::memcmp(clearedBytes.data(), baselineBytes.data(), baselineBytes.len()) == 0);
    clearedBytes.resetPosition();
    World emptyRestored;
    REQUIRE(emptyRestored.deserialize(clearedBytes));
    const auto& emptySlots = emptyRestored.ecs().get<BuffListComponent>(h.self);
    CHECK(emptySlots.summonDeathHook.holder.value == 0);
    CHECK(emptySlots.summonDeathHook.serial == 0);
    CHECK(emptySlots.dummyRattleSerial == 0);
    CHECK(emptyRestored.hash() == baseline);
    ByteBuffer emptyAgain;
    emptyRestored.serialize(emptyAgain);
    REQUIRE(emptyAgain.len() == clearedBytes.len());
    CHECK(std::memcmp(emptyAgain.data(), clearedBytes.data(), clearedBytes.len()) == 0);

    for (int frame = 0; frame < 3; ++frame)
    {
        tickOnce(h.world);
        tickOnce(cloned);
        tickOnce(restored);
        CHECK(cloned.hash() == h.world.hash());
        CHECK(restored.hash() == h.world.hash());
    }
}

TEST_CASE("F2a DeathCompleted queue roundtrips then flushes like other fact queues")
{
    Harness h;
    auto& queue = h.world.ecs().singleton<EventQueue<DeathCompletedEvent>>();
    queue.push(DeathCompletedEvent{h.self, h.other});
    queue.push(DeathCompletedEvent{h.other, h.self});
    REQUIRE(queue.items.size() == 2);
    CHECK(queue.items[0].entity == h.self);
    CHECK(queue.items[1].killer == h.self);

    ByteBuffer buffer;
    h.world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    const auto& restoredQueue = restored.ecs().singleton<EventQueue<DeathCompletedEvent>>();
    REQUIRE(restoredQueue.items.size() == 2);
    CHECK(restoredQueue.items[0].entity == h.self);
    CHECK(restoredQueue.items[0].killer == h.other);
    CHECK(restoredQueue.items[1].entity == h.other);
    CHECK(restoredQueue.items[1].killer == h.self);

    const auto deathBefore = h.world.ecs().singleton<EventQueue<DeathEvent>>().items.size();
    tickOnce(h.world);
    CHECK(h.world.ecs().singleton<EventQueue<DeathCompletedEvent>>().empty());
    CHECK(h.world.ecs().singleton<EventQueue<DeathEvent>>().items.size() == deathBefore);
    CHECK(h.world.ecs().singleton<EventQueue<DeathEvent>>().empty());
}

TEST_CASE("F2a presentation maps FightTip SceneTitle HurtNumberTips InkScreen PortalDenied with seq ord")
{
    Harness h;
    const int32_t roomId = roomWithSceneName();
    const auto* roomCfg = conf::Config::instance().find<conf::RoomConfig>(roomId);
    REQUIRE(roomCfg != nullptr);
    const auto* portal = portalWithContentText();
    REQUIRE(portal != nullptr);
    REQUIRE(portal->closeSystemPx.size() >= 2);
    // 两个正式出生的门共享配置行；只比较捕获句柄，不通过配置 id 重新选择目标。
    const Entity portalEntity = room::rules::spawnPortal(h.world, portal->id, TransformComponent{}, 0, 1,
                                                        PortalLimitType::None, 0, {});
    const Entity otherPortal = room::rules::spawnPortal(h.world, portal->id, TransformComponent{}, 0, 1,
                                                       PortalLimitType::None, 0, {});
    REQUIRE(h.world.ecs().alive(portalEntity));
    REQUIRE(h.world.ecs().alive(otherPortal));
    REQUIRE(portalEntity != h.self);
    REQUIRE(portalEntity != otherPortal);

    CueEvent fight;
    fight.entity = h.self;
    fight.kind = CueKind::FightTip;
    fight.id = 42;
    CueEvent ink;
    ink.entity = h.self;
    ink.kind = CueKind::InkScreen;
    ink.id = 99;
    h.world.ecs().singleton<EventQueue<CueEvent>>().push(fight);
    h.world.ecs().singleton<EventQueue<CueEvent>>().push(ink);

    HitEvent miss;
    miss.target = h.self;
    miss.result = HitResult::Miss;
    HitEvent dodge;
    dodge.target = h.self;
    dodge.result = HitResult::Evade;
    h.world.ecs().singleton<EventQueue<HitEvent>>().push(miss);
    h.world.ecs().singleton<EventQueue<HitEvent>>().push(dodge);

    RoomEvent entered;
    entered.kind = RoomEventKind::RoomEntered;
    entered.payload = roomId;
    RoomEvent denied;
    denied.kind = RoomEventKind::PortalDenied;
    denied.payload = portal->id;
    denied.entity = h.self;
    denied.reason = PortalDenialReason::KeyShortage;
    assignCapturedPortal(denied, portalEntity);
    h.world.ecs().singleton<EventQueue<RoomEvent>>().push(entered);
    h.world.ecs().singleton<EventQueue<RoomEvent>>().push(denied);
    auto& pendingDenied = h.world.ecs().singleton<EventQueue<RoomEvent>>().items.back();
    checkCapturedPortal(pendingDenied, portalEntity);
    checkCapturedPortalHashes(h.world, pendingDenied, pendingDenied, portalEntity, otherPortal);
    ByteBuffer pendingSnapshot;
    h.world.serialize(pendingSnapshot);
    pendingSnapshot.resetPosition();
    World pendingRestored;
    REQUIRE(pendingRestored.deserialize(pendingSnapshot));
    const auto& pendingEvents = pendingRestored.ecs().singleton<EventQueue<RoomEvent>>().items;
    REQUIRE(pendingEvents.size() == 2);
    CHECK(pendingEvents.back().kind == RoomEventKind::PortalDenied);
    CHECK(pendingEvents.back().entity == h.self);
    CHECK(pendingEvents.back().payload == portal->id);
    CHECK(pendingEvents.back().reason == PortalDenialReason::KeyShortage);
    checkCapturedPortal(pendingEvents.back(), portalEntity);
    CHECK(hashCanonical(pendingEvents.back()) == hashCanonical(pendingDenied));
    CHECK(pendingRestored.hash() == h.world.hash());
    ByteBuffer pendingAgain;
    pendingRestored.serialize(pendingAgain);
    REQUIRE(pendingAgain.len() == pendingSnapshot.len());
    CHECK(std::memcmp(pendingAgain.data(), pendingSnapshot.data(), pendingSnapshot.len()) == 0);
    h.tickWorld();

    const auto& queue = h.world.ecs().singleton<PresentationEvents>();
    REQUIRE_FALSE(queue.events.empty());
    for (size_t i = 0; i < queue.events.size(); ++i)
    {
        CHECK(queue.events[i].ordinal == i);
        CHECK(queue.events[i].frame == h.world.frame());
        if (i > 0)
            CHECK(queue.events[i].seq == queue.events[i - 1].seq + 1);
    }

    const auto* fightTip = findPayload<FightTip>(queue);
    REQUIRE(fightTip != nullptr);
    CHECK(fightTip->fightTipsId == 42);
    const auto* inkScreen = findPayload<InkScreen>(queue);
    REQUIRE(inkScreen != nullptr);
    CHECK(inkScreen->spineId == 99);
    size_t hurtTips = 0;
    for (const auto& event : queue.events)
        if (const auto* tip = std::get_if<HurtNumberTips>(&event.payload))
        {
            CHECK((tip->text == "MISS" || tip->text == "DODGE"));
            ++hurtTips;
        }
    CHECK(hurtTips == 2);
    REQUIRE(roomCfg->sceneName > 0);
    const auto* title = findPayload<SceneTitle>(queue);
    REQUIRE(title != nullptr);
    CHECK(title->nameTextId == roomCfg->sceneName);
    const auto* portalDenied = findPayload<PortalDenied>(queue);
    REQUIRE(portalDenied != nullptr);
    CHECK(portalDenied->reason == PortalDenialReason::KeyShortage);
    CHECK(portalDenied->contentTextId == portal->closeSystemPx[1]);
    checkCapturedPortal(*portalDenied, portalEntity);
    for (auto& event : h.world.ecs().singleton<PresentationEvents>().events)
        if (auto* payload = std::get_if<PortalDenied>(&event.payload))
        {
            CHECK(event.entity == h.self);
            checkCapturedPortalHashes(h.world, *payload, event, portalEntity, otherPortal);
        }

    ByteBuffer buffer;
    h.world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    const auto& restoredQueue = restored.ecs().singleton<PresentationEvents>();
    CHECK(restored.hash() == h.world.hash());
    ByteBuffer again;
    restored.serialize(again);
    REQUIRE(again.len() == buffer.len());
    CHECK(std::memcmp(again.data(), buffer.data(), buffer.len()) == 0);
    REQUIRE(restoredQueue.events.size() == queue.events.size());
    CHECK(restoredQueue.nextSeq == queue.nextSeq);
    for (size_t i = 0; i < queue.events.size(); ++i)
    {
        CHECK(restoredQueue.events[i].seq == queue.events[i].seq);
        CHECK(restoredQueue.events[i].ordinal == queue.events[i].ordinal);
        CHECK(restoredQueue.events[i].payload.index() == queue.events[i].payload.index());
        CHECK(hashCanonical(restoredQueue.events[i]) == hashCanonical(queue.events[i]));
        if (const auto* payload = std::get_if<PortalDenied>(&restoredQueue.events[i].payload))
        {
            CHECK(restoredQueue.events[i].entity == h.self);
            checkCapturedPortal(*payload, portalEntity);
        }
    }
}

TEST_CASE("F2a RoomEntered replaces sceneName tip after warning and before Process")
{
    bool withWarning = false;
    SUBCASE("boss warning emits and expires before SceneTitle at Tip") { withWarning = true; }
    SUBCASE("no-warning control still emits SceneTitle at Tip") {}

    SceneTitleFixture fixture(withWarning);
    World world = fixture.makeWorld();
    const int32_t roomId = fixture.room().id;
    const auto& roomCfg = world.ecs().singleton<mugen::sim::RoomState>().config;
    REQUIRE(roomCfg.sceneName > 0);
    std::optional<uint64_t> warningFrame;
    std::optional<uint64_t> sceneFrame;
    std::optional<uint64_t> fightFrame;
    std::optional<uint64_t> enteredTraceFrame;
    bool tipEnteredAtScene = false;
    bool processPendingAtScene = false;
    bool processEnteredAtScene = false;
    for (int i = 0; i < 64; ++i)
    {
        tickOnce(world);
        const auto& events = world.ecs().singleton<PresentationEvents>();
        const auto& room = world.ecs().singleton<mugen::sim::RoomState>();
        if (withWarning && !warningFrame)
        {
            CHECK(findPayload<SceneTitle>(events) == nullptr);
            CHECK(findPayload<FightTip>(events) == nullptr);
        }
        for (const auto& event : events.events)
        {
            if (std::holds_alternative<RoomWarning>(event.payload) && !warningFrame)
                warningFrame = event.frame;
            if (const auto* title = std::get_if<SceneTitle>(&event.payload))
            {
                CHECK(title->nameTextId == roomCfg.sceneName);
                if (!sceneFrame)
                {
                    sceneFrame = event.frame;
                    bool tipChanged = false;
                    bool processChanged = false;
                    for (const auto& same : events.events)
                    {
                        const auto* changed = std::get_if<RoomStateChanged>(&same.payload);
                        if (!changed)
                            continue;
                        tipChanged = tipChanged || changed->state == static_cast<int32_t>(mugen::RoomState::Tip);
                        processChanged =
                            processChanged || changed->state == static_cast<int32_t>(mugen::RoomState::Process);
                    }
                    tipEnteredAtScene = tipChanged || room.state == mugen::RoomState::Tip;
                    processPendingAtScene = std::find(room.pending.begin(), room.pending.end(),
                                                      mugen::RoomState::Process) != room.pending.end();
                    processEnteredAtScene = processChanged || room.state == mugen::RoomState::Process;
                }
            }
            if (const auto* fight = std::get_if<FightTip>(&event.payload))
            {
                CHECK(fight->fightTipsId == roomCfg.openTips);
                if (!fightFrame)
                    fightFrame = event.frame;
            }
        }
        for (const auto& line : world.traceLines())
            if (line == "roomentered " + std::to_string(roomId) && !enteredTraceFrame)
                enteredTraceFrame = world.frame();
        if (sceneFrame && enteredTraceFrame)
            break;
    }
    if (roomCfg.openTips != -1)
        REQUIRE(fightFrame.has_value());
    REQUIRE(sceneFrame.has_value());
    REQUIRE(enteredTraceFrame.has_value());
    CHECK(*enteredTraceFrame == *sceneFrame);
    CHECK(tipEnteredAtScene);
    CHECK(processPendingAtScene);
    CHECK_FALSE(processEnteredAtScene);
    CHECK(world.ecs().singleton<mugen::sim::RoomState>().state != mugen::RoomState::Process);
    if (withWarning)
    {
        REQUIRE(warningFrame.has_value());
        CHECK(*warningFrame < *sceneFrame);
        if (fightFrame)
            CHECK(*warningFrame < *fightFrame);
        CHECK(world.ecs().singleton<mugen::sim::RoomState>().warning.phase == BossWarningPhase::Inactive);
    }
    else
        CHECK_FALSE(warningFrame.has_value());
}

TEST_CASE("S4e Ability foundation defaults and independent hash sensitivity are codec-only representation")
{
    Harness h;
    const Entity stale = h.world.ecs().create();
    h.world.ecs().destroy(stale);
    h.world.ecs().flushDestroyed();
    const Entity reused = h.world.ecs().create();
    REQUIRE(reused.index() == stale.index());
    REQUIRE(reused.generation() != stale.generation());
    CHECK_FALSE(h.world.ecs().alive(stale));
    CHECK(h.world.ecs().alive(reused));
    if (!h.world.ecs().has<AbilityListComponent>(h.self))
        h.world.ecs().add(h.self, AbilityListComponent{});
    h.world.ecs().add(reused, EffectInfoComponent{});

    auto& abilities = h.world.ecs().get<AbilityListComponent>(h.self);
    auto& ability = abilities.instances.emplace_back();
    auto& effect = h.world.ecs().get<EffectInfoComponent>(reused);
    auto& queue = h.world.ecs().singleton<EventQueue<SpawnRequest>>();
    REQUIRE(queue.empty());
    queue.push(SpawnRequest{});
    auto& request = queue.items.front();
    const AbilityRef empty;
    CHECK(empty.holder.value == 0);
    CHECK(empty.serial == 0);
    CHECK_FALSE(ability.active);
    CHECK(ability.boundSkill == -1);
    CHECK(ability.target.value == 0);
    CHECK(ability.spineElapsed == Fixed{});
    CHECK(ability.rootEffects.empty());
    CHECK_FALSE(abilities.hitCritical);
    CHECK(request.source.creatorKind == EffectCreatorKind::Ordinary);
    CHECK(request.abilityRootCreator.holder.value == 0);
    CHECK(request.abilityRootCreator.serial == 0);
    CHECK(effect.creatorKind == EffectCreatorKind::Ordinary);
    // 实体组合、世代复用与空载荷就位后取基线；后续赋值仅验证反射编码。
    const uint64_t baseline = h.world.hash();
    ByteBuffer baselineBytes;
    h.world.serialize(baselineBytes);

    ability.active = true;
    CHECK(h.world.hash() != baseline);
    ability.active = false;
    CHECK(h.world.hash() == baseline);
    ability.boundSkill = 77;
    CHECK(h.world.hash() != baseline);
    ability.boundSkill = -1;
    CHECK(h.world.hash() == baseline);
    ability.target = stale;
    const uint64_t staleTarget = h.world.hash();
    CHECK(staleTarget != baseline);
    ability.target = reused;
    CHECK(h.world.hash() != staleTarget);
    ability.target = {};
    CHECK(h.world.hash() == baseline);
    ability.spineElapsed = Fixed::fromInt(3);
    CHECK(h.world.hash() != baseline);
    ability.spineElapsed = {};
    CHECK(h.world.hash() == baseline);
    ability.rootEffects = {stale};
    const uint64_t staleRoot = h.world.hash();
    CHECK(staleRoot != baseline);
    ability.rootEffects = {reused};
    CHECK(h.world.hash() != staleRoot);
    ability.rootEffects = {stale, reused};
    const uint64_t orderedRoots = h.world.hash();
    CHECK(orderedRoots != baseline);
    ability.rootEffects = {reused, stale};
    CHECK(h.world.hash() != orderedRoots);
    ability.rootEffects.clear();
    CHECK(h.world.hash() == baseline);
    abilities.hitCritical = true;
    CHECK(h.world.hash() != baseline);
    abilities.hitCritical = false;
    CHECK(h.world.hash() == baseline);

    request.source.creatorKind = EffectCreatorKind::Capability;
    CHECK(h.world.hash() != baseline);
    request.source.creatorKind = EffectCreatorKind::Ordinary;
    CHECK(h.world.hash() == baseline);
    request.abilityRootCreator.holder = h.self;
    const uint64_t selfHolder = h.world.hash();
    CHECK(selfHolder != baseline);
    request.abilityRootCreator.holder = h.other;
    CHECK(h.world.hash() != selfHolder);
    request.abilityRootCreator.holder = stale;
    const uint64_t staleHolder = h.world.hash();
    CHECK(staleHolder != baseline);
    request.abilityRootCreator.holder = reused;
    CHECK(h.world.hash() != staleHolder);
    request.abilityRootCreator.holder = {};
    CHECK(h.world.hash() == baseline);
    request.abilityRootCreator.serial = 17;
    const uint64_t firstSerial = h.world.hash();
    CHECK(firstSerial != baseline);
    request.abilityRootCreator.serial = 23;
    CHECK(h.world.hash() != firstSerial);
    request.abilityRootCreator.serial = 0;
    CHECK(h.world.hash() == baseline);
    effect.creatorKind = EffectCreatorKind::Capability;
    CHECK(h.world.hash() != baseline);
    effect.creatorKind = EffectCreatorKind::Ordinary;
    CHECK(h.world.hash() == baseline);

    // 不 tick 人工请求，也不据赋值声称能力准入、绑定、停止、登记或暴击生产已实现。
    ByteBuffer cleared;
    h.world.serialize(cleared);
    REQUIRE(cleared.len() == baselineBytes.len());
    CHECK(std::memcmp(cleared.data(), baselineBytes.data(), baselineBytes.len()) == 0);
}

TEST_CASE("S4e Ability foundation nondefault clone serialize and clear are codec-only representation")
{
    Harness h;
    const Entity stale = h.world.ecs().create();
    h.world.ecs().destroy(stale);
    h.world.ecs().flushDestroyed();
    const Entity reused = h.world.ecs().create();
    REQUIRE(reused.index() == stale.index());
    REQUIRE(reused.generation() != stale.generation());
    CHECK_FALSE(h.world.ecs().alive(stale));
    CHECK(h.world.ecs().alive(reused));
    if (!h.world.ecs().has<AbilityListComponent>(h.self))
        h.world.ecs().add(h.self, AbilityListComponent{});
    h.world.ecs().add(reused, EffectInfoComponent{});
    auto& abilities = h.world.ecs().get<AbilityListComponent>(h.self);
    const size_t abilityIndex = abilities.instances.size();
    abilities.instances.emplace_back();
    auto& queue = h.world.ecs().singleton<EventQueue<SpawnRequest>>();
    REQUIRE(queue.empty());
    queue.push(SpawnRequest{});
    // 基线包含相同实体组合与空能力/请求；仅比较编码字段，不执行生命周期。
    const uint64_t baseline = h.world.hash();
    ByteBuffer baselineBytes;
    h.world.serialize(baselineBytes);

    auto& ability = abilities.instances[abilityIndex];
    ability.active = true;
    ability.boundSkill = 88;
    ability.target = h.other;
    ability.spineElapsed = Fixed::fromInt(7);
    ability.rootEffects = {stale, reused, h.other};
    abilities.hitCritical = true;
    queue.items.front().source.creatorKind = EffectCreatorKind::Capability;
    queue.items.front().abilityRootCreator = {reused, 17};
    h.world.ecs().get<EffectInfoComponent>(reused).creatorKind = EffectCreatorKind::Capability;
    const uint64_t nondefaultHash = h.world.hash();
    CHECK(nondefaultHash != baseline);

    World cloned = h.world.clone();
    ByteBuffer buffer;
    h.world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    for (World* copy : {&cloned, &restored})
    {
        const auto& list = copy->ecs().get<AbilityListComponent>(h.self);
        REQUIRE(list.instances.size() == abilityIndex + 1);
        const auto& saved = list.instances[abilityIndex];
        CHECK(saved.active);
        CHECK(saved.boundSkill == 88);
        CHECK(saved.target == h.other);
        CHECK(saved.spineElapsed == Fixed::fromInt(7));
        REQUIRE(saved.rootEffects.size() == 3);
        CHECK(saved.rootEffects[0] == stale);
        CHECK(saved.rootEffects[1] == reused);
        CHECK(saved.rootEffects[2] == h.other);
        CHECK_FALSE(copy->ecs().alive(saved.rootEffects[0]));
        CHECK(copy->ecs().alive(saved.rootEffects[1]));
        CHECK(list.hitCritical);
        const auto& pending = copy->ecs().singleton<EventQueue<SpawnRequest>>();
        REQUIRE(pending.items.size() == 1);
        CHECK(pending.items.front().source.creatorKind == EffectCreatorKind::Capability);
        CHECK(pending.items.front().abilityRootCreator.holder == reused);
        CHECK(pending.items.front().abilityRootCreator.serial == 17);
        CHECK(copy->ecs().get<EffectInfoComponent>(reused).creatorKind == EffectCreatorKind::Capability);
        CHECK(copy->hash() == nondefaultHash);
        ByteBuffer again;
        copy->serialize(again);
        REQUIRE(again.len() == buffer.len());
        CHECK(std::memcmp(again.data(), buffer.data(), buffer.len()) == 0);

        // 只复位本例修改的字段；根历史与排队引用不通过玩法清理。
        auto& clearedList = copy->ecs().get<AbilityListComponent>(h.self);
        auto& cleared = clearedList.instances[abilityIndex];
        cleared.active = false;
        cleared.boundSkill = -1;
        cleared.target = {};
        cleared.spineElapsed = {};
        cleared.rootEffects.clear();
        clearedList.hitCritical = false;
        auto& clearedRequest = copy->ecs().singleton<EventQueue<SpawnRequest>>().items.front();
        clearedRequest.source.creatorKind = EffectCreatorKind::Ordinary;
        clearedRequest.abilityRootCreator = {};
        copy->ecs().get<EffectInfoComponent>(reused).creatorKind = EffectCreatorKind::Ordinary;
        CHECK(copy->hash() == baseline);
        ByteBuffer clearedBytes;
        copy->serialize(clearedBytes);
        REQUIRE(clearedBytes.len() == baselineBytes.len());
        CHECK(std::memcmp(clearedBytes.data(), baselineBytes.data(), baselineBytes.len()) == 0);
    }
    // 不 tick 人工请求；此例不证明准入、绑定、停止、根登记或暴击作用域生产。
}
