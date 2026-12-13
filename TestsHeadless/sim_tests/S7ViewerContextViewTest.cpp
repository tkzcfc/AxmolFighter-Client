#include "doctest.h"
#include "mugen/sim/town/TownCommands.h"
#include "../support/ContentVfs.h"
#include "InputTestSupport.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/World.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/view/WorldView.h"

#include <algorithm>
#include <array>
#include <concepts>
#include <cstring>
#include <optional>
#include <utility>
#include <vector>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 使用 ViewerContext 的约定底层类型，不提前查找尚未声明的命名空间别名。
template <class V>
concept S7ViewerCollector = requires(const World& world, std::vector<V>& out, std::optional<Entity> viewer) {
    static_cast<void (*)(const World&, std::vector<V>&, std::optional<Entity>)>(&view::collectVisualEntities);
    { view::collectVisualEntities(world, out, viewer) } -> std::same_as<void>;
};

// 字段访问依赖模板参数，旧头文件缺少字段时仍能编译并报告断言失败。
template <class V>
concept S7OverheadFacts = requires(V& value) {
    { value.vertexPos } -> std::same_as<FixedVec2&>;
    { value.hpRatio } -> std::same_as<Fixed&>;
    { value.showOverheadHp } -> std::same_as<bool&>;
};

// 每个行为用例都明确失败；只有能力齐备才实例化直接访问新接口的测试体。
template <class Test>
void checkS7Capabilities(Test test)
{
    CHECK_MESSAGE(S7ViewerCollector<VisualEntityView>,
                  "S7 requires collectVisualEntities(world, out, optional<Entity>)");
    CHECK_MESSAGE(S7OverheadFacts<VisualEntityView>,
                  "S7 requires vertexPos, hpRatio and showOverheadHp projection facts");
    if constexpr (S7ViewerCollector<VisualEntityView> && S7OverheadFacts<VisualEntityView>)
        test.template operator()<VisualEntityView>();
}

// 使用真实配置、职业装配与生产工厂；无房间独立世界不引入房间导演和 AI 决策。
World makeS7World()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.seed = 73;
    setup.aiEnabled = false;
    const auto roleId = character_class::defaultRoleId(CharacterClass::kSwordman);
    REQUIRE(roleId.has_value());
    auto player = loadout::defaultSetup(*roleId);
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    World world;
    REQUIRE(world.init(setup));
    return world;
}

// 按明确的角色类型选真实行，排除出生 Buff 干扰；不猜测内容 id 的编码。
const RoleDef& s7RoleDef(EntityRoleType type)
{
    const auto& config = conf::Config::instance();
    if (type == EntityRoleType::kHero)
        return config.get<RoleDef>(*character_class::defaultRoleId(CharacterClass::kSwordman));
    const auto& roles = config.table<RoleDef>();
    const auto found = std::find_if(roles.begin(), roles.end(), [type](const auto& role) {
        return role.roleType == static_cast<int32_t>(type) &&
               std::none_of(role.buffIds.begin(), role.buffIds.end(), [](int32_t id) { return id > 0; });
    });
    REQUIRE(found != roles.end());
    return *found;
}

// 身份、生命与状态均由正式工厂装配，位置和阵营是显式出生请求。
Entity spawnS7Role(World& world, EntityRoleType type, EntityCamp camp, FixedVec3 position = {},
                   std::optional<uint32_t> playerSlot = std::nullopt)
{
    const auto& role = s7RoleDef(type);
    SpawnRequest request;
    request.kind = SpawnKind::Role;
    request.configId = role.id;
    request.level = 1;
    request.camp = static_cast<int32_t>(camp);
    request.position = position;
    request.hasPlayerSlot = playerSlot.has_value();
    request.playerSlot = playerSlot.value_or(0);
    const Entity entity = life::rules::materialize(world, request, SpawnStage::RoleTimeline);
    REQUIRE(world.ecs().alive(entity));
    REQUIRE(world.ecs().get<IdentityComponent>(entity).roleType == type);
    REQUIRE(world.ecs().has<HealthComponent>(entity));
    REQUIRE(world.ecs().has<StatusFlagsComponent>(entity));
    REQUIRE_FALSE(world.ecs().has<InactiveComponent>(entity));
    REQUIRE_FALSE(world.ecs().has<DespawningComponent>(entity));
    return entity;
}

