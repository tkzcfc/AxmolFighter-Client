#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/motion/DisplacementRules.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <map>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 用真实配置装配法师与截图对应房间，关闭 AI 以隔离输入与位移。
World mageWorld()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    World world;
    WorldSetup setup;
    setup.seed = 31;
    setup.mode = WorldMode::Battle;
    setup.roomId = 2010101;
    setup.mapKey = config.get<conf::RoomConfig>(setup.roomId).mapKey;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(104);
    player.slot = 0;
    player.camp = 2;
    player.isAi = false;
    setup.players.push_back(player);
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

// 玩家槽位是角色句柄的唯一来源。
Entity mage(World& world)
{
    return world.ecs().singleton<PlayerSlots>().entities[0];
}

// 走正式特效装配与首片段入口，保留配置中的跟随和位移策略。
Entity spawnEffect(World& world, int32_t id, Fixed height)
{
    SpawnRequest request;
    request.kind = SpawnKind::Effect;
    request.configId = id;
    request.owner = mage(world);
    request.position = world.ecs().get<TransformComponent>(request.owner).position;
    request.position.y = height;
    request.vectorX = "1"_fx;
    return life::rules::materialize(world, request, SpawnStage::RoleTimeline);
}

// 输出定点原始值，避免追踪依赖渲染浮点转换。
void traceEffect(const char* mode, World& world, Entity entity, const char* phase)
{
    if (!std::getenv("MUGEN_MAGE_TRACE"))
        return;
    const auto& info = world.ecs().get<EffectInfoComponent>(entity);
    const auto& identity = world.ecs().get<IdentityComponent>(entity);
    const auto& position = world.ecs().get<TransformComponent>(entity).position;
    const auto& d = world.ecs().get<DisplacementComponent>(entity);
    const auto& timeline = world.ecs().get<ActionTimelineComponent>(entity);
    std::cout << "mage-trace mode=" << mode << " frame=" << world.frame() << " phase=" << phase
              << " effect=" << info.configId << " ordinal=" << identity.ordinal
              << " skill=" << info.skillId << " clip=" << timeline.clipId << " curve=" << d.curveId
              << " gravity=" << d.gravity.raw << " x=" << position.x.raw << " y=" << position.y.raw
              << " z=" << position.z.raw << " vy=" << d.velocity.y.raw << '\n';
}
}  // namespace

TEST_CASE("effect gravity: airborne nonfollowing no-curve effect stays at spawn height")
{
    auto world = mageWorld();
    const Entity effect = spawnEffect(world, 980020, Fixed::fromInt(120));
    REQUIRE_FALSE(world.ecs().has<FollowComponent>(effect));
    REQUIRE(world.ecs().get<DisplacementComponent>(effect).curveId == -1);
    CHECK(world.ecs().get<DisplacementComponent>(effect).gravity == Fixed{});
    for (int i = 0; i < 10; ++i)
        runDisplacement(world);
    CHECK(world.ecs().get<TransformComponent>(effect).position.y == Fixed::fromInt(120));
}

TEST_CASE("effect gravity: both reset branches restore entity defaults after a curve")
{
    auto world = mageWorld();
    const Entity effect = spawnEffect(world, 980020, Fixed::fromInt(120));
    const auto& damage = conf::Config::instance().get<conf::battle::EffectDef>(980012);
    REQUIRE_FALSE(damage.clips.empty());
    const int32_t curve = conf::Config::instance().get<conf::battle::EffectClipDef>(damage.clips.front()).displacementId;
    REQUIRE(curve != -1);
    for (const bool endAirborne : {false, true})
    {
        CAPTURE(endAirborne);
        REQUIRE(displacement::rules::set(world, effect, curve));
        displacement::rules::reset(world, effect, endAirborne);
        CHECK(world.ecs().get<DisplacementComponent>(effect).gravity == Fixed{});
        CHECK(world.ecs().get<DisplacementComponent>(effect).curveId == (endAirborne ? -1 : curve));
        runDisplacement(world);
        CHECK(world.ecs().get<TransformComponent>(effect).position.y == Fixed::fromInt(120));
        CHECK(world.ecs().get<DisplacementComponent>(effect).curveId == -1);
        REQUIRE(displacement::rules::set(world, mage(world), curve));
        world.ecs().get<TransformComponent>(mage(world)).position.y = Fixed::fromInt(120);
        displacement::rules::reset(world, mage(world), endAirborne);
        CHECK(world.ecs().get<DisplacementComponent>(mage(world)).gravity == "1"_fx);
        world.ecs().singleton<WorldClock>().frame = 1;
        runDisplacement(world);
        CHECK(world.ecs().get<TransformComponent>(mage(world)).position.y < Fixed::fromInt(120));
    }
}

