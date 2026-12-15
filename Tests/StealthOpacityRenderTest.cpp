#include "doctest/doctest.h"
#include "mugen/sim/town/TownCommands.h"
#include "mugen/render/battle/AvatarPresenter.h"
#include "mugen/render/battle/WorldPresenter.h"
#include "mugen/render/battle/PetFollower.h"

#ifdef RUNTIME_IN_AXMOL

#    include "GhostRenderScene.h"
#    include "mugen/avatar/AvatarAccessoryRules.h"
#    include "mugen/avatar/AvatarPaths.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/render/spine/SpineSkeletonCache.h"
#    include "mugen/sim/life/EntityFactory.h"
#    include "mugen/sim/skill/LoadoutRules.h"
#    include "../TestsHeadless/support/AdmittedTransfer.h"
#    include "spine_3_4/SkeletonAnimation.h"
#    include "spine_3_4/RegionAttachment.h"
#    include "spine_3_4/MeshAttachment.h"
#    include "spine_3_4/AttachmentVertices.h"
#    include "spine_3_4/Skin.h"

#    include <algorithm>
#    include <array>
#    include <chrono>
#    include <cmath>
#    include <concepts>
#    include <cstdint>
#    include <limits>
#    include <memory>
#    include <optional>
#    include <span>
#    include <string>
#    include <thread>
#    include <type_traits>
#    include <utility>
#    include <vector>

namespace
{
using namespace mugen;
using namespace mugen::sim;

// 所有缺失能力只在依赖上下文中检测，不命名尚不存在的全局行类型。
template <class P>
concept ViewerApi = requires(P& presenter, view::ViewerContext viewer) {
    { presenter.setViewerContext(viewer) } -> std::same_as<void>;
};
template <class R>
concept HpFields = requires(const R& row) {
    { row.entity } -> std::same_as<const Entity&>;
    { row.configId } -> std::same_as<const int32_t&>;
    { row.anchor } -> std::same_as<const ax::Vec2&>;
    { row.hpRatio } -> std::same_as<const float&>;
};
template <class T>
struct ConstHpSpan : std::false_type {};
template <class R>
struct ConstHpSpan<std::span<const R>> : std::bool_constant<HpFields<R>> {};
template <class P>
concept RowsApi = requires(const P& presenter) {
    presenter.overheadHpRows();
    requires noexcept(presenter.overheadHpRows());
    requires ConstHpSpan<decltype(presenter.overheadHpRows())>::value;
};
template <class P>
concept PetApi = requires(P& pet, bool visible, uint8_t opacity) {
    { pet.setPresentation(visible, opacity) } -> std::same_as<void>;
};
constexpr bool kUnit1Capability = ViewerApi<AvatarPresenter> && ViewerApi<WorldPresenter> &&
                                  RowsApi<AvatarPresenter> && PetApi<PetFollower>;

// 缺失时不执行替代实现；首条 REQUIRE 会先使当前生产的每个用例明确失败。
template <class P>
void viewer(P& presenter, view::ViewerContext context)
{
    if constexpr (ViewerApi<P>)
        presenter.setViewerContext(context);
    else
        FAIL("Missing real setViewerContext capability");
}
template <class P>
void petPresentation(P& pet, bool visible, uint8_t opacity)
{
    if constexpr (PetApi<P>)
        pet.setPresentation(visible, opacity);
    else
        FAIL("Missing real PetFollower::setPresentation capability");
}
template <class P, class F>
void rows(const P& presenter, F inspect)
{
    if constexpr (RowsApi<P>)
        inspect(presenter.overheadHpRows());
    else
        FAIL("Missing real typed const-span overheadHpRows capability");
}
template <class P>
size_t rowCount(const P& presenter)
{
    size_t count = 0;
    rows(presenter, [&](auto actual) { count = actual.size(); });
    return count;
}
template <class P>
bool hasRow(const P& presenter, Entity entity)
{
    bool found = false;
    rows(presenter, [&](auto actual) {
        found = std::any_of(actual.begin(), actual.end(), [&](const auto& row) { return row.entity == entity; });
    });
    return found;
}
template <class P>
void checkRow(const P& presenter, Entity entity, int32_t configId, ax::Vec2 anchor, float ratio)
{
    rows(presenter, [&](auto actual) {
        const auto found = std::find_if(actual.begin(), actual.end(), [&](const auto& row) { return row.entity == entity; });
        REQUIRE(found != actual.end());
        CHECK_EQ(found->configId, configId);
        CHECK_EQ(found->anchor.x, doctest::Approx(anchor.x));
        CHECK_EQ(found->anchor.y, doctest::Approx(anchor.y));
        CHECK_EQ(found->hpRatio, doctest::Approx(ratio));
    });
}

bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* renderView = ax::RenderViewImpl::createWithRect("StealthOpacityRender", ax::Rect(0, 0, 1136, 640));
        if (!renderView)
            return false;
        director->setRenderView(renderView);
        renderView->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    }
    auto& config = conf::Config::instance();
    auto* assets = AvatarAssetCache::getInstance();
    return (config.loaded() || config.load("/mugen/config/config.bin")) &&
           (assets->isLoaded() || assets->load("/mugen/config/avatar.bin"));
}

