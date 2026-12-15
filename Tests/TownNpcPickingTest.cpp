#include "doctest/doctest.h"
#include "mugen/sim/town/TownCommands.h"

#include "mugen/render/battle/TownNpcPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/avatar/AvatarPaths.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/core/serialize/BinaryArchive.h"
#    include "mugen/render/battle/AvatarPresenter.h"
#    include "mugen/render/battle/WorldPresenter.h"
#    include "mugen/render/spine/MgSkeletonAnimation.h"
#    if MG_SPINE_USE_3_4
#        include "mugen/render/spine/InnerSpine34Animation.h"
#    endif

#    include <chrono>
#    include <cmath>
#    include <cstring>
#    include <limits>
#    include <thread>

namespace
{
using namespace mugen;

// 控制台入口使用真实图形设备和生产资源，不依赖 AppContext。
bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("TownNpcPicking", ax::Rect(0, 0, 1136, 640));
        if (!view)
            return false;
        director->setRenderView(view);
        view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    }
    auto& config = conf::Config::instance();
    auto* assets = AvatarAssetCache::getInstance();
    return (config.loaded() || config.load("/mugen/config/config.bin")) &&
           (assets->isLoaded() || assets->load("/mugen/config/avatar.bin"));
}

// 仅从公开显示树识别身体，不访问 Presenter 私有成员。
ax::Node* findNode(ax::Node& root, const std::string& name)
{
    for (auto* child : root.getChildren())
    {
        if (child->getName() == name)
            return child;
        if (auto* found = findNode(*child, name))
            return found;
    }
    return nullptr;
}

// 用生产配置的真实骨架装配独立槽位；坐标可由各用例明确选择。
conf::TownConfig placement(int32_t npcId = 4, int32_t slot = 23, int32_t x = 524, int32_t z = 236)
{
    conf::TownConfig town;
    town.id = 41;
    town.npcIds = {npcId};
    town.npcSlots = {slot};
    town.npcPosX = {x};
    town.npcPosZ = {z};
    return town;
}

// 显示人口先于共享 tier 和父节点销毁。
class PickingFixture
{
public:
    PickingFixture() { m_avatars.setEntityLayer(m_root); }
    ~PickingFixture()
    {
        m_npcs.clear();
        m_avatars.clear();
    }

    bool setup(const conf::TownConfig& town, const conf::Config& config = conf::Config::instance())
    {
        return m_npcs.setup(town, config, m_avatars);
    }
    MgSkeletonAnimation& body(int32_t slot)
    {
        auto* node = dynamic_cast<MgSkeletonAnimation*>(findNode(m_root, fmt::format("town_npc_{}", slot)));
        REQUIRE(node);
        return *node;
    }
    ax::Node& node(const std::string& name)
    {
        auto* node = findNode(m_root, name);
        REQUIRE(node);
        return *node;
    }
    ax::Node& root() { return m_root; }
    AvatarPresenter& avatars() { return m_avatars; }
    TownNpcPresenter& npcs() { return m_npcs; }

private:
    ax::Node m_root;             // 所有真实身体的地图父层。
    AvatarPresenter m_avatars;   // 正式共享 tier 层拥有者。
    TownNpcPresenter m_npcs;     // 只管理独立显示人口。
};

// MgSkeletonAnimation 的内层边界处于外层节点局部空间。
ax::Rect localBounds(const MgSkeletonAnimation& body)
{
    const ax::Rect bounds = body.getBoundingBox();
    REQUIRE(std::isfinite(bounds.origin.x));
    REQUIRE(std::isfinite(bounds.origin.y));
    REQUIRE_GT(bounds.size.width, 0.0f);
    REQUIRE_GT(bounds.size.height, 0.0f);
    return bounds;
}

// 使用真正的当前姿态和完整节点变换生成触点，不复制拾取算法。
ax::Vec2 centerInWorld(const MgSkeletonAnimation& body)
{
    const ax::Rect bounds = localBounds(body);
    return body.convertToWorldSpace({bounds.getMidX(), bounds.getMidY()});
}

// 逐项校验值拷贝，地面位置不能混入骨架的显示变换。
void checkTarget(const std::optional<TownNpcTarget>& target, int32_t npcId, int32_t slot, int32_t x, int32_t z)
{
    REQUIRE(target.has_value());
    CHECK_EQ(target->npcId, npcId);
    CHECK_EQ(target->handle.placementSlot, slot);
    CHECK_EQ(target->groundX, x);
    CHECK_EQ(target->groundZ, z);
    CHECK_FALSE(target->handle.occurrence.expired());
}

// 独立归档只改变测试需要的交互类型，不改生产配置或共享配置表。
bool withNpcType(conf::Config& config, int32_t npcId, int32_t npcType)
{
    conf::ConfigArchive archive;
#    define MG_COPY_PICKING_TABLE(kind, Type, Key) archive.kind = conf::Config::instance().table<conf::Type>();
    MG_CONFIG_TABLES(MG_COPY_PICKING_TABLE)
#    undef MG_COPY_PICKING_TABLE
    const auto found = std::find_if(archive.npc.begin(), archive.npc.end(),
                                     [npcId](const auto& row) { return row.id == npcId; });
    if (found == archive.npc.end())
        return false;
    found->npcType = npcType;
    ByteBuffer buffer;
    for (const auto byte : conf::kConfigMagic)
        buffer.writeByte(byte);
    buffer.writeUint32(conf::kConfigVersion);
    buffer.writeUint64(conf::configSchemaHash());
    BinaryWriter writer(buffer);
    if (!writer.write(archive))
        return false;
    writer.finish();
    return config.loadBytes(std::vector<uint8_t>(buffer.data(), buffer.data() + buffer.len()));
}

// 通过公开快照拿到真实出生动作与碰撞时间，测试不读取任何模拟组件。
sim::VisualEntityView visualHero(const sim::World& world, Entity hero)
{
    std::vector<sim::VisualEntityView> views;
    sim::view::collectVisualEntities(world, views);
    const auto found = std::find_if(views.begin(), views.end(),
                                     [hero](const auto& view) { return view.entity == hero; });
    REQUIRE(found != views.end());
    return *found;
}

// 从实际材质缓冲读取按下亮度，既不访问 Presenter 私有成员也不比较截图。
float shownIntensity(const MgSkeletonAnimation& body)
{
    REQUIRE_EQ(body.getChildrenCount(), 1U);
    auto* material = body.getChildren().at(0)->getProgramState();
    const auto uniform = material->getUniformLocation("u_intensity");
    if (!uniform)
        return 1.0f;
    size_t size = 0;
#    ifdef AX_USE_METAL
    const auto location = uniform.fragStage;
    const char* bytes = material->getFragmentUniformBuffer(size);
#    else
    const auto location = uniform.vertStage;
    const char* bytes = material->getVertexUniformBuffer(size);
#    endif
    REQUIRE_GE(location.location, 0);
    REQUIRE_GE(location.offset, 0);
#    if AX_GLES_PROFILE == 200 && !defined(AX_USE_METAL)
    const size_t offset = static_cast<size_t>(location.offset);
#    else
    const size_t offset = static_cast<size_t>(location.location) + static_cast<size_t>(location.offset);
#    endif
    REQUIRE_LE(offset + sizeof(float), size);
    float intensity = 0.0f;
    std::memcpy(&intensity, bytes + offset, sizeof(intensity));
    return intensity;
}

