#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/rollback/PresentationDelivery.h"
#include "mugen/sim/view/WorldView.h"

using namespace mugen;
using namespace mugen::sim;

namespace
{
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

World makeWorld()
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed   = 31;
    setup.mode   = WorldMode::Battle;
    setup.roomId = 2071501;
    const auto* room = conf::Config::instance().find<conf::RoomConfig>(2071501);
    REQUIRE(room != nullptr);
    PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level  = 1;
    player.camp   = 2;
    player.slot   = 0;
    player.isAi   = false;
    setup.players.push_back(player);
    setup.copyId    = 0;
    setup.aiEnabled = false;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

Entity roleByConfig(World& world, int32_t configId)
{
    Entity found;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.configId == configId && identity.kind == SpawnKind::Role &&
            !world.ecs().has<InactiveComponent>(entity))
            found = entity;
    });
    return found;
}
}  // namespace

TEST_CASE("transform system inactivates old form and links the new role")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    REQUIRE(hero.value != 0);
    REQUIRE(conf::Config::instance().find<conf::battle::RoleDef>(102) != nullptr);
    world.ecs().get<HealthComponent>(hero).hp -= Fixed::fromInt(1);
    world.ecs().get<TransformComponent>(hero).position.x += Fixed::fromInt(7);
    const Fixed hp = world.ecs().get<HealthComponent>(hero).hp;
    const auto pos = world.ecs().get<TransformComponent>(hero).position;

    TransformRequest request;
    request.entity       = hero;
    request.targetRoleId = 102;
    request.type         = 0;
    world.ecs().singleton<EventQueue<TransformRequest>>().push(request);
    runTransform(world);

    CHECK(world.ecs().alive(hero));
    CHECK(world.ecs().has<InactiveComponent>(hero));
    CHECK_FALSE(world.ecs().has<PlayerControlComponent>(hero));
    const Entity neu = roleByConfig(world, 102);
    REQUIRE(neu.value != 0);
    CHECK(neu.value != hero.value);
    CHECK(world.ecs().has<TransformLinkComponent>(hero));
    CHECK(world.ecs().has<TransformLinkComponent>(neu));
    const auto& oldLink = world.ecs().get<TransformLinkComponent>(hero);
    const auto& newLink = world.ecs().get<TransformLinkComponent>(neu);
    REQUIRE(oldLink.members.size() == 2);
    CHECK(oldLink.members == newLink.members);
    CHECK(world.ecs().get<HealthComponent>(neu).hp == hp);
    CHECK(world.ecs().get<TransformComponent>(neu).position.x == pos.x);
    CHECK(world.ecs().get<IdentityComponent>(neu).camp == EntityCamp::Our);
    CHECK(hero.generation() > 0);
    CHECK(neu.generation() > 0);
    CHECK(oldLink.members[0] == hero);
    CHECK(oldLink.members[1] == neu);
    CHECK(oldLink.index == 0);
    CHECK(newLink.index == 1);
    CHECK(world.ecs().singleton<EventQueue<TransformRequest>>().empty());
    size_t swapCues = 0;
    for (const auto& cue : world.ecs().singleton<EventQueue<CueEvent>>().items)
        if (cue.kind == CueKind::TransformSwap)
        {
            ++swapCues;
            CHECK(cue.entity == hero);
            CHECK(cue.id == 102);
            CHECK(static_cast<uint32_t>(cue.param) == neu.value);
        }
    CHECK(swapCues == 1);

    const auto presentationStart = world.ecs().singleton<PresentationEvents>().events.size();
    const auto sequenceStart = world.ecs().singleton<PresentationEvents>().nextSeq;
    runPresentation(world);
    const auto& presented = world.ecs().singleton<PresentationEvents>();
    size_t swaps = 0;
    size_t newSpawns = 0;
    for (size_t i = presentationStart; i < presented.events.size(); ++i)
    {
        const auto& event = presented.events[i];
        CHECK(event.frame == world.frame());
        CHECK(event.ordinal == i - presentationStart);
        CHECK(event.seq == sequenceStart + i - presentationStart);
        if (const auto* spawned = std::get_if<EntitySpawned>(&event.payload))
            if (event.entity == neu)
            {
                ++newSpawns;
                CHECK(spawned->configId == 102);
            }
        if (const auto* swap = std::get_if<TransformSwap>(&event.payload))
        {
            ++swaps;
            CHECK(event.entity == hero);
            CHECK(swap->oldEntity == hero);
            CHECK(swap->newEntity == neu);
            CHECK(newSpawns == 1);
        }
    }
    CHECK(swaps == 1);
    CHECK(newSpawns == 1);
    CHECK(presented.nextSeq == sequenceStart + presented.events.size() - presentationStart);

    World cloned = world.clone();
    CHECK(cloned.hash() == world.hash());
    CHECK(hashCanonical(cloned.ecs().singleton<PresentationEvents>()) == hashCanonical(presented));
    ByteBuffer snapshot;
    world.serialize(snapshot);
    snapshot.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(snapshot));
    CHECK(restored.hash() == world.hash());
    CHECK(hashCanonical(restored.ecs().singleton<PresentationEvents>()) == hashCanonical(presented));
    CHECK(restored.ecs().has<InactiveComponent>(hero));
    CHECK(restored.ecs().get<TransformLinkComponent>(neu).members == newLink.members);

    // 休眠原形只接受外观更新，仍然不能作为活动角色被普通查询读到。
    CHECK_FALSE(view::readEntityRoleInfo(restored, hero).valid);
    for (Entity member : {hero, neu})
    {
        const auto owner = view::readAppearanceOwner(restored, member);
        REQUIRE(owner.has_value());
        CHECK(owner->entity == hero);
        CHECK(owner->roleId == 101);
    }
    CHECK(restored.hash() == world.hash());
    restored.ecs().add(neu, DespawningComponent{});
    CHECK_FALSE(view::readAppearanceOwner(restored, hero).has_value());
    CHECK_FALSE(view::readAppearanceOwner(restored, neu).has_value());

    rollback::PresentationDelivery delivery(8);
    delivery.collect(world.frame(), presented.events);
    delivery.collect(world.frame(), restored.ecs().singleton<PresentationEvents>().events);
    REQUIRE(delivery.events().size() == presented.events.size());
    for (size_t i = 0; i < presented.events.size(); ++i)
        CHECK(hashCanonical(delivery.events()[i]) == hashCanonical(presented.events[i]));
    delivery.clearPending();
    delivery.collect(world.frame(), cloned.ecs().singleton<PresentationEvents>().events);
    CHECK(delivery.events().empty());
}