// 真实玩家槽位存在时，nullopt 仍不得自动选择这个观察者。
Entity spawnS7Viewer(World& world)
{
    const Entity viewer = spawnS7Role(world, EntityRoleType::kHero, EntityCamp::Our, {}, 0);
    REQUIRE(view::playerEntity(world, 0) == viewer);
    return viewer;
}

// 受控查询事实：直接增减已有状态引用，不声称测试隐身 Buff 的自然取得路径。
void setS7Stealth(World& world, Entity entity, bool active)
{
    auto& flags = world.ecs().get<StatusFlagsComponent>(entity);
    while (flags.active(ExtraState::Stealth))
        flags.remove(ExtraState::Stealth);
    if (active)
        flags.add(ExtraState::Stealth);
    REQUIRE(flags.active(ExtraState::Stealth) == active);
}

// 受控资源边界只服务于只读投影，不替代生产扣血或死亡入口。
void setS7Health(World& world, Entity entity, Fixed hp, Fixed maxHp, bool dead = false)
{
    auto& health = world.ecs().get<HealthComponent>(entity);
    health.hp = hp;
    health.maxHp = maxHp;
    health.dead = dead;
}

// 四种非角色都走真实配置和各自工厂，不手工拼装实体组件。
std::array<Entity, 4> spawnS7NonRoles(World& world, Entity owner)
{
    const auto& config = conf::Config::instance();
    const auto& effects = config.table<EffectDef>();
    const auto effectDef = std::find_if(effects.begin(), effects.end(), [](const auto& effect) {
        return effect.collision == 0 && !effect.clips.empty() && effect.specialabilityId <= 0 &&
               std::none_of(effect.buffId.begin(), effect.buffId.end(), [](int32_t id) { return id > 0; });
    });
    REQUIRE(effectDef != effects.end());
    SpawnRequest request;
    request.kind = SpawnKind::Effect;
    request.configId = effectDef->id;
    request.owner = owner;
    const Entity effect = life::rules::materialize(world, request, SpawnStage::Lifecycle);
    const auto& obstacles = config.table<conf::ObstacleConfig>();
    const auto& goods = config.table<conf::GoodsConfig>();
    const auto& portals = config.table<conf::PortalConfig>();
    REQUIRE_FALSE(obstacles.empty());
    REQUIRE_FALSE(goods.empty());
    REQUIRE_FALSE(portals.empty());
    const TransformComponent transform;
    const Entity obstacle = room::rules::spawnObstacle(world, obstacles.front().id, transform, 1);
    const Entity item = room::rules::spawnGoods(world, goods.front().id, transform, false);
    const Entity portal = town::spawnTownPortal(world, portals.front().id, {});
    const std::array<Entity, 4> entities = {effect, obstacle, item, portal};
    for (const Entity entity : entities)
    {
        REQUIRE(world.ecs().alive(entity));
        REQUIRE(world.ecs().get<IdentityComponent>(entity).kind != SpawnKind::Role);
        REQUIRE_FALSE(world.ecs().has<HealthComponent>(entity));
    }
    return entities;
}

// 所有显式观察者查询都比较完整世界字节、规范哈希与随机状态。
template <class V>
    requires S7ViewerCollector<V>