#    if MG_SPINE_USE_3_4
// 用正式资源的 Spine 插槽检查缩放和坐标轴；这些顶点不参与被测查询。
InnerSpine34Animation& nativeSpine(MgSkeletonAnimation& body)
{
    REQUIRE_EQ(body.getChildrenCount(), 1U);
    auto* inner = dynamic_cast<InnerSpine34Animation*>(body.getChildren().at(0));
    REQUIRE(inner);
    return *inner;
}

// 导出物保留原碰撞多边形的轴对齐矩形，不能声称保留原始顶点。
ax::Rect nativeColliderBounds(MgSkeletonAnimation& body)
{
    auto* slot = spSkeleton_findSlot(nativeSpine(body).getSkeleton(), "box2d");
    REQUIRE(slot);
    REQUIRE(slot->attachment);
    REQUIRE_EQ(slot->attachment->type, SP_ATTACHMENT_BOUNDING_BOX);
    auto* attachment = reinterpret_cast<spBoundingBoxAttachment*>(slot->attachment);
    REQUIRE_GE(attachment->super.worldVerticesLength, 8);
    std::vector<float> vertices(static_cast<size_t>(attachment->super.worldVerticesLength));
    spBoundingBoxAttachment_computeWorldVertices(attachment, slot, vertices.data());
    float minX = vertices[0], maxX = vertices[0], minY = vertices[1], maxY = vertices[1];
    for (size_t index = 2; index < vertices.size(); index += 2)
    {
        minX = std::min(minX, vertices[index]);
        maxX = std::max(maxX, vertices[index]);
        minY = std::min(minY, vertices[index + 1]);
        maxY = std::max(maxY, vertices[index + 1]);
    }
    return {minX, minY, maxX - minX, maxY - minY};
}

// 通过引擎变换投影四角，独立于 Presenter 的数值投影实现。
ax::Rect transformedFace(const ax::Rect& local, const ax::Node& node)
{
    const std::array<ax::Vec2, 4> corners{{
        {local.getMinX(), local.getMinY()}, {local.getMaxX(), local.getMinY()},
        {local.getMaxX(), local.getMaxY()}, {local.getMinX(), local.getMaxY()}}};
    ax::Vec2 minimum = node.convertToWorldSpace(corners.front());
    ax::Vec2 maximum = minimum;
    for (const auto& corner : corners)
    {
        const auto point = node.convertToWorldSpace(corner);
        minimum.x = std::min(minimum.x, point.x);
        minimum.y = std::min(minimum.y, point.y);
        maximum.x = std::max(maximum.x, point.x);
        maximum.y = std::max(maximum.y, point.y);
    }
    return {minimum.x, minimum.y, maximum.x - minimum.x, maximum.y - minimum.y};
}

// placeCombatBox 的 X/Z 面对应横向/高度；资源缩放只应用一次，镜像包含框宽。
ax::Rect checkedCompiledFace(MgSkeletonAnimation& body, const DamageBox& box, const SpineInfo& resource)
{
    REQUIRE_GT(box.size.x, 0);
    REQUIRE_GT(box.size.z, 0);
    ax::Node projection;
    projection.setPosition(body.getPosition());
    projection.setScale(resource.scale * body.getScaleX(), resource.scale * body.getScaleY());
    const auto compiled = transformedFace({static_cast<float>(box.pos.x), static_cast<float>(box.pos.z),
                                          static_cast<float>(box.size.x), static_cast<float>(box.size.z)}, projection);
    const auto nativeLocal = nativeColliderBounds(body);
    const auto native = transformedFace(nativeLocal, body);
    // 导出器对 X 起点取 floor，对高度起点和两个尺寸取 lround。
    // 分别核对量化约束，防止端点容差掩盖错误的缩放、镜像或坐标轴。
    const double scale = resource.scale;
    const double localMagnitude = std::max({1.0, std::abs(static_cast<double>(nativeLocal.getMinX())),
        std::abs(static_cast<double>(nativeLocal.getMaxX())), std::abs(static_cast<double>(nativeLocal.getMinY())),
        std::abs(static_cast<double>(nativeLocal.getMaxY()))});
    // 两条浮点路径各含缩放、平移及矩形端点的减/加，最多八次舍入预算随坐标幅度计算。
    const double roundingFactor = 8.0 * std::numeric_limits<float>::epsilon();
    const double localRoundoff = roundingFactor * localMagnitude;
    const double xOriginRemainder = nativeLocal.getMinX() - static_cast<double>(box.pos.x) * scale;
    CHECK_GE(xOriginRemainder, -localRoundoff);
    CHECK_LT(xOriginRemainder, scale + localRoundoff);
    CHECK_LE(std::abs(static_cast<double>(box.size.x) * scale - nativeLocal.size.width), 0.5 * scale + localRoundoff);
    CHECK_LE(std::abs(static_cast<double>(box.pos.z) * scale - nativeLocal.getMinY()), 0.5 * scale + localRoundoff);
    CHECK_LE(std::abs(static_cast<double>(box.size.z) * scale - nativeLocal.size.height), 0.5 * scale + localRoundoff);

    // X 近端误差小于 1，远端累加宽度量化后小于 1.5；高度近/远端分别至多 0.5/1。
    // 镜像会交换近远端；最后只加入由浮点精度和当前世界坐标推导的舍入预算。
    const double worldMagnitude = std::max({1.0, std::abs(static_cast<double>(compiled.getMinX())),
        std::abs(static_cast<double>(compiled.getMaxX())), std::abs(static_cast<double>(compiled.getMinY())),
        std::abs(static_cast<double>(compiled.getMaxY())), std::abs(static_cast<double>(native.getMinX())),
        std::abs(static_cast<double>(native.getMaxX())), std::abs(static_cast<double>(native.getMinY())),
        std::abs(static_cast<double>(native.getMaxY()))});
    const double worldRoundoff = roundingFactor * worldMagnitude;
    const double xUnit = scale * std::abs(body.getScaleX());
    const double yUnit = scale * std::abs(body.getScaleY());
    const bool mirrorX = body.getScaleX() < 0.0f;
    const bool mirrorY = body.getScaleY() < 0.0f;
    CHECK_LE(std::abs(compiled.getMinX() - native.getMinX()), (mirrorX ? 1.5 : 1.0) * xUnit + worldRoundoff);
    CHECK_LE(std::abs(compiled.getMaxX() - native.getMaxX()), (mirrorX ? 1.0 : 1.5) * xUnit + worldRoundoff);
    CHECK_LE(std::abs(compiled.getMinY() - native.getMinY()), (mirrorY ? 1.0 : 0.5) * yUnit + worldRoundoff);
    CHECK_LE(std::abs(compiled.getMaxY() - native.getMaxY()), (mirrorY ? 0.5 : 1.0) * yUnit + worldRoundoff);
    return compiled;
}