TEST_CASE("effect gravity: actual explicitly gravitational effect still falls")
{
    auto world = mageWorld();
    // 真实特效的首片段使用显式重力曲线，不能被无曲线默认值覆盖。
    const Entity effect = spawnEffect(world, 292, Fixed::fromInt(120));
    REQUIRE_FALSE(world.ecs().has<FollowComponent>(effect));
    REQUIRE(world.ecs().get<DisplacementComponent>(effect).curveId == 364);
    traceEffect("explicit", world, effect, "spawn");
    REQUIRE(world.ecs().get<DisplacementComponent>(effect).gravity == "1"_fx);
    runDisplacement(world);
    traceEffect("explicit", world, effect, "step");
    CHECK(world.ecs().get<TransformComponent>(effect).position.y < Fixed::fromInt(120));
    CHECK(world.ecs().get<DisplacementComponent>(effect).velocity.y < Fixed{});
}

TEST_CASE("effect gravity: expired curve followed by reset preserves snapshot replay hashes")
{
    auto world = mageWorld();
    const Entity effect = spawnEffect(world, 980020, Fixed::fromInt(120));
    // 有限水平曲线自然耗尽后，下一段无曲线动作恢复特效默认重力。
    REQUIRE(displacement::rules::set(world, effect, 1));
    auto& d = world.ecs().get<DisplacementComponent>(effect);
    REQUIRE(d.gravity == Fixed{});
    for (int i = 0; i < 30; ++i)
        runDisplacement(world);
    REQUIRE(d.curveId == -1);
    displacement::rules::reset(world, effect);
    CHECK(d.gravity == Fixed{});
    ByteBuffer snapshot;
    world.serialize(snapshot);
    World restored;
    snapshot.resetPosition();
    REQUIRE(restored.deserialize(snapshot));
    REQUIRE(restored.hash() == world.hash());
    for (int i = 0; i < 20; ++i)
    {
        const FrameInput input{world.frame() + 1, {}, {}, {}};
        world.tick(input);
        restored.tick(input);
        CHECK(restored.hash() == world.hash());
    }
}

TEST_CASE("effect gravity: follow modes retain owner and grounded placement")
{
    auto world = mageWorld();
    world.ecs().get<TransformComponent>(mage(world)).position.y = Fixed::fromInt(120);
    const Entity effect = spawnEffect(world, 920210, Fixed::fromInt(120));
    REQUIRE(world.ecs().get<FollowComponent>(effect).mode == 1);
    displacement::rules::reset(world, effect);
    runDisplacement(world);
    runFollow(world);
    const auto placed = world.ecs().get<TransformComponent>(effect).position;
    effect::rules::placeFrom(world, effect, mage(world), false);
    CHECK(world.ecs().get<TransformComponent>(effect).position.y == placed.y);
    world.ecs().get<FollowComponent>(effect).mode = 2;
    runDisplacement(world);
    runFollow(world);
    CHECK(world.ecs().get<TransformComponent>(effect).position.y == Fixed{});
}