void collectS7(const World& world, std::vector<V>& out, std::optional<Entity> viewer)
{
    ByteBuffer before;
    world.serialize(before);
    const uint64_t hash = world.hash();
    const uint64_t rng = hashCanonical(world.ecs().singleton<RngState>());
    view::collectVisualEntities(world, out, viewer);
    ByteBuffer after;
    world.serialize(after);
    CHECK(world.hash() == hash);
    CHECK(hashCanonical(world.ecs().singleton<RngState>()) == rng);
    REQUIRE(after.len() == before.len());
    CHECK(std::memcmp(after.data(), before.data(), before.len()) == 0);
}

// 按完整句柄定位，缺失是行为失败而不是返回一个伪造默认视图。
template <class V>
const V& s7Visual(const std::vector<V>& views, Entity entity)
{
    const auto found = std::find_if(views.begin(), views.end(), [entity](const auto& item) {
        return item.entity == entity;
    });
    REQUIRE(found != views.end());
    return *found;
}

// 顺序断言保留完整代际句柄，不把实体索引当作出生顺序。
template <class V>
std::vector<Entity> s7Entities(const std::vector<V>& views)
{
    std::vector<Entity> entities;
    for (const auto& item : views)
        entities.push_back(item.entity);
    return entities;
}

// 克隆与恢复比较全部现有投影字段，以及新增的三项头顶事实。
template <class V>
void checkS7VisualsEqual(const std::vector<V>& left, const std::vector<V>& right)
{
    REQUIRE(left.size() == right.size());
    for (size_t i = 0; i < left.size(); ++i)
    {
        const auto& a = left[i];
        const auto& b = right[i];
        CHECK(a.entity == b.entity);
        CHECK(a.kind == b.kind);
        CHECK(a.roleActivity == b.roleActivity);
        CHECK(a.configId == b.configId);
        CHECK(a.position.x == b.position.x);
        CHECK(a.position.y == b.position.y);
        CHECK(a.position.z == b.position.z);
        CHECK(a.towardX == b.towardX);
        CHECK(a.vectorZ == b.vectorZ);
        CHECK(a.motionFile == b.motionFile);
        CHECK(a.motionName == b.motionName);
        CHECK(a.entryId == b.entryId);
        CHECK(a.loop == b.loop);
        CHECK(a.timeMs == b.timeMs);
        CHECK(a.actionScale == b.actionScale);
        CHECK(a.ghostActive == b.ghostActive);
        CHECK(a.ghostSamplingPaused == b.ghostSamplingPaused);
        CHECK(a.vertexPos.x == b.vertexPos.x);
        CHECK(a.vertexPos.y == b.vertexPos.y);
        CHECK(a.hpRatio == b.hpRatio);
        CHECK(a.showOverheadHp == b.showOverheadHp);
    }
}

// 连续帧对照不只比较散列，也比较序列化字节与随机流。
void checkS7WorldsEqual(const World& left, const World& right)
{
    CHECK(left.hash() == right.hash());
    CHECK(hashCanonical(left.ecs().singleton<RngState>()) == hashCanonical(right.ecs().singleton<RngState>()));
    ByteBuffer a;
    ByteBuffer b;
    left.serialize(a);
    right.serialize(b);
    REQUIRE(a.len() == b.len());
    CHECK(std::memcmp(a.data(), b.data(), a.len()) == 0);
}
}  // namespace

TEST_CASE("S7 viewer context: explicit nullopt preserves stealth and the default collection")
{
    checkS7Capabilities([]<class V>() {
        World world = makeS7World();
        const Entity viewer = spawnS7Viewer(world);
        const Entity target = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::Enemy);
        REQUIRE(hasAny(world.ecs().get<IdentityComponent>(viewer).hostileMask, EntityCamp::Enemy));
        setS7Stealth(world, target, true);
        setS7Health(world, target, "25"_fx, "100"_fx);
        std::vector<V> explicitNone;
        collectS7(world, explicitNone, std::nullopt);
        CHECK(s7Visual(explicitNone, target).showOverheadHp);
        CHECK(s7Visual(explicitNone, target).hpRatio == "0.25"_fx);
        std::vector<V> implicitNone;
        view::collectVisualEntities(world, implicitNone);
        checkS7VisualsEqual(explicitNone, implicitNone);
        collectS7(world, explicitNone, std::optional<Entity>{viewer});
        const auto filtered = s7Entities(explicitNone);
        CHECK(std::find(filtered.begin(), filtered.end(), target) == filtered.end());
        collectS7(world, explicitNone, std::nullopt);
        checkS7VisualsEqual(explicitNone, implicitNone);
    });
}