// 正式目录约定只用于查询打包时间轴，测试和运行时都不解析原始 .box。
std::string npcTimelinePath(const SpineInfo& resource, const std::string& animation)
{
    std::string path = resource.skeleton;
    const auto directory = path.find("/spine/");
    REQUIRE_NE(directory, std::string::npos);
    path.replace(directory, std::string_view("/spine/").size(), "/box/");
    const auto extension = path.find_last_of('.');
    REQUIRE_NE(extension, std::string::npos);
    path.resize(extension);
    return path + "/" + animation + ".box";
}

// 测试从引擎平面矩形生成固定点输入，只改值拷贝，不写世界坐标。
Fixed planeCoordinate(float value)
{
    return Fixed::fromRaw(static_cast<int64_t>(std::llround(static_cast<double>(value) * Fixed::kOne)));
}
#    endif

// 真正等待主线程交付资源；状态按值持有，断言退出后回调也不会引用失效 fixture。
bool waitUntil(const std::function<bool()>& ready)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!ready() && std::chrono::steady_clock::now() < deadline)
    {
        ax::Director::getInstance()->getScheduler()->update(1.0f / 60.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return ready();
}
}  // namespace

TEST_SUITE("TownNpcPicking")
{
    TEST_CASE("picking follows current skeleton and ancestor transforms while ground coordinates stay authored")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PickingFixture fixture;
        const auto town = placement(4, 23, -163, 148);
        REQUIRE(fixture.setup(town));
        auto& body = fixture.body(23);
        const ax::Vec2 originalPoint = centerInWorld(body);
        const auto original = fixture.npcs().pick(originalPoint);
        checkTarget(original, 4, 23, -163, 148);

        fixture.root().setPosition(5000.0f, 700.0f);
        fixture.root().setRotation(23.0f);
        fixture.root().setScale(0.8f, 1.3f);
        auto& tier = *body.getParent();
        tier.setPosition(81.0f, -24.0f);
        tier.setRotation(-17.0f);
        tier.setScale(1.2f, 0.7f);
        body.setContentSize({64.0f, 96.0f});
        body.setAnchorPoint({0.25f, 0.7f});
        body.setScale(-0.8f, 1.2f);
        body.setRotation(31.0f);
        body.setPosition(body.getPosition() + ax::Vec2(50.0f, 40.0f));
        const auto transformed = fixture.npcs().pick(centerInWorld(body));
        checkTarget(transformed, 4, 23, -163, 148);
        REQUIRE(original.has_value());
        REQUIRE(transformed.has_value());
        CHECK(transformed->handle == original->handle);
        CHECK_FALSE(fixture.npcs().pick(originalPoint).has_value());
        const auto bounds = localBounds(body);
        const ax::Vec2 outside = body.convertToWorldSpace({bounds.getMaxX() + 5.0f, bounds.getMidY()});
        CHECK_FALSE(fixture.npcs().pick(outside).has_value());
        checkTarget(fixture.npcs().query(original->handle), 4, 23, -163, 148);

        // 旋转后的世界 AABB 角落不属于身体局部矩形，不能直接拿世界包围矩形放大点击区。
        fixture.root().setRotation(0.0f);
        fixture.root().setScale(1.0f);
        tier.setRotation(0.0f);
        tier.setScale(1.0f);
        body.setScale(1.0f);
        body.setRotation(45.0f);
        const auto cornerA = body.convertToWorldSpace({bounds.getMinX(), bounds.getMinY()});
        const auto cornerB = body.convertToWorldSpace({bounds.getMinX(), bounds.getMaxY()});
        const auto cornerC = body.convertToWorldSpace({bounds.getMaxX(), bounds.getMinY()});
        const auto cornerD = body.convertToWorldSpace({bounds.getMaxX(), bounds.getMaxY()});
        const ax::Vec2 aabbCorner{std::min({cornerA.x, cornerB.x, cornerC.x, cornerD.x}) + 0.01f,
                                 std::min({cornerA.y, cornerB.y, cornerC.y, cornerD.y}) + 0.01f};
        CHECK_FALSE(fixture.npcs().pick(aabbCorner).has_value());
    }

    TEST_CASE("duplicate config ids preserve slots and overlap uses actual tier then depth then stable slot")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PickingFixture fixture;
        auto town = placement();
        town.npcIds = {4, 4};
        town.npcSlots = {23, 11};
        town.npcPosX = {100, 1900};
        town.npcPosZ = {200, 210};
        REQUIRE(fixture.setup(town));
        auto& first = fixture.body(23);
        auto& second = fixture.body(11);
        const auto firstTarget = fixture.npcs().pick(centerInWorld(first));
        const auto secondTarget = fixture.npcs().pick(centerInWorld(second));
        checkTarget(firstTarget, 4, 23, 100, 200);
        checkTarget(secondTarget, 4, 11, 1900, 210);
        REQUIRE(firstTarget.has_value());
        REQUIRE(secondTarget.has_value());
        CHECK_FALSE(firstTarget->handle == secondTarget->handle);
        checkTarget(fixture.npcs().query(firstTarget->handle), 4, 23, 100, 200);
        checkTarget(fixture.npcs().query(secondTarget->handle), 4, 11, 1900, 210);

        second.setPosition(first.getPosition());
        const ax::Vec2 overlap = centerInWorld(first);
        checkTarget(fixture.npcs().pick(overlap), 4, 23, 100, 200);
        second.setLocalZOrder(first.getLocalZOrder());
        checkTarget(fixture.npcs().pick(overlap), 4, 11, 1900, 210);
        first.setLocalZOrder(second.getLocalZOrder() + 1);
        checkTarget(fixture.npcs().pick(overlap), 4, 23, 100, 200);

        // 当前更高层覆盖深度更靠前的低层；不按配置 id 或创建顺序判定。
        const int tier = first.getParent()->getLocalZOrder();
        second.retain();
        second.removeFromParent();
        fixture.avatars().sharedTierLayer(tier + 1).addChild(&second, first.getLocalZOrder() - 1000);
        second.release();
        checkTarget(fixture.npcs().pick(overlap), 4, 11, 1900, 210);
        second.getParent()->setVisible(false);
        checkTarget(fixture.npcs().pick(overlap), 4, 23, 100, 200);
    }

    TEST_CASE("only the main body is clickable and empty hidden or collapsed geometry has no fallback region")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PickingFixture fixture;
        REQUIRE(fixture.setup(placement(15)));
        auto& body = fixture.body(23);
        auto* extra = dynamic_cast<MgSkeletonAnimation*>(&fixture.node("town_npc_extra_23"));
        auto* shadow = dynamic_cast<MgSkeletonAnimation*>(&fixture.node("town_npc_shadow_23"));
        REQUIRE(extra);
        REQUIRE(shadow);
        extra->setPosition(10000.0f, 10000.0f);
        shadow->setPosition(-10000.0f, -10000.0f);
        auto& title = fixture.node("town_npc_title_23");
        title.setPosition(20000.0f, 20000.0f);
        CHECK_FALSE(fixture.npcs().pick(centerInWorld(*extra)).has_value());
        CHECK_FALSE(fixture.npcs().pick(centerInWorld(*shadow)).has_value());
        auto* name = title.getChildByName("name");
        REQUIRE(name);
        CHECK_FALSE(fixture.npcs().pick(name->convertToWorldSpace({0.0f, 0.0f})).has_value());

        const auto& npc = conf::Config::instance().get<conf::NpcConfig>(15);
        for (int32_t loop = 0; loop < npc.actionTimes; ++loop)
            fixture.npcs().present(body.findAnimation("stand").duration());
        auto* speech = title.getChildByName("speech");
        REQUIRE(speech);
        REQUIRE(speech->isVisible());
        CHECK_FALSE(fixture.npcs().pick(speech->convertToWorldSpace({0.0f, 0.0f})).has_value());

        const ax::Vec2 point = centerInWorld(body);
        const auto target = fixture.npcs().pick(point);
        REQUIRE(target.has_value());
        body.setVisible(false);
        CHECK_FALSE(fixture.npcs().pick(point).has_value());
        CHECK(fixture.npcs().query(target->handle).has_value());
        body.setVisible(true);
        fixture.root().setVisible(false);
        CHECK_FALSE(fixture.npcs().pick(point).has_value());
        fixture.root().setVisible(true);
        body.setScaleX(0.0f);
        CHECK_FALSE(fixture.npcs().pick(point).has_value());
        body.setScaleX(1.0f);
        REQUIRE_EQ(body.getChildrenCount(), 1U);
        auto* inner = body.getChildren().at(0);
        inner->setScale(0.0f);
        CHECK_EQ(body.getBoundingBox().size.width, 0.0f);
        CHECK_EQ(body.getBoundingBox().size.height, 0.0f);
        CHECK_FALSE(fixture.npcs().pick(point).has_value());
        inner->setScale(1.0f);
        CHECK(fixture.npcs().pick(point).has_value());
    }

    TEST_CASE("off target and nonfinite points are rejected without consulting UI state")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PickingFixture fixture;
        REQUIRE(fixture.setup(placement()));
        auto& body = fixture.body(23);
        const ax::Vec2 point = centerInWorld(body);
        const auto target = fixture.npcs().pick(point);
        REQUIRE(target.has_value());
        CHECK_FALSE(fixture.npcs().pick(point + ax::Vec2(100000.0f, 100000.0f)).has_value());
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float infinity = std::numeric_limits<float>::infinity();
        for (const auto invalid : {ax::Vec2(nan, point.y), ax::Vec2(point.x, nan), ax::Vec2(infinity, point.y),
                                   ax::Vec2(point.x, -infinity)})
            CHECK_FALSE(fixture.npcs().pick(invalid).has_value());

        // 输入所有者负责 UI 命中拦截；几何查询只取传入的世界点。
        auto* ui = ax::Node::create();
        ui->setName("test_ui_overlay");
        ui->setPosition(point);
        ui->setContentSize({1000.0f, 1000.0f});
        fixture.root().addChild(ui, 100000);
        auto picked = fixture.npcs().pick(point);
        REQUIRE(picked.has_value());
        CHECK(picked->handle == target->handle);
        ui->setVisible(false);
        picked = fixture.npcs().pick(point);
        REQUIRE(picked.has_value());
        CHECK(picked->handle == target->handle);
        CHECK_FALSE(fixture.npcs().query(TownNpcHandle{}).has_value());
        auto absentSlot = target->handle;
        absentSlot.placementSlot = 999;
        CHECK_FALSE(fixture.npcs().query(absentSlot).has_value());
        absentSlot.placementSlot = -1;
        CHECK_FALSE(fixture.npcs().query(absentSlot).has_value());
    }

    TEST_CASE("clear repeated setup failed setup and another presenter reject stale occurrences")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PickingFixture fixture;
        const auto town = placement();
        REQUIRE(fixture.setup(town));
        const auto initial = fixture.npcs().pick(centerInWorld(fixture.body(23)));
        REQUIRE(initial.has_value());
        PickingFixture another;
        REQUIRE(another.setup(town));
        CHECK_FALSE(another.npcs().query(initial->handle).has_value());
        fixture.npcs().clear();
        CHECK(initial->handle.occurrence.expired());
        CHECK_FALSE(fixture.npcs().query(initial->handle).has_value());
        CHECK_FALSE(fixture.npcs().pick({524.0f, 236.0f}).has_value());
        REQUIRE(fixture.setup(town));
        const auto next = fixture.npcs().pick(centerInWorld(fixture.body(23)));
        REQUIRE(next.has_value());
        CHECK_FALSE(next->handle == initial->handle);
        CHECK_FALSE(fixture.npcs().query(initial->handle).has_value());
        REQUIRE(fixture.setup(town));
        CHECK_FALSE(fixture.npcs().query(next->handle).has_value());
        const auto repeated = fixture.npcs().pick(centerInWorld(fixture.body(23)));
        REQUIRE(repeated.has_value());
        auto invalid = town;
        invalid.npcPosZ.clear();
        CHECK_FALSE(fixture.setup(invalid));
        CHECK_FALSE(fixture.npcs().query(repeated->handle).has_value());
        CHECK(repeated->handle.occurrence.expired());
    }

    TEST_CASE("enumeration preserves every slot while System2 ignores clicks and bounded press feedback")
    {
        REQUIRE(ensureResources());
        conf::Config config;
        REQUIRE(withNpcType(config, 4, 2));
        ax::AutoreleasePool pool;
        PickingFixture fixture;
        auto town = placement();
        town.npcIds = {7, 4, 7};
        town.npcSlots = {23, 11, 37};
        town.npcPosX = {100, 1900, 3700};
        town.npcPosZ = {200, 210, 220};
        REQUIRE(fixture.setup(town, config));
        const auto targets = fixture.npcs().targets();
        REQUIRE_EQ(targets.size(), 3U);
        CHECK_EQ(targets[0].handle.placementSlot, 11);
        CHECK_EQ(targets[0].npcId, 4);
        CHECK_EQ(targets[0].npcType, 2);
        CHECK_EQ(targets[0].radius, config.get<conf::NpcConfig>(4).radius);
        CHECK_EQ(targets[1].handle.placementSlot, 23);
        CHECK_EQ(targets[2].handle.placementSlot, 37);
        CHECK_EQ(targets[1].npcId, targets[2].npcId);
        CHECK_FALSE(targets[1].handle == targets[2].handle);
        for (const auto& target : targets)
            CHECK(fixture.npcs().query(target.handle).has_value());
        CHECK_FALSE(fixture.npcs().pick(centerInWorld(fixture.body(11))).has_value());
        CHECK_FALSE(fixture.npcs().setPressed(targets[0].handle));
        CHECK_EQ(shownIntensity(fixture.body(11)), doctest::Approx(1.0f));
        REQUIRE(fixture.npcs().setPressed(targets[1].handle));
        CHECK_EQ(shownIntensity(fixture.body(23)), doctest::Approx(1.2f));
        CHECK_EQ(shownIntensity(fixture.body(37)), doctest::Approx(1.0f));
        REQUIRE(fixture.npcs().setPressed(targets[2].handle));
        CHECK_EQ(shownIntensity(fixture.body(23)), doctest::Approx(1.0f));
        CHECK_EQ(shownIntensity(fixture.body(37)), doctest::Approx(1.2f));
        auto invalid = targets[2].handle;
        invalid.placementSlot = 999;
        CHECK_FALSE(fixture.npcs().setPressed(invalid));
        CHECK_EQ(shownIntensity(fixture.body(37)), doctest::Approx(1.0f));
        CHECK(fixture.npcs().setPressed(std::nullopt));
        REQUIRE(fixture.setup(town, config));
        CHECK_FALSE(fixture.npcs().setPressed(targets[1].handle));
        for (const auto& target : targets)
            CHECK_FALSE(fixture.npcs().query(target.handle).has_value());
    }

    TEST_CASE("compiled damage polygons and strict authored depth radii independently determine contact")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PickingFixture fixture;
        REQUIRE(fixture.setup(placement(15)));
        const auto targets = fixture.npcs().targets();
        REQUIRE_EQ(targets.size(), 1U);
        const auto& target = targets.front();
        sim::World world;
        sim::WorldSetup setup;
        setup.mode = sim::WorldMode::Town;
        setup.roomId = 41;
        REQUIRE(world.init(setup));
        const auto heroEntity = sim::town::spawnTownPuppet(world, 101,
            {Fixed::fromInt(target.groundX), {}, Fixed::fromInt(target.groundZ)}, 1);
        REQUIRE_NE(heroEntity.value, 0U);
        auto hero = visualHero(world, heroEntity);
        const auto hash = world.hash();
        const auto initial = fixture.npcs().queryContact(target.handle, hero);
        REQUIRE(initial.has_value());
        CHECK(initial->depthOverlap);
        CHECK(initial->polygonOverlap);
        CHECK(initial->touching);

        // 保持平面碰撞位置相同，只跨越严格纵深阈值，不能用圆或三维战斗框替代。
        const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(hero.configId);
        const Fixed radius = Fixed::fromInt(static_cast<int64_t>(role.radius) + target.radius);
        REQUIRE_GT(radius.raw, 0);
        for (const int sign : {-1, 1})
        {
            hero.position.z = Fixed::fromInt(target.groundZ) + radius * Fixed::fromInt(sign);
            hero.position.y = -radius * Fixed::fromInt(sign);
            auto contact = fixture.npcs().queryContact(target.handle, hero);
            REQUIRE(contact.has_value());
            CHECK(contact->polygonOverlap);
            CHECK_FALSE(contact->depthOverlap);
            CHECK_FALSE(contact->touching);
            hero.position.z = Fixed::fromInt(target.groundZ) + Fixed::fromRaw(radius.raw - 1) * Fixed::fromInt(sign);
            hero.position.y = -Fixed::fromRaw(radius.raw - 1) * Fixed::fromInt(sign);
            contact = fixture.npcs().queryContact(target.handle, hero);
            REQUIRE(contact.has_value());
            CHECK(contact->polygonOverlap);
            CHECK(contact->depthOverlap);
            CHECK(contact->touching);
        }

        // 高度与纵深分开：高于半径和的角色仍可与高大的实际碰撞多边形相交。
        hero = visualHero(world, heroEntity);
        hero.position.y = radius + Fixed::fromInt(1);
        auto contact = fixture.npcs().queryContact(target.handle, hero);
        REQUIRE(contact.has_value());
        CHECK(contact->depthOverlap);
        CHECK(contact->polygonOverlap);
        CHECK(contact->touching);
        hero = visualHero(world, heroEntity);
        hero.position.x += Fixed::fromInt(10000);
        contact = fixture.npcs().queryContact(target.handle, hero);
        REQUIRE(contact.has_value());
        CHECK(contact->depthOverlap);
        CHECK_FALSE(contact->polygonOverlap);
        CHECK_FALSE(contact->touching);
        hero = visualHero(world, heroEntity);
        hero.position.y += Fixed::fromInt(10000);
        contact = fixture.npcs().queryContact(target.handle, hero);
        REQUIRE(contact.has_value());
        CHECK(contact->depthOverlap);
        CHECK_FALSE(contact->polygonOverlap);
        CHECK_FALSE(contact->touching);

        // 点击体的移动、可见性与缩放不会改变编译碰撞事实。
        hero = visualHero(world, heroEntity);
        auto& body = fixture.body(23);
        body.setPosition(20000.0f, 20000.0f);
        body.setVisible(false);
        body.setScale(0.0f);
        contact = fixture.npcs().queryContact(target.handle, hero);
        REQUIRE(contact.has_value());
        CHECK(contact->touching);
        hero.towardX = -1;
        contact = fixture.npcs().queryContact(target.handle, hero);
        REQUIRE(contact.has_value());
        CHECK(contact->touching);
        CHECK_EQ(world.hash(), hash);
    }

    TEST_CASE("contact query reports unavailable pose data and rejects invalid or stale inputs")
    {
        REQUIRE(ensureResources());
        conf::Config config;
        REQUIRE(withNpcType(config, 15, 2));
        ax::AutoreleasePool pool;
        PickingFixture fixture;
        REQUIRE(fixture.setup(placement(15), config));
        const auto targets = fixture.npcs().targets();
        REQUIRE_EQ(targets.size(), 1U);
        const auto handle = targets.front().handle;
        sim::World world;
        sim::WorldSetup setup;
        setup.mode = sim::WorldMode::Town;
        setup.roomId = 41;
        REQUIRE(world.init(setup));
        const auto entity = sim::town::spawnTownPuppet(world, 101,
            {Fixed::fromInt(524), {}, Fixed::fromInt(236)}, 1);
        const auto hero = visualHero(world, entity);
        REQUIRE(fixture.npcs().queryContact(handle, hero).has_value());
        CHECK_FALSE(fixture.npcs().pick(centerInWorld(fixture.body(23))).has_value());
        auto invalid = hero;
        invalid.kind = sim::VisualEntityKind::Portal;
        CHECK_FALSE(fixture.npcs().queryContact(handle, invalid).has_value());
        invalid = hero;
        invalid.entity = {};
        CHECK_FALSE(fixture.npcs().queryContact(handle, invalid).has_value());
        invalid = hero;
        invalid.towardX = 0;
        CHECK_FALSE(fixture.npcs().queryContact(handle, invalid).has_value());
        invalid = hero;
        invalid.timeMs = Fixed::fromInt(-1);
        CHECK_FALSE(fixture.npcs().queryContact(handle, invalid).has_value());
        invalid = hero;
        invalid.motionFile = "/__missing_npc_contact.motion";
        CHECK_FALSE(fixture.npcs().queryContact(handle, invalid).has_value());
        invalid = hero;
        invalid.motionName = "__missing_npc_contact_motion";
        CHECK_FALSE(fixture.npcs().queryContact(handle, invalid).has_value());
        invalid = hero;
        invalid.configId = -1;
        CHECK_FALSE(fixture.npcs().queryContact(handle, invalid).has_value());
        fixture.npcs().clear();
        CHECK(fixture.npcs().targets().empty());
        CHECK_FALSE(fixture.npcs().queryContact(handle, hero).has_value());
        REQUIRE(fixture.setup(placement(15), config));
        CHECK_FALSE(fixture.npcs().queryContact(handle, hero).has_value());
    }