TEST_CASE("effect gravity: real mage held attack ground and airborne trace")
{
    Fixed initialHeight;
    const char* mode = "ground";
    SUBCASE("ground") {}
    SUBCASE("airborne")
    {
        initialHeight = Fixed::fromInt(500);
        mode = "airborne";
    }
    auto world = mageWorld();
    world.ecs().get<TransformComponent>(mage(world)).position.y = initialHeight;
    REQUIRE(conf::Config::instance().get<conf::SkillLeafConfig>(40010).skillId == 980000);
    const std::array<int32_t, 4> visuals{980010, 980020, 980030, 980040};
    const std::array<int32_t, 4> damageEffects{980012, 980022, 980032, 980042};
    for (size_t i = 0; i < visuals.size(); ++i)
    {
        const auto& visual = conf::Config::instance().get<conf::battle::EffectDef>(visuals[i]);
        REQUIRE(visual.resSpineId == 501);
        REQUIRE_FALSE(visual.clips.empty());
        REQUIRE(conf::Config::instance().get<conf::battle::EffectClipDef>(visual.clips.front()).displacementId == -1);
        if (i < 3)
            REQUIRE(visual.follow == 0);
        const auto& damage = conf::Config::instance().get<conf::battle::EffectDef>(damageEffects[i]);
        REQUIRE_FALSE(damage.clips.empty());
        const auto& clip = conf::Config::instance().get<conf::battle::EffectClipDef>(damage.clips.front());
        REQUIRE(clip.displacementId != -1);
        REQUIRE(conf::Config::instance().get<conf::DisplacementConfig>(clip.displacementId).gravity == Fixed{});
    }
    std::array<bool, 4> seen{};
    std::map<uint32_t, Fixed> heights;
    std::vector<int32_t> firstChain;
    bool stable = true;
    bool positive = false;
    int32_t previousSkill = -1;
    for (uint64_t frame = 1; frame <= 240; ++frame)
    {
        PlayerInput player;
        player.held = InputKey::Attack;
        player.pressed = frame == 1 ? InputKey::Attack : InputKey::None;
        world.tick(FrameInput{frame, {player}, {}, {}});
        const auto& cast = world.ecs().get<SkillCastComponent>(mage(world));
        const auto& book = world.ecs().get<SkillBookComponent>(mage(world));
        const int32_t skillId = cast.skill == kNoSkill ? -1 : book.skills[static_cast<size_t>(cast.skill)].configId;
        if (std::getenv("MUGEN_MAGE_TRACE") && skillId != previousSkill)
            std::cout << "mage-cast mode=" << mode << " frame=" << frame << " skill=" << skillId << '\n';
        if (skillId != previousSkill && skillId != -1 && firstChain.size() < 4)
            firstChain.push_back(skillId);
        previousSkill = skillId;
        world.ecs().each<EffectInfoComponent>([&](Entity entity, const EffectInfoComponent& info) {
            const auto it = std::find(visuals.begin(), visuals.end(), info.configId);
            if (it == visuals.end())
                return;
            const size_t index = static_cast<size_t>(it - visuals.begin());
            seen[index] = true;
            const auto& identity = world.ecs().get<IdentityComponent>(entity);
            const auto& position = world.ecs().get<TransformComponent>(entity).position;
            const auto [height, inserted] = heights.emplace(entity.value, position.y);
            if (index < 3)
            {
                stable &= position.y == height->second;
                positive |= position.y > Fixed{};
            }
            if (inserted || frame == identity.born.frame + 5 || frame == identity.born.frame + 10 || frame == 217)
                traceEffect(mode, world, entity, inserted ? "spawn" : "sample");
        });
    }
    CHECK(std::all_of(seen.begin(), seen.end(), [](bool value) { return value; }));
    const std::vector<int32_t> expectedChain{980000, 980010, 980020, 980030};
    CHECK(firstChain == expectedChain);
    CHECK(stable);
    CHECK(positive == (initialHeight > Fixed{}));
}