TEST_CASE("S7 viewer context: explicit hostile viewer filters only active hostile stealth")
{
    checkS7Capabilities([]<class V>() {
        World world = makeS7World();
        const Entity viewer = spawnS7Viewer(world);
        const Entity hostile = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::Enemy);
        const Entity friendly = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::OurFriend);
        const Entity neutral = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::Neutral);
        // 受控掩码明确不敌对中立；中立是否友好不能从阵营名称猜测。
        world.ecs().get<IdentityComponent>(viewer).hostileMask = EntityCamp::Enemy;
        for (const Entity entity : {hostile, friendly, neutral})
        {
            setS7Stealth(world, entity, true);
            setS7Health(world, entity, "50"_fx, "100"_fx);
        }
        std::vector<V> views;
        collectS7(world, views, std::optional<Entity>{viewer});
        CHECK(s7Entities(views) == std::vector<Entity>{viewer, friendly, neutral});
        CHECK(s7Visual(views, friendly).showOverheadHp);
        CHECK(s7Visual(views, neutral).showOverheadHp);
        setS7Stealth(world, hostile, false);
        collectS7(world, views, std::optional<Entity>{viewer});
        CHECK(s7Entities(views) == std::vector<Entity>{viewer, hostile, friendly, neutral});
        CHECK(s7Visual(views, hostile).showOverheadHp);
        // 缺少状态组件不是隐身事实。
        world.ecs().remove<StatusFlagsComponent>(hostile);
        collectS7(world, views, std::optional<Entity>{viewer});
        CHECK(s7Visual(views, hostile).showOverheadHp);
    });
}

TEST_CASE("S7 viewer context: Identity masks alone determine directional hostility")
{
    checkS7Capabilities([]<class V>() {
        World world = makeS7World();
        const Entity viewer = spawnS7Viewer(world);
        const Entity target = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::OurFriend);
        setS7Stealth(world, target, true);
        auto& viewerIdentity = world.ecs().get<IdentityComponent>(viewer);
        auto& targetIdentity = world.ecs().get<IdentityComponent>(target);
        // 受控单向关系故意违背默认阵营映射，阻止视图重算或反向读取敌对掩码。
        viewerIdentity.hostileMask = EntityCamp::OurFriend | EntityCamp::EnemyFriend;
        targetIdentity.hostileMask = kNoCamp;
        std::vector<V> views;
        collectS7(world, views, std::optional<Entity>{viewer});
        CHECK(s7Entities(views) == std::vector<Entity>{viewer});
        viewerIdentity.camp = EntityCamp::Enemy;
        collectS7(world, views, std::optional<Entity>{viewer});
        CHECK(s7Entities(views) == std::vector<Entity>{viewer});
        viewerIdentity.hostileMask = kNoCamp;
        targetIdentity.hostileMask = EntityCamp::Enemy;
        collectS7(world, views, std::optional<Entity>{viewer});
        CHECK(s7Entities(views) == std::vector<Entity>{viewer, target});
        viewerIdentity.hostileMask = EntityCamp::EnemyFriend;
        targetIdentity.camp = EntityCamp::Neutral | EntityCamp::EnemyFriend;
        collectS7(world, views, std::optional<Entity>{viewer});
        CHECK(s7Entities(views) == std::vector<Entity>{viewer});
        targetIdentity.camp = EntityCamp::Neutral;
        collectS7(world, views, std::optional<Entity>{viewer});
        CHECK(s7Entities(views) == std::vector<Entity>{viewer, target});
    });
}