#    if MG_SPINE_USE_3_4
    TEST_CASE("all authored town placements keep compiled contact available across real 30 Hz stand walk and NPC phases")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        const auto& config = conf::Config::instance();
        const auto& assets = *AvatarAssetCache::getInstance();
        const float renderFrame = sim::view::logicDtMs().toFloatForRender() / 1000.0f;
        CHECK_EQ(renderFrame, doctest::Approx(1.0f / 30.0f).epsilon(0.000001));
        sim::World world;
        sim::WorldSetup setup;
        setup.mode = sim::WorldMode::Town;
        setup.roomId = 41;
        sim::PlayerSetup player;
        player.slot         = 0;
        player.roleId       = 101;
        player.level        = 1;
        player.clickRunMode = sim::ClickRunMode::Run;
        setup.players.push_back(player);
        REQUIRE(world.init(setup));
        const auto heroEntity = sim::town::spawnTownRole(world, 101, 1,
            {Fixed::fromInt(700), {}, Fixed::fromInt(210)}, 1, 0);
        REQUIRE_NE(heroEntity.value, 0U);

        // 同一真实角色依次站立、右走、左走、朝左站立，每个状态只采三个正式逻辑帧。
        std::vector<sim::VisualEntityView> heroSamples;
        const std::array directions{sim::InputDirection::Neutral, sim::InputDirection::Right,
                                    sim::InputDirection::Left, sim::InputDirection::Neutral};
        for (const auto direction : directions)
            for (int frame = 0; frame < 3; ++frame)
            {
                sim::FrameInput input;
                input.frame = sim::view::worldFrame(world) + 1;
                sim::PlayerInput player;
                player.slot = 0;
                player.direction = direction;
                input.players.push_back(player);
                world.tick(input);
                auto hero = visualHero(world, heroEntity);
                const bool idle = direction == sim::InputDirection::Neutral;
                CHECK_EQ(hero.motionName, idle ? "stand" : "walk");
                CHECK(hero.roleActivity == (idle ? sim::VisualRoleActivity::Idle : sim::VisualRoleActivity::Moving));
                CHECK_EQ(sim::view::worldDtMs(world), sim::view::logicDtMs());
                heroSamples.push_back(std::move(hero));
            }
        REQUIRE_EQ(heroSamples.size(), 12U);
        CHECK_EQ(heroSamples.front().towardX, 1);
        CHECK_EQ(heroSamples.back().towardX, -1);
        CHECK_GT(heroSamples[2].timeMs, Fixed{});
        CHECK_GT(heroSamples[5].timeMs, Fixed{});
        const auto worldHash = world.hash();
        const auto& role = config.get<conf::battle::RoleDef>(heroSamples.front().configId);
        const auto heroResource = AvatarPaths::resolveSpine(role.resSpineId);
        REQUIRE(heroResource.valid);
        auto* heroBody = MgSkeletonAnimation::createFromCache(role.resSpineId);
        REQUIRE(heroBody);
        heroBody->setAutoUpdate(false);
        PickingFixture fixture;
        size_t placements = 0, rows = 0, zeroDurationPhases = 0, emptyBodies = 0;

        for (const int32_t townId : {41, 42})
        {
            const auto& town = config.get<conf::TownConfig>(townId);
            for (size_t index = 0; index < town.npcIds.size(); ++index)
            {
                ++placements;
                const auto& npc = config.get<conf::NpcConfig>(town.npcIds[index]);
                const auto resource = AvatarPaths::resolveSpine(npc.resSpineId);
                REQUIRE(resource.valid);
                auto one = placement(npc.id, town.npcSlots[index], town.npcPosX[index], town.npcPosZ[index]);
                one.id = town.id;
                for (const bool special : {false, true})
                {
                    INFO("town=", townId, " slot=", town.npcSlots[index], " npc=", npc.id, " special=", special);
                    REQUIRE(fixture.setup(one));
                    auto& body = fixture.body(town.npcSlots[index]);
                    const float standDuration = body.findAnimation("stand").duration();
                    REQUIRE_GT(npc.actionTimes, 0);
                    REQUIRE_LE(npc.actionTimes, 16);
                    if (special)
                        for (int completion = 0; completion < npc.actionTimes; ++completion)
                            fixture.npcs().present(standDuration > 0.0f ? standDuration : renderFrame);
                    const std::string animation = special ? npc.actionName : "stand";
                    REQUIRE_EQ(std::string(body.getCurrent().animationName()), animation);
                    const float duration = body.findAnimation(animation).duration();
                    if (duration == 0.0f)
                        ++zeroDurationPhases;
                    const auto* timeline = assets.getCombatTimeline(npcTimelinePath(resource, animation));
                    REQUIRE_MESSAGE(timeline, "The packed avatar archive must contain the authored NPC collider timeline");
                    REQUIRE_GT(timeline->duration, 0);
                    const auto target = fixture.npcs().targets().front();
                    const auto visualBounds = body.getBoundingBox();
                    if (!special && (visualBounds.size.width <= 0.0f || visualBounds.size.height <= 0.0f))
                    {
                        ++emptyBodies;
                        CHECK_FALSE(fixture.npcs().pick(body.convertToWorldSpace({0.0f, 0.0f})).has_value());
                    }

                    for (auto hero : heroSamples)
                    {
                        ++rows;
                        INFO("hero motion=", hero.motionName, " timeMs=", hero.timeMs.toInt(), " towardX=", hero.towardX);
                        REQUIRE_EQ(std::string(body.getCurrent().animationName()), animation);
                        auto* npcTrack = nativeSpine(body).getCurrent(0);
                        REQUIRE(npcTrack);
                        const float npcTime = npcTrack->time;
                        const float sampleSeconds = duration > 0.0f
                            ? (special ? std::min(npcTime, duration) : std::fmod(npcTime, duration)) : 0.0f;
                        std::vector<const DamageBox*> attack, npcDamage, heroDamage;
                        timeline->boxesAt(static_cast<int>(sampleSeconds * 1000.0f), attack, npcDamage);
                        REQUIRE_EQ(npcDamage.size(), 1U);
                        const auto npcFace = checkedCompiledFace(body, *npcDamage.front(), resource);

                        const auto* map = assets.getMotionMap(hero.motionFile);
                        REQUIRE(map);
                        const auto* motion = map->findMotion(hero.motionName);
                        REQUIRE(motion);
                        int localMs = 0;
                        const auto* clip = motion->clipAt(static_cast<int>(hero.timeMs.toInt()), &localMs);
                        REQUIRE(clip);
                        REQUIRE(clip->type == MotionEntryType::kSpine);
                        attack.clear();
                        motion->boxesAt(static_cast<int>(hero.timeMs.toInt()), attack, heroDamage);
                        REQUIRE_EQ(heroDamage.size(), 1U);
                        heroBody->resetToSetupPose();
                        REQUIRE(static_cast<bool>(heroBody->setAnimation(0, clip->source, hero.loop)));
                        heroBody->keepCurrentTrackAlive();
                        heroBody->seekCurrentTrack(0, static_cast<float>(localMs) / 1000.0f);
                        heroBody->update(0.0f);
                        hero.position = {Fixed::fromInt(target.groundX), {}, Fixed::fromInt(target.groundZ)};
                        heroBody->setPosition(hero.position.x.toFloatForRender(),
                                             hero.position.y.toFloatForRender() + hero.position.z.toFloatForRender());
                        heroBody->setScale(static_cast<float>(hero.towardX), 1.0f);
                        const auto heroFace = checkedCompiledFace(*heroBody, *heroDamage.front(), heroResource);

                        // 引擎投影的编译框给出中心对齐和分离样本，半径不决定平面相交。
                        const Fixed centerX = hero.position.x + planeCoordinate(npcFace.getMidX() - heroFace.getMidX());
                        const Fixed centerY = planeCoordinate(npcFace.getMidY() - heroFace.getMidY());
                        const Fixed depth = Fixed::fromInt(target.groundZ);
                        const Fixed radius = Fixed::fromInt(static_cast<int64_t>(role.radius) + target.radius);
                        const Fixed width = planeCoordinate((npcFace.size.width + heroFace.size.width) * 0.5f);
                        const Fixed height = planeCoordinate((npcFace.size.height + heroFace.size.height) * 0.5f);
                        const Fixed margin = Fixed::fromInt(1);
                        struct Probe
                        {
                            FixedVec3 position;    // 只调整传入快照的测试位置。
                            bool polygons;        // 编译框在平面上是否相交。
                            bool depth;           // 严格作者纵深门槛是否满足。
                        };
                        const std::array<Probe, 6> probes{{
                            {{centerX, centerY, depth}, true, true},
                            {{centerX - width - margin, centerY, depth}, false, true},
                            {{centerX + width + margin, centerY, depth}, false, true},
                            {{centerX, centerY + height + margin, depth}, false, true},
                            {{centerX, centerY - radius, depth + radius}, true, false},
                            {{centerX, centerY - radius + Fixed::fromRaw(1), depth + radius - Fixed::fromRaw(1)}, true, true}}};
                        for (const auto& probe : probes)
                        {
                            hero.position = probe.position;
                            const auto contact = fixture.npcs().queryContact(target.handle, hero);
                            REQUIRE_MESSAGE(contact.has_value(), "Valid empty click geometry must not make compiled contact unavailable");
                            CHECK_EQ(contact->polygonOverlap, probe.polygons);
                            CHECK_EQ(contact->depthOverlap, probe.depth);
                            CHECK_EQ(contact->touching, probe.polygons && probe.depth);
                            CHECK(contact->target.handle == target.handle);
                        }
                        CHECK_EQ(nativeSpine(body).getCurrent(0)->time, npcTime);
                        CHECK_EQ(world.hash(), worldHash);
                        // 静态作者动画在零时间求姿态中保持当前阶段，不给它补造时长。
                        fixture.npcs().present(duration > 0.0f ? renderFrame : 0.0f);
                    }
                    if (special && duration == 0.0f)
                    {
                        fixture.npcs().present(renderFrame);
                        CHECK_EQ(std::string(body.getCurrent().animationName()), "stand");
                        CHECK(fixture.npcs().queryContact(target.handle, heroSamples.front()).has_value());
                    }
                }
            }
        }
        CHECK_EQ(placements, 8U);
        CHECK_EQ(rows, placements * 2U * heroSamples.size());
        CHECK_EQ(emptyBodies, 1U);
        CHECK_EQ(zeroDurationPhases, 2U);
        CHECK_EQ(world.hash(), worldHash);
    }
