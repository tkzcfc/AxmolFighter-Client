#include "doctest.h"
#include "BuffTestSupport.h"
#include "../support/ContentVfs.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/combat/CombatRules.h"
#include "mugen/sim/combat/DamageRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/avatar/data/AvatarAssetCache.h"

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
    setup.mapKey = room->mapKey;
    PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level  = 1;
    player.camp   = 2;
    player.slot   = 0;
    player.isAi   = false;
    setup.players.push_back(player);
    setup.stageId   = 0;
    setup.copyId    = 0;
    setup.aiEnabled = false;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

Entity roleByConfig(World& world, int32_t configId)
{
    Entity found;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.configId == configId && identity.kind == SpawnKind::Role)
            found = entity;
    });
    return found;
}

int32_t pickSummonRoleId()
{
    const auto& rows = conf::Config::instance().table<conf::battle::RoleDef>();
    for (const auto& row : rows)
        if (row.roleType == static_cast<int32_t>(EntityRoleType::kSummon))
            return row.id;
    for (const auto& row : rows)
        if (row.roleType >= 2 && row.roleType <= 4 && row.id != 61300 && row.id != 61320)
            return row.id;
    return 0;
}
}  // namespace

TEST_CASE("summon spawn inherits owner camp and expires by lifetime")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    REQUIRE(hero.value != 0);
    const int32_t roleId = pickSummonRoleId();
    REQUIRE(roleId != 0);
    const auto& heroId = world.ecs().get<IdentityComponent>(hero);
    const auto& heroTf = world.ecs().get<TransformComponent>(hero);

    SpawnRequest request;
    request.kind       = SpawnKind::Role;
    request.configId   = roleId;
    request.owner      = hero;
    request.position   = heroTf.position;
    request.towardX    = heroTf.towardX;
    request.lifetimeMs = 100;
    request.level      = heroId.level;
    request.camp       = static_cast<int32_t>(heroId.camp);
    request.isAi       = true;
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(request);
    life::rules::spawnFlush(world, SpawnStage::Lifecycle);

    Entity summoned;
    world.ecs().each<SummonComponent, IdentityComponent>([&](Entity entity, const SummonComponent& summon,
                                                             const IdentityComponent& identity) {
        if (summon.owner == hero && identity.configId == roleId)
            summoned = entity;
    });
    REQUIRE(summoned.value != 0);
    CHECK(world.ecs().get<IdentityComponent>(summoned).camp == heroId.camp);
    CHECK(world.ecs().get<SummonComponent>(summoned).root == hero);
    CHECK(world.ecs().get<SummonComponent>(summoned).remainingMs == Fixed::fromInt(100));

    bool expired = false;
    const uint64_t start = world.frame();
    for (uint64_t frame = start + 1; frame <= start + 20; ++frame)
    {
        world.tick(FrameInput{frame, {}, {}, {}});
        if (!world.ecs().alive(summoned) || world.ecs().get<HealthComponent>(summoned).dead ||
            world.ecs().get<RoleStateComponent>(summoned).deathRequested)
        {
            expired = true;
            break;
        }
    }
    CHECK(expired);
}

TEST_CASE("summon cue on effect clip queues a role SpawnRequest")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    REQUIRE(hero.value != 0);

    int32_t clipId   = 0;
    int32_t summonId = 0;
    for (const auto& clip : conf::Config::instance().table<conf::battle::EffectClipDef>())
    {
        for (const auto& cue : clip.cues)
        {
            if (cue.kind == conf::battle::ClipCueKind::Summon && cue.summonId > 0)
            {
                clipId   = clip.id;
                summonId = cue.summonId;
                break;
            }
        }
        if (clipId != 0)
            break;
    }
    REQUIRE(clipId != 0);
    REQUIRE(conf::Config::instance().find<conf::battle::RoleDef>(summonId) != nullptr);

    int32_t effectId = 0;
    for (const auto& row : conf::Config::instance().table<conf::battle::EffectDef>())
    {
        if (row.id > 0)
        {
            effectId = row.id;
            break;
        }
    }
    REQUIRE(effectId != 0);
    effect::rules::spawnFromRole(world, hero, effectId, {});
    life::rules::spawnFlush(world, SpawnStage::RoleTimeline);

    Entity effect;
    world.ecs().each<EffectInfoComponent>([&](Entity entity, const EffectInfoComponent& info) {
        if (info.configId == effectId && info.owner == hero)
            effect = entity;
    });
    REQUIRE(effect.value != 0);
    auto& timeline    = world.ecs().get<ActionTimelineComponent>(effect);
    timeline.clips  = {clipId};
    timeline.index  = 0;
    REQUIRE(timeline::rules::enterClip(world, effect, clipId, true, false));

    bool spawned = false;
    for (int i = 0; i < 120 && !spawned; ++i)
    {
        const bool done = timeline::rules::advanceClip(world, effect);
        for (const auto& request : world.ecs().singleton<EventQueue<SpawnRequest>>().items)
            if (request.kind == SpawnKind::Role && request.configId == summonId && request.owner == hero)
                spawned = true;
        if (done)
            break;
    }
    CHECK(spawned);
}