TEST_CASE("S7 viewer context: live hidden and non-role viewers remain valid")
{
    checkS7Capabilities([]<class V>() {
        World world = makeS7World();
        const Entity viewer = spawnS7Viewer(world);
        const Entity target = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::Enemy);
        setS7Stealth(world, target, true);
        world.ecs().add(viewer, InactiveComponent{});
        std::vector<V> views;
        collectS7(world, views, std::optional<Entity>{viewer});
        CHECK(views.empty());
        world.ecs().remove<InactiveComponent>(viewer);
        life::rules::despawn(world, viewer, DespawnReason::ClipEnd);
        REQUIRE(world.ecs().alive(viewer));
        collectS7(world, views, std::optional<Entity>{viewer});
        CHECK(views.empty());
        const auto nonRoles = spawnS7NonRoles(world, target);
        const Entity obstacleViewer = nonRoles[1];
        REQUIRE_FALSE(world.ecs().has<RoleStateComponent>(obstacleViewer));
        REQUIRE_FALSE(world.ecs().has<HealthComponent>(obstacleViewer));
        // 非角色观察者也只依赖身份掩码，不要求角色、生命、可见或活动状态。
        world.ecs().get<IdentityComponent>(obstacleViewer).hostileMask = EntityCamp::Enemy;
        world.ecs().add(obstacleViewer, InactiveComponent{});
        collectS7(world, views, std::optional<Entity>{obstacleViewer});
        const auto filtered = s7Entities(views);
        CHECK(std::find(filtered.begin(), filtered.end(), target) == filtered.end());
        collectS7(world, views, std::nullopt);
        CHECK(s7Visual(views, target).entity == target);
        // 无效代际句柄和缺 Identity 的观察者由源码审查覆盖；这里不触发 abort。
    });
}

TEST_CASE("S7 viewer context: Monster and MonsterMachine alone expose overhead HP")
{
    checkS7Capabilities([]<class V>() {
        World world = makeS7World();
        const std::pair<EntityRoleType, bool> authoredTypes[] = {
            {EntityRoleType::kMonster, true}, {EntityRoleType::kMonsterMachine, true},
            {EntityRoleType::kHero, false}, {EntityRoleType::kElite, false},
            {EntityRoleType::kBoss, false}, {EntityRoleType::kSummon, false},
            {EntityRoleType::kMachine, false},
        };
        std::vector<V> views;
        for (const auto& [type, overhead] : authoredTypes)
        {
            CAPTURE(type);
            const Entity entity = spawnS7Role(world, type, EntityCamp::Enemy);
            setS7Health(world, entity, "50"_fx, "100"_fx);
            collectS7(world, views, std::nullopt);
            CHECK(s7Visual(views, entity).showOverheadHp == overhead);
            CHECK(s7Visual(views, entity).hpRatio == "0.5"_fx);
            if (overhead)
            {
                // 两个正例类型都必须服从受控 canonical dead 和缺少生命组件的边界。
                setS7Health(world, entity, "50"_fx, "100"_fx, true);
                collectS7(world, views, std::nullopt);
                CHECK_FALSE(s7Visual(views, entity).showOverheadHp);
                CHECK(s7Visual(views, entity).hpRatio == "0.5"_fx);
                world.ecs().remove<HealthComponent>(entity);
                collectS7(world, views, std::nullopt);
                CHECK_FALSE(s7Visual(views, entity).showOverheadHp);
                CHECK(s7Visual(views, entity).hpRatio == Fixed{});
            }
        }
        // 受控类型矩阵覆盖其余枚举，不声称这些类型使用该 Monster 配置自然出生。
        const Entity controlled = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::Enemy);
        setS7Health(world, controlled, "50"_fx, "100"_fx);
        for (const EntityRoleType type : {EntityRoleType::kNone, EntityRoleType::kCopperOre,
                                         EntityRoleType::kSilverOre, EntityRoleType::kGoldOre,
                                         EntityRoleType::kAthena, EntityRoleType::kCrystal})
        {
            CAPTURE(type);
            world.ecs().get<IdentityComponent>(controlled).roleType = type;
            collectS7(world, views, std::nullopt);
            CHECK_FALSE(s7Visual(views, controlled).showOverheadHp);
            CHECK(s7Visual(views, controlled).hpRatio == "0.5"_fx);
        }
    });
}

