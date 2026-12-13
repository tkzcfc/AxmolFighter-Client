#include "doctest.h"
#include "mugen/avatar/AvatarPaths.h"
#include "mugen/avatar/data/SpineAssetQuery.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/World.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include <utility>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 合成表按原顺序完整恢复，查询用例不依赖资源加载或其它用例。
template <class T>
class ScopedRows
{
public:
    // 调用方提供按表键排序的有限行集。
    explicit ScopedRows(std::vector<T> rows) : m_saved(std::move(table())) { table() = std::move(rows); }
    // 恢复原有表及其动态载荷。
    ~ScopedRows() { table() = std::move(m_saved); }
    ScopedRows(const ScopedRows&) = delete;
    ScopedRows& operator=(const ScopedRows&) = delete;

private:
    // 仅在测试作用域中替换配置存储。
    static std::vector<T>& table()
    {
        return const_cast<std::vector<T>&>(conf::Config::instance().table<T>());
    }
    // 保存进入用例前的完整行集。
    std::vector<T> m_saved;
};

// 比较规范归档字节，包含所有动作字段及其缺省值。
std::vector<uint8_t> motionBytes(const MotionStateComponent& motion)
{
    ByteBuffer buffer;
    BinaryWriter writer(buffer);
    REQUIRE(writer.write(motion));
    writer.finish();
    return {buffer.data(), buffer.data() + buffer.len()};
}

// 完整快照用于确认资源查询不改写世界及随机数状态。
std::vector<uint8_t> worldBytes(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    return {buffer.data(), buffer.data() + buffer.len()};
}
}  // namespace

TEST_CASE("Spine asset query preserves missing rows and AvatarPaths path processing")
{
    conf::ResSpineConfig negative;
    negative.id = -7;
    negative.fileName = "/mugen/spine/role.v2/body.skel";
    negative.scale = "-2"_fx;
    conf::ResSpineConfig zero;
    zero.id = 0;
    zero.fileName = "/custom.dir/actor.json";
    conf::ResSpineConfig empty;
    empty.id = 11;
    ScopedRows<conf::ResSpineConfig> rows({negative, zero, empty});

    CHECK(avatar::motionFile(-8).empty());
    CHECK(avatar::motionFile(-6).empty());
    CHECK(avatar::motionFile(12).empty());
    CHECK(avatar::motionFile(11).empty());
    CHECK(avatar::motionFile(-7) == "/mugen/motion/role.v2/body.motion");
    CHECK(avatar::motionFile(0) == "/custom.dir/actor.motion");
    CHECK(avatar::motionFile(-7) == AvatarPaths::motionFileFromSpine(negative.fileName));
    CHECK(avatar::motionFile(0) == AvatarPaths::motionFileFromSpine(zero.fileName));
}

TEST_CASE("Spine asset query preserves role effect and room construction motion bytes")
{
    bool missing = false;
    SUBCASE("existing resource keeps its raw scale") {}
    SUBCASE("missing resource keeps empty motion and unit scale") { missing = true; }

    conf::ResSpineConfig spine;
    spine.id = 71;
    spine.fileName = "/mugen/spine/prototype.v2/body.skel";
    spine.scale = "-2"_fx;
    ScopedRows<conf::ResSpineConfig> spines(missing ? std::vector<conf::ResSpineConfig>{}
                                                  : std::vector<conf::ResSpineConfig>{spine});
    conf::AttributeConfig attributes;
    attributes.id = 81;
    attributes.profileId = 81;
    attributes.level = 0;
    attributes.hp = 123;
    ScopedRows<conf::AttributeConfig> attributeRows({attributes});
    conf::battle::RoleDef role;
    role.id = 99051001;
    role.resSpineId = spine.id;
    role.attributeProfileId = attributes.profileId;
    role.attributeRate.assign(kBaseStatCount, Fixed::fromInt(1));
    role.roleType = static_cast<int32_t>(EntityRoleType::kMonster);
    role.monsterCamps = static_cast<int32_t>(EntityCamp::Neutral);
    role.radius = 13;
    role.depth = 26;
    ScopedRows<conf::battle::RoleDef> roles({role});
    conf::battle::EffectDef effect;
    effect.id = 99051002;
    effect.resSpineId = spine.id;
    effect.radius = 17;
    effect.depth = 34;
    ScopedRows<conf::battle::EffectDef> effects({effect});
    conf::ObstacleConfig obstacle;
    obstacle.id = 99051003;
    obstacle.resSpineId = spine.id;
    obstacle.radius = 19;
    obstacle.hitCounts = 3;
    ScopedRows<conf::ObstacleConfig> obstacles({obstacle});

    World world;
    WorldSetup setup;
    setup.seed = 31;
    setup.aiEnabled = false;
    REQUIRE(world.init(setup));
    SpawnRequest request;
    request.kind = SpawnKind::Role;
    request.configId = role.id;
    request.level = 0;
    request.position = {"3"_fx, "5"_fx, "7"_fx};
    const Entity roleEntity = life::rules::materialize(world, request, SpawnStage::Room);
    REQUIRE(world.ecs().alive(roleEntity));
    request.kind = SpawnKind::Effect;
    request.configId = effect.id;
    const Entity effectEntity = life::rules::materialize(world, request, SpawnStage::Room);
    REQUIRE(world.ecs().alive(effectEntity));
    TransformComponent placement;
    placement.position = request.position;
    const Entity roomEntity = room::rules::spawnObstacle(world, obstacle.id, placement, 4);
    REQUIRE(world.ecs().alive(roomEntity));

    const std::string expectedPath = missing ? "" : "/mugen/motion/prototype.v2/body.motion";
    MotionStateComponent expected;
    expected.motionFile = expectedPath;
    CHECK(motionBytes(world.ecs().get<MotionStateComponent>(effectEntity)) == motionBytes(expected));
    expected.motionName = "stand";
    CHECK(motionBytes(world.ecs().get<MotionStateComponent>(roleEntity)) == motionBytes(expected));
    CHECK(motionBytes(world.ecs().get<MotionStateComponent>(roomEntity)) == motionBytes(expected));
    for (const Entity entity : {roleEntity, effectEntity, roomEntity})
    {
        const auto& transform = world.ecs().get<TransformComponent>(entity);
        CHECK(transform.scale == (missing ? Fixed::fromInt(1) : spine.scale));
        CHECK(transform.position.x == request.position.x);
        CHECK(transform.position.y == request.position.y);
        CHECK(transform.position.z == request.position.z);
    }
    CHECK(world.ecs().get<HitboxesComponent>(roleEntity).depth == "26"_fx);
    CHECK(world.ecs().get<HitboxesComponent>(effectEntity).depth == "34"_fx);
    const auto& roomBoxes = world.ecs().get<HitboxesComponent>(roomEntity);
    REQUIRE(roomBoxes.damage.size() == 1);
    CHECK(roomBoxes.damage.front().size.x == "38"_fx);
    CHECK(roomBoxes.damage.front().size.y == "38"_fx);
    CHECK(roomBoxes.damage.front().size.z == "38"_fx);
    const auto before = worldBytes(world);
    CHECK(avatar::motionFile(spine.id) == expectedPath);
    CHECK(worldBytes(world) == before);
}