TEST_CASE("summon attack standard hurt resolves through its final root owner")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    REQUIRE(hero.value != 0);

    const auto& hurtRows = conf::Config::instance().table<conf::SkillHurtConfig>();
    REQUIRE_FALSE(hurtRows.empty());
    auto& heroIdentity = world.ecs().get<IdentityComponent>(hero);
    heroIdentity.level = hurtRows.front().id;
    auto& heroStats    = world.ecs().get<StatsComponent>(hero);
    heroStats.base[5]  = Fixed::fromInt(1234);
    const auto* heroHurtRow = conf::Config::instance().find<conf::SkillHurtConfig>(heroIdentity.level);
    REQUIRE(heroHurtRow != nullptr);
    const Fixed expected = heroStats.value(StatId::Atk) + Fixed::fromInt(heroHurtRow->hurt);

    const int32_t summonRoleId = pickSummonRoleId();
    REQUIRE(summonRoleId != 0);
    REQUIRE(conf::Config::instance().get<conf::battle::RoleDef>(summonRoleId).roleType ==
            static_cast<int32_t>(EntityRoleType::kSummon));
    const auto spawnSummon = [&](Entity owner) {
        const auto& ownerIdentity = world.ecs().get<IdentityComponent>(owner);
        const auto& ownerTransform = world.ecs().get<TransformComponent>(owner);
        SpawnRequest request;
        request.kind       = SpawnKind::Role;
        request.configId   = summonRoleId;
        request.owner      = owner;
        request.position   = ownerTransform.position;
        request.towardX    = ownerTransform.towardX;
        request.lifetimeMs = 100000;
        request.level      = ownerIdentity.level;
        request.camp       = static_cast<int32_t>(ownerIdentity.camp);
        request.isAi       = true;
        world.ecs().singleton<EventQueue<SpawnRequest>>().push(request);
        life::rules::spawnFlush(world, SpawnStage::Lifecycle);

        Entity summoned;
        world.ecs().each<SummonComponent, IdentityComponent>(
            [&](Entity entity, const SummonComponent& summon, const IdentityComponent& identity) {
                if (summon.owner == owner && identity.configId == summonRoleId)
                    summoned = entity;
            });
        return summoned;
    };

    const Entity summon = spawnSummon(hero);
    REQUIRE(summon.value != 0);
    world.ecs().get<StatsComponent>(summon).base[15] = Fixed::fromInt(9000);
    CHECK(combat::rules::standardHurt(world, summon) == expected);

    const Entity nestedSummon = spawnSummon(summon);
    REQUIRE(nestedSummon.value != 0);
    CHECK(world.ecs().get<SummonComponent>(nestedSummon).root == hero);
    CHECK(combat::rules::standardHurt(world, nestedSummon) == expected);

    int32_t effectId = 0;
    for (const auto& row : conf::Config::instance().table<conf::battle::EffectDef>())
        if (row.id > 0)
        {
            effectId = row.id;
            break;
        }
    REQUIRE(effectId != 0);
    effect::rules::spawnFromRole(world, nestedSummon, effectId, {});
    life::rules::spawnFlush(world, SpawnStage::RoleTimeline);

    Entity effect;
    world.ecs().each<EffectInfoComponent>([&](Entity entity, const EffectInfoComponent& info) {
        if (info.configId == effectId && info.owner == nestedSummon)
            effect = entity;
    });
    REQUIRE(effect.value != 0);
    CHECK(combat::rules::standardHurt(world, world.ecs().get<EffectInfoComponent>(effect).owner) == expected);

    // 标准伤害取主人；攻防倍率和增伤仍取召唤物自己的属性。
    auto& summonStats = world.ecs().get<StatsComponent>(nestedSummon);
    summonStats.base.fill({});
    summonStats.mods.clear();
    summonStats.base[static_cast<size_t>(StatId::Atk)] = "100"_fx;
    summonStats.mods.push_back({static_cast<int32_t>(conf::battle::BuffStat::AddHurt), "1"_fx});
    auto& targetStats = world.ecs().get<StatsComponent>(hero);
    targetStats.mods.clear();
    targetStats.base[static_cast<size_t>(StatId::Def)] = "100"_fx;
    const Fixed currentStandard = targetStats.value(StatId::Atk) + Fixed::fromInt(heroHurtRow->hurt);
    DrawPolicy policy;
    world.setDrawPolicy(&policy);
    conf::battle::HitDef hit;
    hit.hurtType = 0;
    hit.hurtRate = "2"_fx;
    combat::rules::HitContext ctx;
    ctx.effect   = effect;
    ctx.attacker = world.ecs().get<EffectInfoComponent>(effect).owner;
    ctx.target   = hero;
    ctx.hit      = &hit;
    combat::rules::computeDamage(world, ctx);
    CHECK_FALSE(ctx.critical);
    CHECK(ctx.damage >= currentStandard * "2"_fx - "1"_fx);
    CHECK(ctx.damage <= currentStandard * "2"_fx);

    effect::rules::spawnChild(world, effect, effectId);
    life::rules::spawnFlush(world, SpawnStage::EffectTimeline);
    Entity child;
    world.ecs().each<EffectInfoComponent>([&](Entity entity, const EffectInfoComponent& info) {
        if (entity != effect && info.configId == effectId && info.owner == nestedSummon)
            child = entity;
    });
    REQUIRE(child.value != 0);
    ctx.effect   = child;
    ctx.attacker = world.ecs().get<EffectInfoComponent>(child).owner;
    const Fixed parentDamage = ctx.damage;
    combat::rules::computeDamage(world, ctx);
    CHECK(ctx.damage == parentDamage);
}