TEST_CASE("S7 viewer context: hpRatio clamps and missing health yields zero")
{
    checkS7Capabilities([]<class V>() {
        World world = makeS7World();
        const Entity target = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::Enemy);
        // 这些资源数值是只读边界探针；dead 始终为假，不能从零或负 HP 推断死亡。
        struct RatioCase
        {
            Fixed hp;
            Fixed maxHp;
            Fixed expected;
        };
        const RatioCase cases[] = {
            {"25"_fx, "100"_fx, "0.25"_fx}, {{}, "100"_fx, {}},
            {"100"_fx, "100"_fx, "1"_fx}, {"125"_fx, "100"_fx, "1"_fx},
            {"-25"_fx, "100"_fx, {}}, {"0.5"_fx, "2"_fx, "0.25"_fx},
            {"1"_fx, {}, {}}, {"1"_fx, "-1"_fx, {}}, {"-1"_fx, "-1"_fx, {}},
        };
        std::vector<V> views;
        for (const auto& example : cases)
        {
            CAPTURE(example.hp.raw);
            CAPTURE(example.maxHp.raw);
            setS7Health(world, target, example.hp, example.maxHp);
            REQUIRE_FALSE(health::rules::isDead(world.ecs().get<HealthComponent>(target)));
            collectS7(world, views, std::nullopt);
            const auto& visual = s7Visual(views, target);
            CHECK(visual.hpRatio == example.expected);
            CHECK(visual.hpRatio >= Fixed{});
            CHECK(visual.hpRatio <= "1"_fx);
            CHECK(visual.showOverheadHp);
        }
        // 从真实工厂角色移除生命组件，覆盖可视角色缺少资源的查询边界。
        world.ecs().remove<HealthComponent>(target);
        collectS7(world, views, std::nullopt);
        CHECK(s7Visual(views, target).hpRatio == Fixed{});
        CHECK_FALSE(s7Visual(views, target).showOverheadHp);
    });
}

TEST_CASE("S7 viewer context: canonical death hides overhead without removing active actors")
{
    checkS7Capabilities([]<class V>() {
        World world = makeS7World();
        const Entity target = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::Enemy);
        std::vector<V> views;
        // 受控 dead 与 HP 的交叉事实验证 canonical 谓词，不制造死亡事件或声称死亡流程覆盖。
        for (const bool dead : {false, true})
            for (const Fixed hp : {Fixed{}, "50"_fx})
            {
                CAPTURE(dead);
                CAPTURE(hp.raw);
                setS7Health(world, target, hp, "100"_fx, dead);
                REQUIRE(health::rules::isDead(world.ecs().get<HealthComponent>(target)) == dead);
                REQUIRE_FALSE(world.ecs().has<InactiveComponent>(target));
                REQUIRE_FALSE(world.ecs().has<DespawningComponent>(target));
                collectS7(world, views, std::nullopt);
                const auto& visual = s7Visual(views, target);
                CHECK(visual.entity == target);
                CHECK(visual.showOverheadHp == !dead);
                CHECK(visual.hpRatio == (hp == Fixed{} ? Fixed{} : "0.5"_fx));
            }
        world.ecs().add(target, InactiveComponent{});
        collectS7(world, views, std::nullopt);
        CHECK(views.empty());
        world.ecs().remove<InactiveComponent>(target);
        life::rules::despawn(world, target, DespawnReason::ClipEnd);
        REQUIRE(world.ecs().alive(target));
        collectS7(world, views, std::nullopt);
        CHECK(views.empty());
    });
}