TEST_CASE("transform cue on role clip emits TransformRequest once")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    REQUIRE(hero.value != 0);

    int32_t clipId      = 0;
    int32_t transformId = 0;
    for (const auto& clip : conf::Config::instance().table<conf::battle::ClipDef>())
    {
        for (const auto& cue : clip.cues)
        {
            if (cue.kind == conf::battle::ClipCueKind::Transform && cue.transformId > 0 &&
                conf::Config::instance().find<conf::battle::RoleDef>(cue.transformId) != nullptr)
            {
                clipId      = clip.id;
                transformId = cue.transformId;
                break;
            }
        }
        if (clipId != 0)
            break;
    }
    REQUIRE(clipId != 0);

    auto& book = world.ecs().get<SkillBookComponent>(hero);
    REQUIRE_FALSE(book.skills.empty());
    world.ecs().get<SkillCastComponent>(hero).skill = 0;
    world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Attack;
    auto& timeline   = world.ecs().get<ActionTimelineComponent>(hero);
    timeline.clips = {clipId};
    REQUIRE(timeline::rules::enterClip(world, hero, clipId, false, false));

    int32_t count = 0;
    for (int i = 0; i < 180; ++i)
    {
        timeline::rules::advanceClip(world, hero);
        for (const auto& request : world.ecs().singleton<EventQueue<TransformRequest>>().items)
            if (request.entity == hero && request.targetRoleId == transformId)
                ++count;
        if (count > 0)
            break;
    }
    CHECK(count == 1);
    timeline::rules::advanceClip(world, hero);
    int32_t again = 0;
    for (const auto& request : world.ecs().singleton<EventQueue<TransformRequest>>().items)
        if (request.entity == hero && request.targetRoleId == transformId)
            ++again;
    CHECK(again == 1);
}