// 限时只限制资源回调等待，成功条件必须观察当前实际资源。
template <class F>
void until(F completed)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!completed())
    {
        REQUIRE_MESSAGE(std::chrono::steady_clock::now() < deadline, "Current resource completion deadline exceeded");
        {
            ax::AutoreleasePool callbacks("StealthOpacityRender.callbacks");
            ax::Director::getInstance()->getScheduler()->update(0.0f);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

struct WorldFacts
{
    uint64_t frame = 0;
    uint64_t hash = 0;
    std::vector<uint8_t> bytes;
};
WorldFacts facts(const World& world)
{
    ByteBuffer buffer;
    world.serialize(buffer);
    return {world.frame(), world.hash(), {buffer.data(), buffer.data() + buffer.len()}};
}
void unchanged(const World& world, const WorldFacts& before)
{
    const auto after = facts(world);
    CHECK_EQ(after.frame, before.frame);
    CHECK_EQ(after.hash, before.hash);
    CHECK(after.bytes == before.bytes);
}

FashionAppearance fashion(int32_t roleId = 101)
{
    FashionAppearance look;
    look.roleId = roleId;
    if (roleId == 101)
        look.baseFashion[FashionPosition::kWing] = 16101;
    return look;
}
AvatarDesc fashionDesc()
{
    AvatarDesc desc;
    REQUIRE(FashionResolver::resolve(fashion(), desc));
    REQUIRE_EQ(desc.skeleton, "/mugen/spine/hero/rw_newzhujue_lishihe.skel");
    REQUIRE_EQ(desc.scale, doctest::Approx(0.25f));
    REQUIRE_EQ(desc.skin, "tiankong");
    REQUIRE((desc.accessories == std::array<int32_t, 4>{14001, 16101, 0, 0}));
    return desc;
}

// 使用真实工厂装配；渲染夹具只显式控制状态/阵营，不声称自然隐身取得。
Entity addRole(World& world, int x, bool raw, int32_t roleId = 101, EntityRoleType type = EntityRoleType::kMonster,
               std::optional<uint32_t> playerSlot = std::nullopt)
{
    const auto entity = town::spawnTownRole(world, roleId, 1, {Fixed::fromInt(x), {}, Fixed::fromInt(220)}, 1, playerSlot);
    REQUIRE_NE(entity.value, 0U);
    auto& identity = world.ecs().get<IdentityComponent>(entity);
    identity.roleType = type;
    identity.camp = EntityCamp::OurFriend;
    identity.hostileMask = EntityCamp::Our;
    auto& motion = world.ecs().get<MotionStateComponent>(entity);
    motion.motionFile = raw ? "" : AvatarPaths::motionFileFromSpine(AvatarPaths::resolveRoleSpine(roleId).skeleton);
    motion.motionName = "stand";
    motion.loop = true;
    motion.timeMs = Fixed::fromInt(100);
    auto& health = world.ecs().get<HealthComponent>(entity);
    health.hp = Fixed::fromInt(75);
    health.maxHp = Fixed::fromInt(100);
    health.dead = false;
    return entity;
}
Entity addViewer(World& world, EntityCamp mask = EntityCamp::Enemy, std::optional<uint32_t> slot = std::nullopt)
{
    const auto entity = world.ecs().create();
    IdentityComponent identity;
    identity.kind = SpawnKind::Role;
    identity.configId = 101;
    identity.camp = EntityCamp::Our;
    identity.hostileMask = mask;
    world.ecs().add(entity, identity);
    // 观察者可存活但不参与显示投影，仍是合法公开 ViewerContext。
    world.ecs().add(entity, InactiveComponent{});
    if (slot)
        world.ecs().singleton<PlayerSlots>().entities[*slot] = entity;
    return entity;
}
void stealth(World& world, Entity entity, bool enabled)
{
    auto& flags = world.ecs().get<StatusFlagsComponent>(entity);
    while (flags.active(ExtraState::Stealth))
        flags.remove(ExtraState::Stealth);
    if (enabled)
        flags.add(ExtraState::Stealth);
}
std::optional<VisualEntityView> projected(const World& world, Entity entity, view::ViewerContext context = std::nullopt)
{
    std::vector<VisualEntityView> visuals;
    view::collectVisualEntities(world, visuals, context);
    const auto found = std::find_if(visuals.begin(), visuals.end(), [&](const auto& v) { return v.entity == entity; });
    return found == visuals.end() ? std::nullopt : std::optional<VisualEntityView>(*found);
}

// 节点定位以当前公开坐标/偏移为准；不访问状态映射或添加测试身份。
ax::Node* displayAt(ax::Node& root, const World& world, Entity entity, const VisualPos& offset = {})
{
    const auto visual = projected(world, entity);
    if (!visual)
        return nullptr;
    int32_t tier = 0;
    std::vector<int32_t> spineOffset;
    if (visual->kind == VisualEntityKind::Role)
    {
        const auto& row = conf::Config::instance().get<conf::battle::RoleDef>(visual->configId);
        tier = row.tier;
        spineOffset = row.spineRelativePosition;
    }
    else if (visual->kind == VisualEntityKind::Portal)
    {
        const auto& row = conf::Config::instance().get<conf::PortalConfig>(visual->configId);
        tier = row.tier;
        spineOffset = row.spineRelativePosition;
    }
    else
        return nullptr;
    const auto axis = [&](size_t i) { return i < spineOffset.size() ? float(spineOffset[i]) : 0.0f; };
    const float x = visual->position.x.toFloatForRender() + offset.x + visual->towardX * axis(0);
    const float depth = visual->position.z.toFloatForRender() + offset.z +
                        (visual->vectorZ < Fixed{} ? -axis(2) : axis(2));
    const float y = visual->position.y.toFloatForRender() + offset.y + axis(1) + depth;
    auto* layer = root.getChildByName(fmt::format("tier_{}", tier));
    if (!layer)
        return nullptr;
    ax::Node* result = nullptr;
    for (auto* child : layer->getChildren())
        if ((dynamic_cast<Avatar*>(child) || dynamic_cast<MgSkeletonAnimation*>(child)) &&
            std::abs(child->getPositionX() - x) < 0.02f && std::abs(child->getPositionY() - y) < 0.02f &&
            child->getLocalZOrder() == -static_cast<int>(std::floor(depth)))
        {
            REQUIRE(result == nullptr);
            result = child;
        }
    return result;
}
MgSkeletonAnimation& body(ax::Node& display)
{
    if (auto* raw = dynamic_cast<MgSkeletonAnimation*>(&display))
        return *raw;
    MgSkeletonAnimation* result = nullptr;
    for (auto* child : display.getChildren())
        if (auto* candidate = dynamic_cast<MgSkeletonAnimation*>(child);
            candidate && child->getLocalZOrder() == AvatarAccessoryRules::kBodyZOrder)
        {
            REQUIRE(result == nullptr);
            result = candidate;
        }
    REQUIRE(result);
    return *result;
}
spine34::SkeletonAnimation& inner(MgSkeletonAnimation& skeleton)
{
    REQUIRE(skeleton.isValid());
    REQUIRE_EQ(skeleton.getChildrenCount(), 1);
    auto* node = dynamic_cast<spine34::SkeletonAnimation*>(skeleton.getChildren().front());
    REQUIRE(node);
    return *node;
}
bool visibleUnder(const ax::Node& node, const ax::Node& root)
{
    for (auto* current = &node; current; current = current->getParent())
    {
        if (!current->isVisible())
            return false;
        if (current == &root)
            return true;
    }
    return false;
}
void skeletons(ax::Node& root, std::vector<MgSkeletonAnimation*>& result, const MgSkeletonData* data = nullptr)
{
    for (auto* child : root.getChildren())
    {
        if (auto* node = dynamic_cast<MgSkeletonAnimation*>(child); node && (!data || node->skeletonData() == data))
            result.push_back(node);
        else
            skeletons(*child, result, data);
    }
}
std::vector<MgSkeletonAnimation*> matching(ax::Node& root, const MgSkeletonDataPtr& data)
{
    std::vector<MgSkeletonAnimation*> result;
    skeletons(root, result, data.get());
    return result;
}
void canvases(ax::Node& root, std::vector<ax::RenderTexture*>& result)
{
    for (auto* child : root.getChildren())
        if (auto* canvas = dynamic_cast<ax::RenderTexture*>(child))
            result.push_back(canvas);
        else
            canvases(*child, result);
}
std::vector<ax::RenderTexture*> canvases(ax::Node& root)
{
    std::vector<ax::RenderTexture*> result;
    canvases(root, result);
    return result;
}
ax::Node* named(ax::Node& root, const char* name)
{
    for (auto* child : root.getChildren())
    {
        if (child->getName() == name)
            return child;
        if (auto* found = named(*child, name))
            return found;
    }
    return nullptr;
}

const conf::PetConfig& petRow(size_t ordinal = 0)
{
    const conf::PetConfig* first = nullptr;
    for (const auto& row : conf::Config::instance().table<conf::PetConfig>())
        if (row.spineId > 0 && AvatarPaths::resolveSpine(row.spineId).valid)
        {
            if (!first)
            {
                first = &row;
                if (ordinal == 0)
                    return row;
            }
            else if (row.spineId != first->spineId)
                return row;
        }
    FAIL("Two distinct configured pet resources are required");
    return *first;
}
MgSkeletonAnimation& petNode(ax::Node& root, const conf::PetConfig& pet)
{
    const auto data = SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId);
    REQUIRE(data);
    const auto result = matching(root, data);
    REQUIRE_EQ(result.size(), 1U);
    return *result.front();
}

class Fixture final
{
public:
    explicit Fixture(WorldMode mode = WorldMode::Battle)
    {
        WorldSetup setup;
        setup.mode = mode;
        setup.roomId = mode == WorldMode::Town ? 41 : 2010101;
        setup.aiEnabled = false;
        setup.players.push_back(loadout::defaultSetup(101));
        REQUIRE(m_world.init(setup));
        m_presenter.setEntityLayer(m_root);
        m_root.onEnter();
    }
    ~Fixture()
    {
        ax::Director::getInstance()->getRenderer()->render();
        m_presenter.clear();
        ax::Director::getInstance()->getRenderer()->render();
        m_root.onExit();
    }
    Entity role(bool raw = true, int x = 500, int32_t configId = 101)
    {
        const auto entity = addRole(m_world, x, raw, configId);
        if (!raw)
            REQUIRE(m_presenter.setEntityAppearance(entity.value, fashion(configId)));
        return entity;
    }
    void present(float delta = 0.0f, float alpha = 1.0f)
    {
        const auto before = facts(m_world);
        m_presenter.present(m_world, alpha, delta);
        m_presenter.presentBuffSpines(delta);
        unchanged(m_world, before);
    }
    ax::Node* find(Entity entity, float alpha = 1.0f)
    {
        VisualPos offset;
        m_presenter.renderOffset(entity.value, alpha, &offset);
        return displayAt(m_root, m_world, entity, offset);
    }
    ax::Node& node(Entity entity, float alpha = 1.0f)
    {
        auto* result = find(entity, alpha);
        REQUIRE(result);
        return *result;
    }
    void ready(Entity entity)
    {
        until([&] {
            present();
            auto* display = find(entity);
            if (!display)
                return false;
            if (auto* avatar = dynamic_cast<Avatar*>(display))
                return avatar->currentAppearanceReady();
            return static_cast<MgSkeletonAnimation*>(display)->isValid();
        });
        present();
    }
    void consume(Entity entity, PresentationPayload payload)
    {
        PresentationEvent event;
        event.entity = entity;
        event.frame = m_world.frame();
        event.payload = std::move(payload);
        const auto before = facts(m_world);
        m_presenter.consumeVisualEffect(event);
        unchanged(m_world, before);
    }
    void next() { ++m_world.ecs().singleton<WorldClock>().frame; }
    World& world() { return m_world; }
    AvatarPresenter& presenter() { return m_presenter; }
    ax::Node& root() { return m_root; }

private:
    ghost_render_test::SceneScope m_scene;  // 覆盖独立树与真实渲染命令的完整生命周期。
    World m_world;
    ax::Node m_root;                       // 在拥有者清理后才退出并析构。
    AvatarPresenter m_presenter;
};

// 实际配置事实控制连续效果；不执行或复制准入规则，不修改资源/配置表。
void ghost(World& world, Entity entity)
{
    const auto& clips = conf::Config::instance().table<conf::battle::ClipDef>();
    const auto found = std::find_if(clips.begin(), clips.end(), [](const auto& clip) {
        return std::any_of(clip.cues.begin(), clip.cues.end(), [](const auto& cue) {
            return cue.kind == conf::battle::ClipCueKind::Ghost;
        });
    });
    REQUIRE(found != clips.end());
    world.ecs().get<ActionTimelineComponent>(entity).clipId = found->id;
}
void outline(World& world, Entity entity)
{
    const auto& defs = conf::Config::instance().table<conf::battle::BuffDef>();
    const auto found = std::find_if(defs.begin(), defs.end(), [](const auto& def) {
        return def.status == conf::battle::LowerStatus::Lowered &&
               std::any_of(def.persistent.begin(), def.persistent.end(), [](const auto& op) {
                   return op.effect == conf::battle::OpEffect::Active && op.kind == conf::battle::BuffOpKind::Visual &&
                          op.visual == conf::battle::VisualKind::SuperArmorOutline;
               });
    });
    REQUIRE(found != defs.end());
    auto& list = world.ecs().get<BuffListComponent>(entity);
    list.instances.push_back(BuffInstance{.serial = list.nextSerial++, .id = found->id, .active = true, .latched = true});
    REQUIRE(view::readProtectionOutline(world, entity).kind != ProtectionOutlineKind::None);
}
void buff(World& world, Entity entity)
{
    const auto& def = conf::Config::instance().get<conf::battle::BuffDef>(58);
    REQUIRE_EQ(def.presentation.spineId, 7124);
    auto& list = world.ecs().get<BuffListComponent>(entity);
    list.instances.push_back(BuffInstance{.serial = list.nextSerial++, .id = 58, .active = true});
}

void alpha(ax::Node& display, uint8_t expected)
{
    CHECK(display.isCascadeOpacityEnabled());
    CHECK_EQ(display.getOpacity(), expected);
    CHECK_EQ(display.getDisplayedOpacity(), expected);
    auto& skeleton = body(display);
    CHECK_EQ(skeleton.getDisplayedOpacity(), expected);
    CHECK_EQ(inner(skeleton).getDisplayedOpacity(), expected);
}
// 材质和 donor attachment 身份均来自真实已加载身体，不用 uniform 代替像素矩阵。
void donors(Avatar& avatar)
{
    REQUIRE(avatar.currentAppearanceReady());
    const auto desc = fashionDesc();
    auto& skeleton = body(avatar);
    REQUIRE(skeleton.isDataExclusive());
    auto* nativeBody = inner(skeleton).getSkeleton();
    for (const auto slot : {AvatarAccessorySlot::kWeapon, AvatarAccessorySlot::kWing})
    {
        const auto donor = SpineSkeletonCache::getInstance()->getOrCreate(desc.accessory(slot));
        REQUIRE(donor);
        const auto nodes = matching(avatar, donor);
        REQUIRE_EQ(nodes.size(), 1U);
        REQUIRE(nodes.front()->isValid());
        const auto rule = AvatarAccessoryRules::rule(slot, desc.characterClass);
        REQUIRE(rule.graftSlots);
        auto* skin = spSkeletonData_findSkin(static_cast<spSkeletonData*>(donor->nativeSkeletonData()), "default");
        REQUIRE(skin);
        size_t installed = 0, textured = 0;
        for (const auto& name : *rule.graftSlots)
        {
            auto* attachment = spSkin_getAttachment(skin, -1, name.c_str());
            if (!attachment)
                continue;
            REQUIRE(nativeBody->data);
            REQUIRE(nativeBody->data->defaultSkin);
            REQUIRE(nativeBody->skin);
            const std::array<const spSkin*, 2> destinations{nativeBody->data->defaultSkin, nativeBody->skin};
            const spSkin* destination = nullptr;
            for (const auto* candidate : destinations)
            {
                if (!candidate || (destination && candidate == destination))
                    continue;
                if (spSkin_getAttachment(candidate, -1, name.c_str()))
                {
                    destination = candidate;
                    break;
                }
            }
            REQUIRE(destination);
            CHECK(spSkin_getAttachment(destination, -1, name.c_str()) == attachment);
            ++installed;
            spine34::AttachmentVertices* vertices = nullptr;
            if (attachment->type == SP_ATTACHMENT_REGION)
                vertices = static_cast<spine34::AttachmentVertices*>(
                    reinterpret_cast<spRegionAttachment*>(attachment)->rendererObject);
            else if (attachment->type == SP_ATTACHMENT_MESH)
                vertices = static_cast<spine34::AttachmentVertices*>(
                    reinterpret_cast<spMeshAttachment*>(attachment)->rendererObject);
            if (vertices)
            {
                REQUIRE(vertices->_texture);
                REQUIRE(vertices->_texture->getBackendTexture());
                REQUIRE(vertices->_triangles);
                ++textured;
            }
        }
        CHECK_GT(installed, 0U);
        CHECK_GT(textured, 0U);
    }
}

// 仅观察真实释放和排队命令执行，不替换生产回调。
class ReleaseObserver final : public ax::Object
{
public:
    explicit ReleaseObserver(int& count) : m_count(count) {}
    ~ReleaseObserver() override { ++m_count; }
private:
    int& m_count;
};
void observe(ax::Node& node, int& count)
{
    auto* observer = new ReleaseObserver(count);
    node.setUserObject(observer);
    observer->release();
}
class DrawProbe final : public ax::Node
{
public:
    explicit DrawProbe(int& executed) : m_executed(executed) {}
    void draw(ax::Renderer* renderer, const ax::Mat4&, uint32_t) override
    {
        renderer->addCallbackCommand([this] { ++m_executed; });
    }
private:
    int& m_executed;
};

// Town 夹具按实际公开身体边界控制门保护区重叠；不复制生产透明度计算器。
ax::Rect boundsIn(ax::Node& display, ax::Node& layer)
{
    ax::Rect bounds;
    const ax::Node* coordinates = nullptr;
    if (auto* avatar = dynamic_cast<Avatar*>(&display))
    {
        bounds = avatar->localSkeletonBounds();
        coordinates = avatar;
    }
    else
    {
        bounds = static_cast<MgSkeletonAnimation&>(display).getBoundingBox();
        coordinates = display.getParent();
    }
    const std::array<ax::Vec2, 4> corners{{bounds.origin, {bounds.getMaxX(), bounds.getMinY()},
                                         {bounds.getMinX(), bounds.getMaxY()}, {bounds.getMaxX(), bounds.getMaxY()}}};
    ax::Vec2 low = layer.convertToNodeSpace(coordinates->convertToWorldSpace(corners.front()));
    ax::Vec2 high = low;
    for (const auto& corner : corners)
    {
        const auto point = layer.convertToNodeSpace(coordinates->convertToWorldSpace(corner));
        low.x = std::min(low.x, point.x); low.y = std::min(low.y, point.y);
        high.x = std::max(high.x, point.x); high.y = std::max(high.y, point.y);
    }
    return {low.x, low.y, high.x - low.x, high.y - low.y};
}
class TownFixture final
{
public:
    TownFixture() : m_fixture(WorldMode::Town)
    {
        const auto& portals = conf::Config::instance().table<conf::PortalConfig>();
        const auto found = std::find_if(portals.begin(), portals.end(), [](const auto& row) {
            return row.resSpineId > 0 && row.tier == conf::Config::instance().get<conf::battle::RoleDef>(101).tier &&
                   AvatarPaths::resolveSpine(row.resSpineId).valid;
        });
        REQUIRE(found != portals.end());
        m_portal = town::spawnTownPortal(world(), found->id, {Fixed::fromInt(400), {}, Fixed::fromInt(300)});
        REQUIRE_NE(m_portal.value, 0U);
        m_subject = m_fixture.role(false, 700);
        m_fixture.presenter().setTownRemotePresentation(m_subject, {TownRemoteDetail::Full, true});
        m_fixture.presenter().setTownHotspots({m_portal});
        m_fixture.presenter().setTownImportantEntity(m_subject);
        m_fixture.ready(m_subject);
        m_fixture.presenter().setTownImportantEntity({});
        REQUIRE(m_fixture.find(m_portal));
    }
    void overlap(float fraction, bool front = true)
    {
        auto& subjectTransform = world().ecs().get<TransformComponent>(m_subject);
        const float oldZ = subjectTransform.position.z.toFloatForRender();
        const float gateZ = world().ecs().get<TransformComponent>(m_portal).position.z.toFloatForRender();
        const int targetZ = static_cast<int>(gateZ) + (front ? -1 : 1);
        const auto gate = boundsIn(m_fixture.node(m_portal), m_fixture.root());
        const ax::Rect zone(gate.origin.x + gate.size.width * 0.2f, gate.origin.y,
                             gate.size.width * 0.6f, gate.size.height * 0.7f);
        const auto subject = boundsIn(node(), m_fixture.root());
        REQUIRE_GT(zone.size.width, 0.0f);
        REQUIRE_GT(zone.size.height, 0.0f);
        REQUIRE_GT(subject.size.width, 0.0f);
        REQUIRE_GT(subject.size.height, 0.0f);
        const float height = std::min(zone.size.height, subject.size.height);
        const float area = std::min(zone.size.width * zone.size.height, subject.size.width * subject.size.height);
        const float overlapWidth = fraction * area / height;
        REQUIRE_LT(overlapWidth, std::min(zone.size.width, subject.size.width));
        const float xDelta = zone.getMaxX() - overlapWidth - subject.getMinX();
        const float yDelta = zone.getMidY() - subject.size.height * 0.5f - subject.getMinY();
        const auto fixed = [](float value) { return Fixed::fromRaw(static_cast<int64_t>(std::llround(value * Fixed::kOne))); };
        // 先按当前显示边界算出完整目标，再一次提交，避免中间几何改变遮挡迟滞。
        subjectTransform.position.z = Fixed::fromInt(targetZ);
        subjectTransform.position.y += Fixed::fromInt(static_cast<int>(oldZ) - targetZ);
        subjectTransform.position.x += fixed(xDelta);
        subjectTransform.position.y += fixed(yDelta);
        m_fixture.next();
        m_fixture.present();
        const auto positioned = boundsIn(node(), m_fixture.root());
        const float width = std::max(0.0f, std::min(positioned.getMaxX(), zone.getMaxX()) -
                                                  std::max(positioned.getMinX(), zone.getMinX()));
        const float intersectHeight = std::max(0.0f, std::min(positioned.getMaxY(), zone.getMaxY()) -
                                                            std::max(positioned.getMinY(), zone.getMinY()));
        CHECK_EQ(width * intersectHeight / area, doctest::Approx(fraction).epsilon(0.001));
        CHECK((node().getLocalZOrder() > m_fixture.node(m_portal).getLocalZOrder()) == front);
    }
    World& world() { return m_fixture.world(); }
    Fixture& fixture() { return m_fixture; }
    ax::Node& node() { return m_fixture.node(m_subject); }
    Entity subject() const { return m_subject; }
private:
    Fixture m_fixture;
    Entity m_portal;
    Entity m_subject;
};

enum class WorldEntry { Local, CallerBatch };
class WorldFixture final
{
public:
    WorldFixture()
    {
        WorldSetup setup;
        setup.roomId = 2010101;
        setup.aiEnabled = false;
        setup.players.push_back(loadout::defaultSetup(101));
        REQUIRE(m_world.init(setup));
        m_entity = addRole(m_world, 700, true, 101, EntityRoleType::kMonster, 0);
        m_presenter = std::make_unique<WorldPresenter>(m_root);
        m_presenter->setFollowEntity(m_entity);
        m_root.onEnter();
    }
    ~WorldFixture()
    {
        ax::Director::getInstance()->getRenderer()->render();
        m_presenter.reset();
        ax::Director::getInstance()->getRenderer()->render();
        m_root.onExit();
    }
    void present(WorldEntry entry, const std::vector<PresentationEvent>& events = {}, float delta = 0.0f)
    {
        if (entry == WorldEntry::Local)
            m_world.ecs().singleton<PresentationEvents>().events = events;
        const auto before = facts(m_world);
        if (entry == WorldEntry::Local)
            m_presenter->present(m_world, 1.0f, delta);
        else
            m_presenter->presentEvents(events, m_world, 1.0f, delta);
        unchanged(m_world, before);
    }
    ax::Node* display()
    {
        const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(101);
        auto* tier = named(m_root, fmt::format("tier_{}", role.tier).c_str());
        if (!tier)
            return nullptr;
        ax::Node* result = nullptr;
        for (auto* child : tier->getChildren())
            if ((dynamic_cast<Avatar*>(child) || dynamic_cast<MgSkeletonAnimation*>(child)) &&
                std::abs(child->getPositionX() - 700.0f) < 0.02f &&
                child->getLocalZOrder() == -220)
            {
                REQUIRE(result == nullptr);
                result = child;
            }
        return result;
    }
    World& world() { return m_world; }
    WorldPresenter& presenter() { return *m_presenter; }
    ax::Node& root() { return m_root; }
    Entity entity() const { return m_entity; }
private:
    ghost_render_test::SceneScope m_scene;
    World m_world;
    ax::Node m_root;
    std::unique_ptr<WorldPresenter> m_presenter;
    Entity m_entity;
};
PresentationEvent event(Entity entity, uint64_t frame, uint64_t seq, PresentationPayload payload)
{
    PresentationEvent result;
    result.entity = entity;
    result.frame = frame;
    result.seq = seq;
    result.payload = std::move(payload);
    return result;
}
}  // namespace