TEST_CASE("standard hurt follows summon root role type and requires a valid owner")
{
    buff_test::Harness h;
    const Entity summon = buff_test::spawnActor(h.world, static_cast<int32_t>(EntityRoleType::kSummon), 2, 4);
    auto& identity = h.world.ecs().get<IdentityComponent>(summon);
    identity.owner = h.self;
    identity.rootOwner = h.self;

    SUBCASE("hero root uses hero attack and level")
    {
        const auto& row = conf::Config::instance().get<conf::SkillHurtConfig>(100);
        CHECK(combat::rules::standardHurt(h.world, summon) == "200"_fx + Fixed::fromInt(row.hurt));
    }
    SUBCASE("monster root uses monster base damage and level bracket")
    {
        identity.owner = h.other;
        identity.rootOwner = h.other;
        const auto& row = conf::Config::instance().get<conf::SkillHurtConfig>(10);
        CHECK(combat::rules::standardHurt(h.world, summon) == "50"_fx + Fixed::fromInt(row.monsterHurt));
    }
    SUBCASE("missing root has no standard hurt")
    {
        identity.rootOwner = {};
        CHECK(combat::rules::standardHurt(h.world, summon) == Fixed{});
    }
    SUBCASE("self ownership has no standard hurt")
    {
        identity.owner = summon;
        identity.rootOwner = summon;
        CHECK(combat::rules::standardHurt(h.world, summon) == Fixed{});
    }
    SUBCASE("destroyed root has no standard hurt")
    {
        h.world.ecs().destroy(h.self);
        h.world.ecs().flushDestroyed();
        CHECK(combat::rules::standardHurt(h.world, summon) == Fixed{});
    }
    SUBCASE("owned monster keeps its own standard hurt")
    {
        identity.roleType = EntityRoleType::kMonster;
        const auto& row = conf::Config::instance().get<conf::SkillHurtConfig>(10);
        CHECK(combat::rules::standardHurt(h.world, summon) == "50"_fx + Fixed::fromInt(row.monsterHurt));
    }
}