TEST_CASE("S7 viewer context: role vertexPos is authored and every non-role resets overhead facts")
{
    checkS7Capabilities([]<class V>() {
        CHECK(V{}.vertexPos.x == Fixed{});
        CHECK(V{}.vertexPos.y == Fixed{});
        CHECK(V{}.hpRatio == Fixed{});
        CHECK_FALSE(V{}.showOverheadHp);
        World world = makeS7World();
        std::vector<V> views;
        views.reserve(16);
        std::vector<Entity> roles;
        for (const EntityRoleType type : {EntityRoleType::kHero, EntityRoleType::kMonster,
                                         EntityRoleType::kMonsterMachine})
        {
            const Entity entity = spawnS7Role(world, type, EntityCamp::Enemy);
            roles.push_back(entity);
            collectS7(world, views, std::nullopt);
            const auto& authored = conf::Config::instance().get<RoleDef>(
                world.ecs().get<IdentityComponent>(entity).configId);
            CAPTURE(authored.id);
            CHECK(s7Visual(views, entity).vertexPos.x == authored.vertexPos.x);
            CHECK(s7Visual(views, entity).vertexPos.y == authored.vertexPos.y);
        }
        const auto& monsterMachine = s7RoleDef(EntityRoleType::kMonsterMachine);
        REQUIRE((monsterMachine.vertexPos.x != Fixed{} || monsterMachine.vertexPos.y != Fixed{}));
        const auto nonRoles = spawnS7NonRoles(world, roles.front());
        const V* storage = views.data();
        // 污染旧槽，随后由非角色占用相同输出缓冲区，防止残留头顶偏移或生命事实。
        for (auto& item : views)
        {
            item.vertexPos = {"777"_fx, "888"_fx};
            item.hpRatio = "1"_fx;
            item.showOverheadHp = true;
        }
        for (const Entity role : roles)
            world.ecs().add(role, InactiveComponent{});
        collectS7(world, views, std::nullopt);
        CHECK(views.data() == storage);
        CHECK(s7Entities(views) == std::vector<Entity>(nonRoles.begin(), nonRoles.end()));
        for (const auto& visual : views)
        {
            CHECK(visual.kind != VisualEntityKind::Role);
            CHECK(visual.vertexPos.x == Fixed{});
            CHECK(visual.vertexPos.y == Fixed{});
            CHECK(visual.hpRatio == Fixed{});
            CHECK_FALSE(visual.showOverheadHp);
        }
    });
}