TEST_SUITE("StealthOpacityRender")
{
    TEST_CASE("production viewer row and pet presentation capability")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        viewer(fixture.presenter(), std::nullopt);
        CHECK_EQ(rowCount(fixture.presenter()), 0U);
        const auto entity = fixture.role();
        fixture.ready(entity);
        REQUIRE(hasRow(fixture.presenter(), entity));
        fixture.presenter().clear();
        CHECK_EQ(rowCount(fixture.presenter()), 0U);
    }

    TEST_CASE("null viewer preserves ordinary projection and attaches the requested pet once the body is ready")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto entity = fixture.role();
        const auto observer = addViewer(fixture.world(), EntityCamp::OurFriend, 0);
        REQUIRE(view::playerEntity(fixture.world(), 0) == observer);
        stealth(fixture.world(), entity, true);
        fixture.presenter().setFollowEntity(entity);
        const auto& pet = petRow();
        fixture.presenter().setPet(pet.id, pet.spineId);
        const auto petData = SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId);
        REQUIRE(petData);
        REQUIRE(fixture.find(entity) == nullptr);
        CHECK(matching(fixture.root(), petData).empty());
        REQUIRE(projected(fixture.world(), entity)->hostileToViewer == std::nullopt);
        viewer(fixture.presenter(), std::nullopt);
        fixture.ready(entity);
        auto& attached = petNode(fixture.root(), pet);
        CHECK(attached.isVisible());
        CHECK_EQ(attached.getOpacity(), 255);
        alpha(fixture.node(entity), 255);
        CHECK(hasRow(fixture.presenter(), entity));
        const auto& effects = conf::Config::instance().table<conf::battle::EffectDef>();
        const auto found = std::find_if(effects.begin(), effects.end(), [](const auto& row) { return row.preloadCount > 0; });
        REQUIRE(found != effects.end());
        const auto before = facts(fixture.world());
        fixture.presenter().prewarmEffects({found->id});
        unchanged(fixture.world(), before);
        fixture.present();
        CHECK(&petNode(fixture.root(), pet) == &attached);
        alpha(fixture.node(entity), 255);
    }

    TEST_CASE("explicit viewer is directional and distinct from follow")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto entity = fixture.role();
        const auto observer = addViewer(fixture.world(), EntityCamp::Enemy);
        fixture.presenter().setFollowEntity(entity);
        stealth(fixture.world(), entity, true);
        // 同跟随无关；观察者不敌对 OurFriend，目标反向敌对 Our 仍可见且半透明。
        viewer(fixture.presenter(), observer);
        auto visual = projected(fixture.world(), entity, observer);
        REQUIRE(visual);
        REQUIRE(visual->hostileToViewer == std::optional<bool>{false});
        fixture.ready(entity);
        alpha(fixture.node(entity), 77);
        fixture.world().ecs().get<IdentityComponent>(entity).hostileMask = kNoCamp;
        fixture.present();
        alpha(fixture.node(entity), 77);
        fixture.world().ecs().get<IdentityComponent>(observer).hostileMask = EntityCamp::OurFriend;
        REQUIRE_FALSE(projected(fixture.world(), entity, observer));
        ax::RefPtr<ax::Node> retained = &fixture.node(entity);
        fixture.present();
        CHECK_FALSE(visibleUnder(*retained, fixture.root()));
        CHECK_FALSE(hasRow(fixture.presenter(), entity));
        stealth(fixture.world(), entity, false);
        fixture.ready(entity);
        alpha(fixture.node(entity), 255);
    }

    TEST_CASE("viewer switches re-evaluate the same simulation frame")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto entity = fixture.role();
        stealth(fixture.world(), entity, true);
        auto observer = addViewer(fixture.world(), EntityCamp::Enemy, 0);
        viewer(fixture.presenter(), view::playerEntity(fixture.world(), 0));
        const auto& pet = petRow();
        fixture.presenter().setEntityPet(entity, pet.id, pet.spineId);
        fixture.ready(entity);
        alpha(fixture.node(entity), 77);
        auto* current = &fixture.node(entity);
        ax::RefPtr<MgSkeletonAnimation> currentPet = &petNode(fixture.root(), pet);
        auto* track = inner(body(*current)).getCurrent(0);
        REQUIRE(track);
        const float phase = track->time;
        viewer(fixture.presenter(), observer);
        fixture.present();
        CHECK(&fixture.node(entity) == current);
        CHECK(&petNode(fixture.root(), pet) == currentPet.get());
        CHECK(inner(body(*current)).getCurrent(0) == track);
        CHECK_EQ(track->time, phase);
        const auto frame = fixture.world().frame();
        fixture.world().ecs().destroy(observer);
        fixture.world().ecs().flushDestroyed();
        const auto replacement = addViewer(fixture.world(), EntityCamp::OurFriend, 0);
        REQUIRE_EQ(observer.index(), replacement.index());
        REQUIRE_NE(observer.generation(), replacement.generation());
        observer = view::playerEntity(fixture.world(), 0);
        REQUIRE(observer == replacement);
        ax::RefPtr<ax::Node> retained = current;
        viewer(fixture.presenter(), observer);
        CHECK_EQ(rowCount(fixture.presenter()), 0U);
        CHECK_FALSE(visibleUnder(*currentPet, fixture.root()));
        VisualPos offset;
        CHECK_FALSE(fixture.presenter().renderOffset(entity.value, 1.0f, &offset));
        fixture.present();
        CHECK_FALSE(visibleUnder(*retained, fixture.root()));
        viewer(fixture.presenter(), std::nullopt);
        fixture.ready(entity);
        alpha(fixture.node(entity), 255);
        CHECK_EQ(fixture.world().frame(), frame);
    }

    TEST_CASE("cascade opacity reaches raw fashion and graft body exactly once")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        bool raw = true;
        SUBCASE("raw configured Spine88101") {}
        SUBCASE("current ready fashion with weapon and wing grafts") { raw = false; }
        Fixture fixture;
        const auto entity = fixture.role(raw);
        const auto observer = addViewer(fixture.world());
        viewer(fixture.presenter(), observer);
        fixture.ready(entity);
        auto& display = fixture.node(entity);
        auto& skeleton = body(display);
        REQUIRE(skeleton.isValid());
        if (raw)
            CHECK(skeleton.skeletonData() == SpineSkeletonCache::getInstance()->getOrCreate(88101).get());
        else
        {
            auto* avatar = dynamic_cast<Avatar*>(&display);
            REQUIRE(avatar);
            REQUIRE(avatar->currentAppearanceReady());
            donors(*avatar);
        }
        auto* material = inner(skeleton).getProgramState();
        REQUIRE(material);
        auto* track = inner(skeleton).getCurrent(0);
        REQUIRE(track);
        const float time = track->time;
        alpha(display, 255);
        stealth(fixture.world(), entity, true);
        fixture.present();
        REQUIRE(&fixture.node(entity) == &display);
        alpha(display, 77);
        CHECK(inner(skeleton).getProgramState() == material);
        CHECK_EQ(inner(skeleton).getCurrent(0)->time, time);
        if (!raw)
            for (auto* child : display.getChildren())
                if (auto* donor = dynamic_cast<MgSkeletonAnimation*>(child))
                {
                    CHECK_EQ(donor->getOpacity(), 255);
                    CHECK_EQ(donor->getDisplayedOpacity(), 77);
                    CHECK_EQ(inner(*donor).getDisplayedOpacity(), 77);
                }
        stealth(fixture.world(), entity, false);
        fixture.present();
        alpha(display, 255);
        CHECK(inner(skeleton).getProgramState() == material);
    }

    TEST_CASE("pet presentation intent applies before creation and after replacement")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ax::Node root;
        root.onEnter();
        PetFollower follower(root, true);
        const auto& first = petRow();
        const auto& second = petRow(1);
        petPresentation(follower, false, 77);
        follower.setPet(first.id, first.spineId);
        auto* initial = &petNode(root, first);
        CHECK_FALSE(initial->isVisible());
        CHECK_EQ(initial->getOpacity(), 77);
        petPresentation(follower, true, 77);
        CHECK(initial->isVisible());
        CHECK_EQ(inner(*initial).getDisplayedOpacity(), 77);
        follower.present({500, 0, 220, 1, 1}, 0.125f);
        auto* track = inner(*initial).getCurrent(0);
        REQUIRE(track);
        const float phase = track->time;
        follower.setPet(first.id, first.spineId);
        petPresentation(follower, true, 77);
        CHECK(&petNode(root, first) == initial);
        CHECK_EQ(inner(*initial).getCurrent(0)->time, phase);
        ax::RefPtr<MgSkeletonAnimation> old = initial;
        petPresentation(follower, false, 77);
        follower.setPet(second.id, second.spineId);
        auto& replaced = petNode(root, second);
        CHECK_FALSE(replaced.isVisible());
        CHECK_EQ(replaced.getOpacity(), 77);
        CHECK(old->getParent() == nullptr);
        old->update(30.0f);
        petPresentation(follower, true, 255);
        CHECK(replaced.isVisible());
        CHECK_EQ(replaced.getOpacity(), 255);
        CHECK_EQ(inner(replaced).getDisplayedOpacity(), 255);
        follower.clear();
        root.onExit();
    }

    TEST_CASE("hostile stealth omission suppresses current bodies siblings pets and rows")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto entity = fixture.role(false);
        const auto observer = addViewer(fixture.world(), EntityCamp::OurFriend);
        viewer(fixture.presenter(), observer);
        buff(fixture.world(), entity);
        const auto& pet = petRow();
        fixture.presenter().setEntityPet(entity, pet.id, pet.spineId);
        fixture.ready(entity);
        ax::RefPtr<ax::Node> retained = &fixture.node(entity);
        ax::RefPtr<MgSkeletonAnimation> retainedPet = &petNode(fixture.root(), pet);
        REQUIRE(hasRow(fixture.presenter(), entity));
        auto* front = named(fixture.root(), "buff_front");
        REQUIRE(front);
        REQUIRE_GT(front->getChildrenCount(), 0);
        std::vector<ax::RefPtr<ax::Node>> siblings;
        siblings.emplace_back(front);
        if (auto* back = named(fixture.root(), "buff_back"))
            siblings.emplace_back(back);
        for (const char* layerName : {"ground_shadow_1", "ground_shadow_2", "phantom_ground"})
            if (auto* layer = named(fixture.root(), layerName))
                for (auto* child : layer->getChildren())
                    siblings.emplace_back(child);
        REQUIRE_FALSE(siblings.empty());
        stealth(fixture.world(), entity, true);
        fixture.present();
        CHECK_FALSE(visibleUnder(*retained, fixture.root()));
        CHECK_FALSE(visibleUnder(*retainedPet, fixture.root()));
        for (const auto& sibling : siblings)
            CHECK_FALSE(visibleUnder(*sibling, fixture.root()));
        CHECK_FALSE(hasRow(fixture.presenter(), entity));
        // 晚到的真实资源回调即使完成，也不得重新浮现被过滤的旧拥有者。
        ax::Director::getInstance()->getScheduler()->update(0.0f);
        fixture.present();
        CHECK_FALSE(visibleUnder(*retained, fixture.root()));
        CHECK(matching(fixture.root(), SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId)).empty());
    }

    TEST_CASE("same frame reappearance restores retained appearance and pet intent")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto entity = fixture.role(false);
        const auto observer = addViewer(fixture.world(), EntityCamp::OurFriend);
        viewer(fixture.presenter(), observer);
        const auto& pet = petRow();
        fixture.presenter().setEntityPet(entity, pet.id, pet.spineId);
        fixture.ready(entity);
        const auto frame = fixture.world().frame();
        fixture.presenter().applyCorrection(entity, {35, 4, -8});
        stealth(fixture.world(), entity, true);
        fixture.present();
        auto& position = fixture.world().ecs().get<TransformComponent>(entity).position;
        position = {Fixed::fromInt(910), Fixed::fromInt(13), Fixed::fromInt(270)};
        stealth(fixture.world(), entity, false);
        fixture.ready(entity);
        auto* avatar = dynamic_cast<Avatar*>(&fixture.node(entity));
        REQUIRE(avatar);
        REQUIRE(avatar->currentAppearanceReady());
        donors(*avatar);
        auto& restoredPet = petNode(fixture.root(), pet);
        CHECK(restoredPet.isVisible());
        CHECK_EQ(restoredPet.getOpacity(), 255);
        VisualPos offset;
        REQUIRE(fixture.presenter().renderOffset(entity.value, 1.0f, &offset));
        CHECK_EQ(offset.x, doctest::Approx(0.0f));
        CHECK_EQ(offset.y, doctest::Approx(0.0f));
        CHECK_EQ(offset.z, doctest::Approx(0.0f));
        const auto visual = projected(fixture.world(), entity, observer);
        REQUIRE(visual);
        checkRow(fixture.presenter(), entity, 101,
                 {910 + visual->vertexPos.x.toFloatForRender(), 283 + visual->vertexPos.y.toFloatForRender()},
                 visual->hpRatio.toFloatForRender());
        CHECK_EQ(fixture.world().frame(), frame);
    }

    TEST_CASE("omitted owners reject stale pose offsets and post pass effects")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto entity = fixture.role(false);
        const auto observer = addViewer(fixture.world(), EntityCamp::OurFriend);
        viewer(fixture.presenter(), observer);
        fixture.ready(entity);
        auto& skeleton = body(fixture.node(entity));
        ax::RefPtr<MgSkeletonAnimation> retained = &skeleton;
        ax::RefPtr<ax::backend::ProgramState> originalMaterial = inner(skeleton).getProgramState();
        fixture.consume(entity, HitImpact{true});
        REQUIRE(inner(skeleton).getProgramState() != originalMaterial.get());
        stealth(fixture.world(), entity, true);
        ghost(fixture.world(), entity);
        outline(fixture.world(), entity);
        fixture.present();
        CHECK(inner(*retained).getProgramState() == originalMaterial.get());
        VisualPos offset{101, 102, 103};
        CHECK_FALSE(fixture.presenter().renderOffset(entity.value, 0.5f, &offset));
        const auto before = canvases(fixture.root()).size();
        fixture.consume(entity, HitImpact{true});
        fixture.consume(entity, BuffSpine{999, 7124, 1, 58});
        fixture.consume(entity, Ghost{Fixed::fromInt(-1)});
        fixture.consume(entity, SuperArmorBorder{true});
        fixture.presenter().presentBuffSpines(0.25f);
        fixture.present(0.25f);
        CHECK_EQ(canvases(fixture.root()).size(), before);
        CHECK(inner(*retained).getProgramState() == originalMaterial.get());
        CHECK_FALSE(visibleUnder(*retained, fixture.root()));
        CHECK_FALSE(hasRow(fixture.presenter(), entity));
        const auto buffData = SpineSkeletonCache::getInstance()->getOrCreate(7124);
        REQUIRE(buffData);
        CHECK(matching(fixture.root(), buffData).empty());
    }

    TEST_CASE("prior Ghost trails survive omission while new captures stop")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto entity = fixture.role();
        const auto observer = addViewer(fixture.world(), EntityCamp::OurFriend);
        viewer(fixture.presenter(), observer);
        fixture.ready(entity);
        ghost(fixture.world(), entity);
        fixture.present();
        auto before = canvases(fixture.root());
        REQUIRE_EQ(before.size(), 1U);
        ax::RefPtr<ax::RenderTexture> old = before.front();
        ax::Director::getInstance()->getRenderer()->render();
        pool.clear();
        const auto opacity = old->getSprite()->getOpacity();
        stealth(fixture.world(), entity, true);
        fixture.present(0.125f);
        const auto after = canvases(fixture.root());
        REQUIRE_EQ(after.size(), 1U);
        CHECK(after.front() == old.get());
        CHECK(old->getParent() != nullptr);
        CHECK_LT(old->getSprite()->getOpacity(), opacity);
        fixture.present(0.125f);
        CHECK_EQ(canvases(fixture.root()).size(), 1U);
        fixture.present(0.251f);
        CHECK(canvases(fixture.root()).empty());
        CHECK(old->getParent() == nullptr);
    }

    TEST_CASE("exact despawn retires pending intent and current rows")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto observer = addViewer(fixture.world());
        viewer(fixture.presenter(), observer);
        const auto entity = fixture.role(false);
        const auto& pet = petRow();
        fixture.presenter().setEntityPet(entity, pet.id, pet.spineId);
        fixture.ready(entity);
        REQUIRE(hasRow(fixture.presenter(), entity));
        ax::RefPtr<ax::Node> old = &fixture.node(entity);
        fixture.consume(entity, EntityDespawned{PresentEntityKind::Role, 101});
        CHECK_FALSE(hasRow(fixture.presenter(), entity));
        CHECK_FALSE(visibleUnder(*old, fixture.root()));
        CHECK(matching(fixture.root(), SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId)).empty());
        // World 仍含实体：此处明确隔离已接受生命周期事件的 renderer 清理语义。
        fixture.ready(entity);
        auto* rebuilt = dynamic_cast<Avatar*>(&fixture.node(entity));
        REQUIRE(rebuilt);
        REQUIRE(rebuilt->currentAppearanceReady());
        const auto wing = SpineSkeletonCache::getInstance()->getOrCreate(16101);
        REQUIRE(wing);
        CHECK(matching(*rebuilt, wing).empty());
        CHECK(matching(fixture.root(), SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId)).empty());
        const auto pending = addRole(fixture.world(), 1000, true);
        fixture.presenter().setEntityPet(pending, pet.id, pet.spineId);
        // 未建立 AvatarState 的宠物意图也必须被精确退休，不能靠可视状态存在来清理。
        fixture.consume(pending, EntityDespawned{PresentEntityKind::Role, 101});
        fixture.ready(pending);
        CHECK(matching(fixture.root(), SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId)).empty());
        fixture.presenter().setEntityPet(pending, pet.id, pet.spineId);
        fixture.present();
        REQUIRE_EQ(matching(fixture.root(), SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId)).size(), 1U);
        fixture.presenter().clearEntityPet(pending);
        fixture.present();
        CHECK(matching(fixture.root(), SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId)).empty());
    }

    TEST_CASE("recycled generation and look identity cannot inherit or retire replacement intent")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto observer = addViewer(fixture.world());
        viewer(fixture.presenter(), observer);
        const auto& pet = petRow();
        const auto old = fixture.role(false);
        fixture.presenter().setEntityPet(old, pet.id, pet.spineId);
        fixture.ready(old);
        fixture.consume(old, EntityDespawned{PresentEntityKind::Role, 101});
        fixture.world().ecs().destroy(old);
        fixture.world().ecs().flushDestroyed();
        fixture.present();
        const auto replacement = fixture.role(false);
        REQUIRE_EQ(old.index(), replacement.index());
        REQUIRE_NE(old.generation(), replacement.generation());
        fixture.presenter().setEntityPet(replacement, pet.id, pet.spineId);
        fixture.ready(replacement);
        ax::RefPtr<ax::Node> display = &fixture.node(replacement);
        auto* currentPet = &petNode(fixture.root(), pet);
        fixture.consume(old, EntityDespawned{PresentEntityKind::Role, 101});
        CHECK(visibleUnder(*display, fixture.root()));
        CHECK(&petNode(fixture.root(), pet) == currentPet);
        CHECK(hasRow(fixture.presenter(), replacement));
        CHECK_FALSE(hasRow(fixture.presenter(), old));
        // 同一句柄的实际 look 身份改变，旧的显式外观和宠物不能越过 reset。
        fixture.world().ecs().get<IdentityComponent>(replacement).configId = 102;
        const auto spine = AvatarPaths::resolveRoleSpine(102);
        REQUIRE(spine.valid);
        fixture.world().ecs().get<MotionStateComponent>(replacement).motionFile = AvatarPaths::motionFileFromSpine(spine.skeleton);
        fixture.next();
        fixture.ready(replacement);
        auto* changed = dynamic_cast<Avatar*>(&fixture.node(replacement));
        REQUIRE(changed);
        REQUIRE(changed->currentAppearanceReady());
        CHECK_FALSE(visibleUnder(*display, fixture.root()));
        const auto wing = SpineSkeletonCache::getInstance()->getOrCreate(16101);
        REQUIRE(wing);
        CHECK(matching(*changed, wing).empty());
        CHECK(matching(fixture.root(), SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId)).empty());
        rows(fixture.presenter(), [&](auto actual) {
            const auto found = std::find_if(actual.begin(), actual.end(), [&](const auto& row) { return row.entity == replacement; });
            REQUIRE(found != actual.end());
            CHECK_EQ(found->configId, 102);
        });
    }

    TEST_CASE("room release retains identity checked intent while full clear drops it")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto entity = fixture.role(false);
        const auto observer = addViewer(fixture.world());
        viewer(fixture.presenter(), observer);
        const auto& pet = petRow();
        fixture.presenter().setEntityPet(entity, pet.id, pet.spineId);
        fixture.ready(entity);
        // HP0 和 RoleDeath 只是事实，不能偷偷退休外观/宠物意图。
        fixture.world().ecs().get<HealthComponent>(entity).hp = Fixed{};
        fixture.consume(entity, RoleDeath{101});
        fixture.present();
        REQUIRE(petNode(fixture.root(), pet).isVisible());
        fixture.presenter().releaseMapNodes(true);
        CHECK_EQ(rowCount(fixture.presenter()), 0U);
        VisualPos offset;
        CHECK_FALSE(fixture.presenter().renderOffset(entity.value, 1.0f, &offset));
        fixture.presenter().setEntityLayer(fixture.root());
        fixture.ready(entity);
        auto* restored = dynamic_cast<Avatar*>(&fixture.node(entity));
        REQUIRE(restored);
        donors(*restored);
        REQUIRE(petNode(fixture.root(), pet).isVisible());
        fixture.presenter().clear();
        CHECK_EQ(rowCount(fixture.presenter()), 0U);
        fixture.presenter().setEntityLayer(fixture.root());
        viewer(fixture.presenter(), observer);
        fixture.ready(entity);
        auto* bare = dynamic_cast<Avatar*>(&fixture.node(entity));
        REQUIRE(bare);
        REQUIRE(bare->currentAppearanceReady());
        const auto wing = SpineSkeletonCache::getInstance()->getOrCreate(16101);
        REQUIRE(wing);
        CHECK(matching(*bare, wing).empty());
        CHECK(matching(fixture.root(), SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId)).empty());
        REQUIRE(fixture.presenter().setEntityAppearance(entity.value, fashion()));
        fixture.presenter().setEntityPet(entity, pet.id, pet.spineId);
        fixture.ready(entity);
        fixture.presenter().clearTownRemotePresentation(entity);
        CHECK_FALSE(hasRow(fixture.presenter(), entity));
        fixture.ready(entity);
        CHECK(matching(fixture.root(), SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId)).empty());
    }

    TEST_CASE("Town fade thresholds timers exemptions and default viewer stay unchanged")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        TownFixture town;
        auto& fixture = town.fixture();
        stealth(town.world(), town.subject(), true);
        viewer(fixture.presenter(), std::nullopt);
        town.overlap(0.10f);
        fixture.present(0.3f);
        alpha(town.node(), 255);
        town.overlap(0.151f, false);
        fixture.present(0.2f);
        alpha(town.node(), 255);
        town.overlap(0.149f, true);
        fixture.present(0.2f);
        alpha(town.node(), 255);
        town.overlap(0.151f, true);
        fixture.present(0.06f);
        alpha(town.node(), 153);
        fixture.present(0.06f);
        alpha(town.node(), 51);
        town.overlap(0.051f);
        fixture.present(0.3f);
        alpha(town.node(), 51);
        town.overlap(0.049f);
        fixture.present(0.149f);
        alpha(town.node(), 51);
        fixture.present(0.0011f);
        CHECK_GT(town.node().getOpacity(), 51);
        fixture.present(0.2189f);
        alpha(town.node(), 255);
        town.overlap(0.2f);
        fixture.present(0.12f);
        alpha(town.node(), 51);
        fixture.presenter().setTownImportantEntity(town.subject());
        fixture.present();
        alpha(town.node(), 255);
        fixture.presenter().setTownImportantEntity({});
        fixture.presenter().setFollowEntity(town.subject());
        fixture.present(0.2f);
        alpha(town.node(), 255);
        fixture.presenter().setFollowEntity({});
    }

    TEST_CASE("Town fade base and stealth compose once at endpoints and midpoint")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        TownFixture town;
        auto& fixture = town.fixture();
        const auto observer = addViewer(town.world());
        viewer(fixture.presenter(), observer);
        const auto& pet = petRow();
        fixture.presenter().setEntityPet(town.subject(), pet.id, pet.spineId);
        fixture.present();
        town.overlap(0.0f);
        fixture.present(0.4f);
        alpha(town.node(), 255);
        stealth(town.world(), town.subject(), true);
        fixture.present();
        alpha(town.node(), 77);
        CHECK_EQ(petNode(fixture.root(), pet).getOpacity(), 77);
        town.overlap(0.2f);
        fixture.present(0.06f);
        alpha(town.node(), 46);
        CHECK_EQ(petNode(fixture.root(), pet).getOpacity(), 77);
        // 去掉隐身暴露生产保存的真实 base153；不从已经合成的46反算。
        stealth(town.world(), town.subject(), false);
        fixture.present();
        alpha(town.node(), 153);
        stealth(town.world(), town.subject(), true);
        fixture.present();
        alpha(town.node(), 46);
        fixture.present(0.06f);
        alpha(town.node(), 15);
        CHECK_EQ(petNode(fixture.root(), pet).getOpacity(), 77);
        stealth(town.world(), town.subject(), false);
        fixture.present();
        alpha(town.node(), 51);
        CHECK_EQ(petNode(fixture.root(), pet).getOpacity(), 255);
        stealth(town.world(), town.subject(), true);
        fixture.presenter().setTownImportantEntity(town.subject());
        fixture.present();
        alpha(town.node(), 77);
    }

    TEST_CASE("overhead rows use a single corrected pose and canonical view facts")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto entity = fixture.role();
        const auto observer = addViewer(fixture.world());
        viewer(fixture.presenter(), observer);
        fixture.ready(entity);
        auto first = projected(fixture.world(), entity, observer);
        REQUIRE(first);
        REQUIRE(first->showOverheadHp);
        REQUIRE(first->vertexPos.y != Fixed{});
        const auto original = first->position;
        auto& transform = fixture.world().ecs().get<TransformComponent>(entity);
        transform.position = {original.x + Fixed::fromInt(80), Fixed::fromInt(12), original.z + Fixed::fromInt(20)};
        fixture.next();
        fixture.presenter().applyCorrection(entity, {16, 4, -6});
        fixture.present(0.0f, 0.25f);
        const auto current = projected(fixture.world(), entity, observer);
        REQUIRE(current);
        VisualPos offset;
        REQUIRE(fixture.presenter().renderOffset(entity.value, 0.25f, &offset));
        REQUIRE(std::abs(offset.x) > 1.0f);
        const ax::Vec2 expected(current->position.x.toFloatForRender() + offset.x + current->vertexPos.x.toFloatForRender(),
                                current->position.y.toFloatForRender() + offset.y + current->position.z.toFloatForRender() +
                                    offset.z + current->vertexPos.y.toFloatForRender());
        checkRow(fixture.presenter(), entity, current->configId, expected, current->hpRatio.toFloatForRender());
        const auto shown = fixture.node(entity, 0.25f).getPosition();
        CHECK_EQ(shown.x, doctest::Approx(expected.x - current->vertexPos.x.toFloatForRender()));
        CHECK_EQ(shown.y, doctest::Approx(expected.y - current->vertexPos.y.toFloatForRender()));
        transform.towardX = -1;
        fixture.present(0.0f, 0.25f);
        checkRow(fixture.presenter(), entity, current->configId, expected, current->hpRatio.toFloatForRender());
        fixture.world().ecs().get<HealthComponent>(entity).hp = Fixed::fromInt(25);
        fixture.present(0.0f, 0.25f);
        checkRow(fixture.presenter(), entity, current->configId, expected, 0.25f);
        // 非普通怪物的 canonical view 直接关闭 HP 行，不能由 renderer 自己猜 HP 规则。
        fixture.world().ecs().get<IdentityComponent>(entity).roleType = EntityRoleType::kHero;
        fixture.present();
        REQUIRE_FALSE(projected(fixture.world(), entity, observer)->showOverheadHp);
        CHECK_FALSE(hasRow(fixture.presenter(), entity));
        fixture.world().ecs().get<IdentityComponent>(entity).roleType = EntityRoleType::kMonsterMachine;
        fixture.present();
        CHECK(hasRow(fixture.presenter(), entity));
        // 再选一条实际 authored 偏移非零的行，排除把身体 Spine 偏移误加进 HP 锚点。
        const conf::battle::RoleDef* offsetRole = nullptr;
        for (const auto& def : conf::Config::instance().table<conf::battle::RoleDef>())
        {
            if (def.vertexPos.x == Fixed{} && def.vertexPos.y == Fixed{})
                continue;
            if (def.resSpineId <= 0 ||
                !AvatarPaths::resolveSpine(def.resSpineId).valid)
                continue;
            const auto data = SpineSkeletonCache::getInstance()->getOrCreate(def.resSpineId);
            if (data && data->findAnimation("stand").valid())
            {
                offsetRole = &def;
                break;
            }
        }
        REQUIRE_MESSAGE(offsetRole, "An authored stand-pose role with nonzero vertex offsets is required");
        const auto offsetEntity = fixture.role(true, 1400, offsetRole->id);
        fixture.ready(offsetEntity);
        const auto offsetView = projected(fixture.world(), offsetEntity, observer);
        REQUIRE(offsetView);
        const ax::Vec2 offsetAnchor(offsetView->position.x.toFloatForRender() + offsetView->vertexPos.x.toFloatForRender(),
                                    offsetView->position.y.toFloatForRender() + offsetView->position.z.toFloatForRender() +
                                        offsetView->vertexPos.y.toFloatForRender());
        checkRow(fixture.presenter(), offsetEntity, offsetRole->id, offsetAnchor, offsetView->hpRatio.toFloatForRender());
        fixture.world().ecs().get<TransformComponent>(offsetEntity).towardX = -1;
        fixture.present();
        checkRow(fixture.presenter(), offsetEntity, offsetRole->id, offsetAnchor, offsetView->hpRatio.toFloatForRender());
    }

    TEST_CASE("unresolved deferred failed missing and dead rows are absent")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto observer = addViewer(fixture.world());
        viewer(fixture.presenter(), observer);
        const auto first = fixture.role(false, 500);
        const auto second = fixture.role(false, 900);
        fixture.presenter().setTownRemotePresentation(first, {TownRemoteDetail::Full, true});
        fixture.presenter().setTownRemotePresentation(second, {TownRemoteDetail::Full, true});
        fixture.present();
        CHECK_FALSE(hasRow(fixture.presenter(), first));
        CHECK_FALSE(hasRow(fixture.presenter(), second));
        fixture.ready(first);
        fixture.ready(second);
        REQUIRE(hasRow(fixture.presenter(), first));
        REQUIRE(hasRow(fixture.presenter(), second));
        auto invalid = fashion();
        invalid.baseFashion[FashionPosition::kWing] = std::numeric_limits<int32_t>::max();
        REQUIRE(fixture.presenter().setEntityAppearance(first.value, invalid));
        CHECK_FALSE(hasRow(fixture.presenter(), first));
        fixture.present();
        auto* oldDisplay = dynamic_cast<Avatar*>(&fixture.node(first));
        REQUIRE(oldDisplay);
        CHECK_FALSE(oldDisplay->currentAppearanceReady());
        CHECK_FALSE(hasRow(fixture.presenter(), first));
        REQUIRE(fixture.presenter().setEntityAppearance(first.value, fashion()));
        fixture.ready(first);
        CHECK(hasRow(fixture.presenter(), first));
        fixture.world().ecs().get<HealthComponent>(first).dead = true;
        fixture.present();
        REQUIRE_FALSE(projected(fixture.world(), first, observer)->showOverheadHp);
        CHECK_FALSE(hasRow(fixture.presenter(), first));
        fixture.world().ecs().add(second, InactiveComponent{});
        fixture.present();
        CHECK_FALSE(hasRow(fixture.presenter(), second));
        fixture.world().ecs().remove<InactiveComponent>(second);
        fixture.world().ecs().remove<HealthComponent>(second);
        fixture.ready(second);
        CHECK_FALSE(hasRow(fixture.presenter(), second));
        fixture.world().ecs().destroy(first);
        fixture.world().ecs().destroy(second);
        fixture.world().ecs().flushDestroyed();
        fixture.present();
        CHECK_EQ(rowCount(fixture.presenter()), 0U);
    }

    TEST_CASE("accepted lifecycle retirement clears the current borrowed row set")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        Fixture fixture;
        const auto first = fixture.role(true, 500);
        const auto second = fixture.role(true, 900);
        const auto observer = addViewer(fixture.world());
        viewer(fixture.presenter(), observer);
        fixture.ready(first);
        fixture.ready(second);
        rows(fixture.presenter(), [&](auto borrowed) {
            REQUIRE_EQ(borrowed.size(), 2U);
            CHECK(borrowed.front().entity == first);
        });
        // 不保存旧 span 或元素引用跨过消费；生命周期处理后重新借用。
        fixture.consume(first, EntityDespawned{PresentEntityKind::Role, 101});
        rows(fixture.presenter(), [&](auto reacquired) {
            REQUIRE_EQ(reacquired.size(), 1U);
            CHECK(reacquired.front().entity == second);
        });
        fixture.consume(second, RoleDeath{101});
        CHECK(hasRow(fixture.presenter(), second));
        fixture.consume(second, EntityDespawned{PresentEntityKind::Role, 101});
        CHECK_EQ(rowCount(fixture.presenter()), 0U);
        // 两条真实 World 入口的事件窗口可由身体是否被退休观察；不增加 World 行 getter。
        WorldEntry entry = WorldEntry::Local;
        SUBCASE("World present accepted filtering") {}
        SUBCASE("World presentEvents accepted filtering") { entry = WorldEntry::CallerBatch; }
        WorldFixture world;
        const auto worldViewer = addViewer(world.world());
        viewer(world.presenter(), worldViewer);
        world.present(entry);
        REQUIRE(world.display());
        ax::RefPtr<ax::Node> retained = world.display();
        world.present(entry, {event(world.entity(), world.world().frame() + 1, 10,
                                    EntityDespawned{PresentEntityKind::Role, 101})});
        CHECK(visibleUnder(*retained, world.root()));
        world.present(entry, {event(world.entity(), world.world().frame(), 11,
                                    EntityDespawned{PresentEntityKind::Role, 101})});
        CHECK_FALSE(visibleUnder(*retained, world.root()));
    }

    TEST_CASE("both World entry paths preserve snapshots with explicit viewer")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        WorldEntry entry = WorldEntry::Local;
        SUBCASE("World present") {}
        SUBCASE("World presentEvents") { entry = WorldEntry::CallerBatch; }
        WorldFixture fixture;
        const auto entity = fixture.entity();
        const auto observer = addViewer(fixture.world(), EntityCamp::Enemy, 0);
        stealth(fixture.world(), entity, true);
        viewer(fixture.presenter(), view::playerEntity(fixture.world(), 0));
        fixture.present(entry);
        REQUIRE(fixture.display());
        alpha(*fixture.display(), 77);
        const auto before = facts(fixture.world());
        fixture.present(entry, {}, 0.125f);
        unchanged(fixture.world(), before);
        alpha(*fixture.display(), 77);
        ax::RefPtr<ax::Node> old = fixture.display();
        fixture.world().ecs().destroy(observer);
        fixture.world().ecs().flushDestroyed();
        const auto current = addViewer(fixture.world(), EntityCamp::OurFriend, 0);
        REQUIRE_EQ(current.index(), observer.index());
        REQUIRE_NE(current.generation(), observer.generation());
        viewer(fixture.presenter(), view::playerEntity(fixture.world(), 0));
        const auto replaced = facts(fixture.world());
        fixture.present(entry);
        unchanged(fixture.world(), replaced);
        CHECK_FALSE(visibleUnder(*old, fixture.root()));
        viewer(fixture.presenter(), std::nullopt);
        fixture.present(entry);
        REQUIRE(fixture.display());
        alpha(*fixture.display(), 255);
        // 真实准入夹具/P12 改变入口，之后空事件仍走同步；渲染本身不 tick。
        stealth(fixture.world(), entity, false);
        // 完整调度使用正式生成的可控角色槽位；前面的最小观察者只服务只读投影。
        fixture.world().ecs().singleton<PlayerSlots>().entities[0] = entity;
        fixture.world().ecs().get<IdentityComponent>(entity).roleType = EntityRoleType::kHero;
        // 只在传送段通过正式入口建立房间，保留准入助手对 enabled 与费用的验证。
        room::rules::enter(fixture.world(),
                           conf::Config::instance().get<conf::RoomConfig>(fixture.world().setup().roomId));
        test::admitTransferRequest(fixture.world(), 2010101);
        FrameInput input;
        input.frame = fixture.world().frame() + 1;
        fixture.world().tick(input);
        fixture.world().ecs().singleton<PresentationEvents>().events.clear();
        const auto entered = facts(fixture.world());
        fixture.present(entry);
        unchanged(fixture.world(), entered);
    }

    TEST_CASE("pool reuse and queued teardown retain safe material and alpha ownership")
    {
        REQUIRE_MESSAGE(kUnit1Capability, "Missing combined real viewer, typed const HP rows, and pet presentation capability");
        REQUIRE(ensureResources());
        int released = 0, capturesExecuted = 0;
        ax::AutoreleasePool pool;
        bool raw = true;
        SUBCASE("raw pool reuse") {}
        SUBCASE("current ready fashion graft capture teardown") { raw = false; }
        Fixture fixture;
        auto entity = fixture.role(raw);
        const auto observer = addViewer(fixture.world());
        viewer(fixture.presenter(), observer);
        fixture.ready(entity);
        auto* display = &fixture.node(entity);
        if (!raw)
        {
            auto* avatar = dynamic_cast<Avatar*>(display);
            REQUIRE(avatar);
            donors(*avatar);
        }
        auto& skeleton = body(*display);
        auto* originalMaterial = inner(skeleton).getProgramState();
        REQUIRE(originalMaterial);
        ax::RefPtr<ax::backend::ProgramState> original = originalMaterial;
        stealth(fixture.world(), entity, true);
        fixture.present();
        alpha(*display, 77);
        fixture.consume(entity, HitImpact{true});
        CHECK(inner(skeleton).getProgramState() != original.get());
        fixture.present(0.25f);
        CHECK(inner(skeleton).getProgramState() == original.get());
        alpha(*display, 77);
        auto* probe = new DrawProbe(capturesExecuted);
        REQUIRE(probe->init());
        inner(skeleton).addChild(probe);
        probe->release();
        outline(fixture.world(), entity);
        fixture.present();
        auto captures = canvases(fixture.root());
        REQUIRE_EQ(captures.size(), 1U);
        auto* canvas = captures.front();
        auto* renderer = ax::Director::getInstance()->getRenderer();
        renderer->render();
        pool.clear();
        REQUIRE_GT(capturesExecuted, 0);
        observe(*display, released);
        capturesExecuted = 0;
        fixture.present();
        REQUIRE(pool.contains(display));
        fixture.presenter().clear();
        CHECK_EQ(rowCount(fixture.presenter()), 0U);
        CHECK_EQ(released, 0);
        CHECK(display->getParent() == nullptr);
        CHECK(canvas->getParent() == nullptr);
        CHECK(inner(skeleton).getProgramState() == original.get());
        renderer->render();
        CHECK_GT(capturesExecuted, 0);
        pool.clear();
        CHECK_EQ(released, 1);
        // 独立池复用路径：每次创建/复用必须重新合成77/255并清除旧闪光材质。
        if (raw)
        {
            fixture.presenter().setEntityLayer(fixture.root());
            viewer(fixture.presenter(), observer);
            fixture.ready(entity);
            auto* pooled = &fixture.node(entity);
            auto* baseline = inner(body(*pooled)).getProgramState();
            fixture.consume(entity, HitImpact{true});
            fixture.consume(entity, EntityDespawned{PresentEntityKind::Role, 101});
            fixture.world().ecs().destroy(entity);
            fixture.world().ecs().flushDestroyed();
            fixture.present();
            entity = fixture.role(true);
            fixture.ready(entity);
            CHECK(&fixture.node(entity) == pooled);
            alpha(fixture.node(entity), 255);
            CHECK(inner(body(fixture.node(entity))).getProgramState() == baseline);
            stealth(fixture.world(), entity, true);
            fixture.present();
            alpha(fixture.node(entity), 77);
            viewer(fixture.presenter(), std::nullopt);
            fixture.present();
            alpha(fixture.node(entity), 255);
        }
    }
}

#endif  // RUNTIME_IN_AXMOL