#    endif

    TEST_CASE("world wrappers invert the actual map entity layer and invalidate selections on map replacement")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ax::Node root;
        WorldPresenter presenter(root);
        CHECK_FALSE(presenter.worldToMapPoint({0.0f, 0.0f}).has_value());
        CHECK_FALSE(presenter.pickTownNpc({0.0f, 0.0f}).has_value());
        const auto& town = conf::Config::instance().get<conf::TownConfig>(41);
        presenter.loadMap(town.mapKey);
        REQUIRE(presenter.setupTownNpcs(town.id));
        auto* body = dynamic_cast<MgSkeletonAnimation*>(findNode(root, fmt::format("town_npc_{}", town.npcSlots.front())));
        REQUIRE(body);
        auto& entityLayer = *body->getParent()->getParent();
        auto* world = root.getChildByName("world");
        REQUIRE(world);
        root.setPosition(31.0f, -19.0f);
        root.setScale(0.9f);
        world->setPosition(140.0f, -55.0f);
        world->setScale(1.5f);
        entityLayer.setPosition(38.0f, 72.0f);
        entityLayer.setRotation(-11.0f);
        entityLayer.setScale(0.7f, 1.2f);
        const ax::Vec2 mapPoint{-163.0f, 148.0f};
        const auto converted = presenter.worldToMapPoint(entityLayer.convertToWorldSpace(mapPoint));
        REQUIRE(converted.has_value());
        CHECK_EQ(converted->x, doctest::Approx(mapPoint.x));
        CHECK_EQ(converted->y, doctest::Approx(mapPoint.y));
        const auto target = presenter.pickTownNpc(centerInWorld(*body));
        checkTarget(target, town.npcIds.front(), town.npcSlots.front(), town.npcPosX.front(), town.npcPosZ.front());
        REQUIRE(target.has_value());
        CHECK(presenter.queryTownNpc(target->handle).has_value());
        CHECK_EQ(presenter.townNpcTargets().size(), town.npcIds.size());
        REQUIRE(presenter.setTownNpcPressed(target->handle));
        CHECK_EQ(shownIntensity(*body), doctest::Approx(1.2f));
        REQUIRE(presenter.setTownNpcPressed(std::nullopt));
        CHECK_EQ(shownIntensity(*body), doctest::Approx(1.0f));
        CHECK_FALSE(presenter.worldToMapPoint({std::numeric_limits<float>::infinity(), 0.0f}).has_value());
        CHECK_FALSE(presenter.worldToMapPoint({0.0f, std::numeric_limits<float>::quiet_NaN()}).has_value());
        entityLayer.setScaleX(0.0f);
        CHECK_FALSE(presenter.worldToMapPoint({0.0f, 0.0f}).has_value());
        CHECK_FALSE(presenter.pickTownNpc({0.0f, 0.0f}).has_value());
        entityLayer.setScaleX(0.7f);

        // 同键加载保留原人口；显式重新装配才使旧批次的句柄失效。
        presenter.loadMap(town.mapKey);
        REQUIRE(presenter.queryTownNpc(target->handle).has_value());
        const auto retained = presenter.pickTownNpc(centerInWorld(*body));
        REQUIRE(retained.has_value());
        CHECK(retained->handle == target->handle);
        REQUIRE(presenter.setupTownNpcs(town.id));
        CHECK(target->handle.occurrence.expired());
        CHECK_FALSE(presenter.queryTownNpc(target->handle).has_value());
        body = dynamic_cast<MgSkeletonAnimation*>(findNode(root, fmt::format("town_npc_{}", town.npcSlots.front())));
        REQUIRE(body);
        const auto replacement = presenter.pickTownNpc(centerInWorld(*body));
        REQUIRE(replacement.has_value());
        CHECK_FALSE(replacement->handle == target->handle);
        presenter.loadMap(conf::Config::instance().get<conf::TownConfig>(42).mapKey);
        CHECK_FALSE(presenter.queryTownNpc(replacement->handle).has_value());
        CHECK_FALSE(presenter.queryTownNpc(target->handle).has_value());
    }

    TEST_CASE("late real resource readiness cannot revive a cleared selection or create pick geometry")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        PickingFixture fixture;
        REQUIRE(fixture.setup(placement()));
        const auto target = fixture.npcs().pick(centerInWorld(fixture.body(23)));
        REQUIRE(target.has_value());
        const auto spine = AvatarPaths::resolveSpine(conf::Config::instance().get<conf::NpcConfig>(4).resSpineId);
        REQUIRE(spine.valid);
        // Exclusive 路径始终真实异步，不依赖前序用例是否预热共享缓存。
        struct Completion
        {
            bool delivered = false;  // 主线程是否收到正式加载回调。
            bool valid = false;      // 实际骨架和纹理是否成功就绪。
        };
        auto completion = std::make_shared<Completion>();
        MgSkeletonAnimation::createExclusiveAsync(spine.skeleton, {spine.atlas}, spine.scale,
            [completion](MgSkeletonAnimation* loaded) {
                completion->delivered = true;
                completion->valid = loaded && loaded->isValid();
            });
        CHECK_FALSE(completion->delivered);
        fixture.npcs().clear();
        CHECK_FALSE(fixture.npcs().query(target->handle).has_value());
        CHECK_FALSE(fixture.npcs().pick({0.0f, 0.0f}).has_value());
        REQUIRE(waitUntil([completion] { return completion->delivered; }));
        REQUIRE(completion->valid);
        CHECK_FALSE(fixture.npcs().query(target->handle).has_value());
        CHECK_FALSE(fixture.npcs().pick({0.0f, 0.0f}).has_value());
        REQUIRE(fixture.setup(placement()));
        const auto ready = fixture.npcs().pick(centerInWorld(fixture.body(23)));
        REQUIRE(ready.has_value());
        CHECK_FALSE(ready->handle == target->handle);
        CHECK_FALSE(fixture.npcs().query(target->handle).has_value());
    }

    TEST_CASE("picking querying and render lifetimes do not advance the body clock or change the world hash")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        sim::World world;
        sim::WorldSetup setup;
        setup.mode = sim::WorldMode::Town;
        setup.roomId = 41;
        REQUIRE(world.init(setup));
        const auto entity = sim::town::spawnTownPuppet(world, 101,
            {Fixed::fromInt(524), {}, Fixed::fromInt(230)}, 1);
        const auto hero = visualHero(world, entity);
        const auto hash = world.hash();
        PickingFixture fixture;
        REQUIRE(fixture.setup(placement()));
        auto& body = fixture.body(23);
        const auto target = fixture.npcs().pick(centerInWorld(body));
        REQUIRE(target.has_value());
        const std::string animation = body.getCurrent().animationName();
        for (int attempt = 0; attempt < 64; ++attempt)
        {
            const auto picked = fixture.npcs().pick(centerInWorld(body));
            REQUIRE(picked.has_value());
            CHECK(picked->handle == target->handle);
            CHECK(fixture.npcs().query(target->handle).has_value());
            CHECK(fixture.npcs().queryContact(target->handle, hero).has_value());
            CHECK_EQ(fixture.npcs().targets().size(), 1U);
        }
        CHECK_EQ(std::string(body.getCurrent().animationName()), animation);
        CHECK_EQ(world.hash(), hash);
        const auto& npc = conf::Config::instance().get<conf::NpcConfig>(4);
        const float duration = body.findAnimation("stand").duration();
        REQUIRE_GT(duration, 0.0f);
        fixture.npcs().present(duration * 0.5f);
        for (int attempt = 0; attempt < 64; ++attempt)
        {
            CHECK(fixture.npcs().pick(centerInWorld(body)).has_value());
            CHECK(fixture.npcs().query(target->handle).has_value());
            CHECK(fixture.npcs().queryContact(target->handle, hero).has_value());
        }
        fixture.npcs().present(duration * 0.5f);
        if (npc.actionTimes > 1)
            CHECK_EQ(std::string(body.getCurrent().animationName()), "stand");
        for (int32_t loop = 1; loop < npc.actionTimes; ++loop)
            fixture.npcs().present(duration);
        CHECK_EQ(std::string(body.getCurrent().animationName()), npc.actionName);
        CHECK_EQ(world.hash(), hash);
        fixture.npcs().clear();
        CHECK_EQ(world.hash(), hash);
    }
}

#endif