TEST_CASE("S7 viewer context: reused output preserves ECS order and excludes inactive and despawning actors")
{
    checkS7Capabilities([]<class V>() {
        World world = makeS7World();
        const Entity viewer = spawnS7Viewer(world);
        const Entity stealth = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::Enemy);
        const Entity inactive = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::Enemy);
        const Entity despawning = spawnS7Role(world, EntityRoleType::kMonsterMachine, EntityCamp::Enemy);
        const Entity survivor = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::OurFriend);
        std::vector<Entity> ecsOrder;
        world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent&) {
            ecsOrder.push_back(entity);
        });
        std::vector<V> views;
        views.reserve(ecsOrder.size() + 8);
        collectS7(world, views, std::nullopt);
        CHECK(s7Entities(views) == ecsOrder);
        REQUIRE(views.front().entity == viewer);
        // 固定首槽的动作事实不变时，调用方预留的字符串容量也必须保留。
        views.front().motionFile.reserve(1024);
        views.front().motionName.reserve(512);
        views.front().entryId.reserve(256);
        const std::array<size_t, 3> stringCapacity = {
            views.front().motionFile.capacity(), views.front().motionName.capacity(), views.front().entryId.capacity()};
        const V* storage = views.data();
        const size_t capacity = views.capacity();
        setS7Stealth(world, stealth, true);
        world.ecs().add(inactive, InactiveComponent{});
        life::rules::despawn(world, despawning, DespawnReason::ClipEnd);
        for (const std::optional<Entity> context : {std::optional<Entity>{viewer}, std::optional<Entity>{},
                                                    std::optional<Entity>{viewer}})
        {
            collectS7(world, views, context);
            CHECK(views.data() == storage);
            CHECK(views.capacity() == capacity);
            CHECK(views.front().motionFile.capacity() == stringCapacity[0]);
            CHECK(views.front().motionName.capacity() == stringCapacity[1]);
            CHECK(views.front().entryId.capacity() == stringCapacity[2]);
            auto expected = ecsOrder;
            std::erase_if(expected, [&](Entity entity) {
                return entity == inactive || entity == despawning || (context.has_value() && entity == stealth);
            });
            CHECK(s7Entities(views) == expected);
            CHECK(s7Visual(views, survivor).entity == survivor);
        }
        const Entity stale = survivor;
        town::destroyTownEntity(world, survivor);
        const Entity replacement = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::OurFriend);
        CHECK(replacement != stale);
        collectS7(world, views, std::optional<Entity>{viewer});
        CHECK(s7Entities(views) == std::vector<Entity>{viewer, replacement});
        CHECK(views.data() == storage);
        CHECK(views.capacity() == capacity);
        World empty = makeS7World();
        collectS7(empty, views, std::nullopt);
        CHECK(views.empty());
        CHECK(views.capacity() == capacity);
    });
}

TEST_CASE("S7 viewer context: queries preserve world bytes RNG and clone snapshot continuation")
{
    checkS7Capabilities([]<class V>() {
        World world = makeS7World();
        const Entity viewer = spawnS7Viewer(world);
        const Entity target = spawnS7Role(world, EntityRoleType::kMonster, EntityCamp::Enemy,
                                          {"500"_fx, {}, {}});
        setS7Stealth(world, target, true);
        ByteBuffer snapshot;
        world.serialize(snapshot);
        const uint64_t savedHash = world.hash();
        World cloned = world.clone();
        World restored;
        snapshot.resetPosition();
        REQUIRE(restored.deserialize(snapshot));
        // 世界先向前推进，再恢复同一快照，覆盖回退后的冷查询而非只复制当前输出。
        world.tick(inputtest::frameWith(world.frame() + 1, inputtest::dirInput(0, InputDirection::Right)));
        REQUIRE(world.frame() > cloned.frame());
        snapshot.resetPosition();
        REQUIRE(world.deserialize(snapshot));
        CHECK(world.hash() == savedHash);
        World unqueried = world.clone();
        std::vector<V> reference;
        std::vector<V> copy;
        for (int step = 0; step < 4; ++step)
        {
            CAPTURE(step);
            for (const std::optional<Entity> context : {std::optional<Entity>{viewer}, std::optional<Entity>{},
                                                        std::optional<Entity>{target}, std::optional<Entity>{viewer}})
            {
                collectS7(world, reference, context);
                collectS7(cloned, copy, context);
                checkS7VisualsEqual(reference, copy);
                collectS7(restored, copy, context);
                checkS7VisualsEqual(reference, copy);
                const auto entities = s7Entities(reference);
                CHECK((std::find(entities.begin(), entities.end(), target) != entities.end()) ==
                      (context != std::optional<Entity>{viewer}));
            }
            checkS7WorldsEqual(world, unqueried);
            checkS7WorldsEqual(world, cloned);
            checkS7WorldsEqual(world, restored);
            const auto direction = step % 2 == 0 ? InputDirection::Right : InputDirection::Neutral;
            const auto input = inputtest::frameWith(world.frame() + 1, inputtest::dirInput(0, direction));
            for (World* branch : {&world, &cloned, &restored, &unqueried})
                branch->tick(input);
            checkS7WorldsEqual(world, unqueried);
            checkS7WorldsEqual(world, cloned);
            checkS7WorldsEqual(world, restored);
        }
    });
}
