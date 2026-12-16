#include "doctest/doctest.h"
#include "mugen/sim/present/ResourcePlanQuery.h"
#include "mugen/sim/town/TownCommands.h"

#include "mugen/render/battle/WorldPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "FairyGUI.h"
#    include "AudioTestBackend.h"
#    include "mugen/avatar/AvatarAccessoryRules.h"
#    include "mugen/avatar/AvatarPaths.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/LayerLoader.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/render/LayerRuntimeLoader.h"
#    include "mugen/render/spine/SpineSkeletonCache.h"
#    include "mugen/sim/BattleBootstrap.h"
#    include "mugen/sim/motion/MapRegion.h"
#    include "mugen/sim/room/RoomRules.h"
#    include "mugen/sim/room/RoomSpawnRules.h"
#    include "mugen/sim/skill/LoadoutRules.h"
#    include "ui/battle/LocalPresentationBatch.h"
#    include "../TestsHeadless/support/AdmittedTransfer.h"

#    include <algorithm>
#    include <chrono>
#    include <memory>
#    include <string>
#    include <thread>
#    include <utility>
#    include <vector>

namespace
{
using namespace mugen;
using namespace mugen::sim;

// 控制台测试同样使用真实图形设备、配置与动作资源。
bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("WorldPresenterMapLifecycle", ax::Rect(0, 0, 1136, 640));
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

// 只遍历公开显示树，不读取 Presenter 的私有缓存。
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

// 地图根名来自资源；按世界直属视差节点及公开实体层识别唯一地图。
ax::ParallaxNode* mapNode(ax::Node& root)
{
    auto* world = root.getChildByName("world");
    REQUIRE(world);
    ax::ParallaxNode* map = nullptr;
    for (auto* child : world->getChildren())
    {
        auto* candidate = dynamic_cast<ax::ParallaxNode*>(child);
        if (candidate && LayerRuntimeLoader::findLayer(*candidate, "entity"))
        {
            REQUIRE(map == nullptr);
            map = candidate;
        }
    }
    REQUIRE(map);
    return map;
}

// 按真实节点计数，重复入口不能累积同名人口或公共层。
size_t countNamed(ax::Node& root, const std::string& name)
{
    size_t count = 0;
    for (auto* child : root.getChildren())
        count += (child->getName() == name ? 1U : 0U) + countNamed(*child, name);
    return count;
}

// 同层可能挂有其他角色的同名锚点；按所有者身体坐标选出本玩家的锚点。
ax::Node* findNamedAt(ax::Node& root, const std::string& name, const ax::Vec2& position)
{
    for (auto* child : root.getChildren())
    {
        if (child->getName() == name && child->getPosition().distance(position) < 0.01f)
            return child;
        if (auto* found = findNamedAt(*child, name, position))
            return found;
    }
    return nullptr;
}

// 身体查找与权威坐标读取分开，递归过程不重复查询世界。
Avatar* playerAvatarInTree(ax::Node& root, const ax::Vec2& position)
{
    for (auto* child : root.getChildren())
    {
        if (auto* avatar = dynamic_cast<Avatar*>(child); avatar && avatar->getPosition().distance(position) < 0.01f)
            return avatar;
        if (auto* found = playerAvatarInTree(*child, position))
            return found;
    }
    return nullptr;
}

// 从权威坐标和配置偏移识别玩家，不给生产节点添加测试身份。
Avatar* playerAvatar(ax::Node& root, const World& world, Entity entity)
{
    FixedVec3 position;
    REQUIRE(view::readEntityPosition(world, entity, position));
    const auto info = view::readEntityRoleInfo(world, entity);
    REQUIRE(info.valid);
    const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(info.roleId);
    const auto& transform = world.ecs().get<TransformComponent>(entity);
    const auto offset = [&](size_t index) {
        return index < role.spineRelativePosition.size() ? static_cast<float>(role.spineRelativePosition[index]) : 0.0f;
    };
    const ax::Vec2 expected(position.x.toFloatForRender() + transform.towardX * offset(0),
                            position.y.toFloatForRender() + position.z.toFloatForRender() + offset(1) +
                                (transform.vectorZ < Fixed{} ? -1.0f : 1.0f) * offset(2));
    return playerAvatarInTree(root, expected);
}

// 宠物使用真实共享骨架，避免根据未命名节点的插入顺序推断身份。
MgSkeletonAnimation* findSkeleton(ax::Node& root, const MgSkeletonData* data)
{
    for (auto* child : root.getChildren())
    {
        if (auto* skeleton = dynamic_cast<MgSkeletonAnimation*>(child); skeleton && skeleton->skeletonData() == data)
            return skeleton;
        if (auto* found = findSkeleton(*child, data))
            return found;
    }
    return nullptr;
}

// 传送门节点按实体权威坐标识别；不同传送门可共用同一份骨架资源。
MgSkeletonAnimation* portalNodeAt(ax::Node& root, const FixedVec3& position)
{
    const ax::Vec2 expected(position.x.toFloatForRender(),
                            (position.y + position.z).toFloatForRender());
    for (auto* child : root.getChildren())
    {
        if (auto* skeleton = dynamic_cast<MgSkeletonAnimation*>(child);
            skeleton && skeleton->getPosition().distance(expected) < 0.01f)
            return skeleton;
        if (auto* found = portalNodeAt(*child, position))
            return found;
    }
    return nullptr;
}

// 真实捕获画布由 AvatarVisualEffects 创建，而非测试替身。
void collectCanvases(ax::Node& root, std::vector<ax::RenderTexture*>& out)
{
    for (auto* child : root.getChildren())
    {
        if (auto* canvas = dynamic_cast<ax::RenderTexture*>(child))
            out.push_back(canvas);
        else
            collectCanvases(*child, out);
    }
}

// 飘字提供无私有访问的事件消费观测点。
size_t countNumber(ax::Node& overlay, int64_t value)
{
    size_t count = 0;
    for (auto* child : overlay.getChildren())
        if (auto* label = dynamic_cast<ax::Label*>(child); label && label->isVisible() &&
            label->getString() == std::to_string(value))
            ++count;
    return count;
}

// 按正式包的背景图帧识别血条，不读取 Presenter 的行缓存或私有条集。
size_t countHpBars(ax::Node& entityLayer)
{
    auto* package = fairygui::UIPackage::getByName("Screen_Battle");
    REQUIRE(package);
    auto* item = package->getItem("d0tdi");
    REQUIRE(item);
    REQUIRE(item->spriteFrame);
    size_t count = 0;
    for (auto* child : entityLayer.getChildren())
    {
        auto* sprite = dynamic_cast<ax::Sprite*>(child);
        if (!sprite)
            continue;
        auto* frame = sprite->getSpriteFrame();
        if (frame && frame->getTexture() == item->spriteFrame->getTexture() &&
            frame->getRectInPixels().equals(item->spriteFrame->getRectInPixels()))
            ++count;
    }
    return count;
}

// 析构记录不持有节点，必须在帧池排空后才断言真实释放顺序。
class ReleaseObserver final : public ax::Object
{
public:
    ReleaseObserver(std::vector<std::string>& releases, std::string name)
        : m_releases(releases), m_name(std::move(name))
    {}
    ~ReleaseObserver() override { m_releases.push_back(m_name); }

private:
    std::vector<std::string>& m_releases;  // 用例作用域覆盖所有被观察节点。
    std::string m_name;                   // 可独立核对的生命周期标签。
};

// userObject 只记录析构，不增加被观察节点的引用。
void observeRelease(ax::Node& node, std::vector<std::string>& releases, const std::string& name)
{
    auto* observer = new ReleaseObserver(releases, name);
    node.setUserObject(observer);
    observer->release();
}

// 缺少任一析构都不能误判为满足顺序。
void checkReleasedBefore(const std::vector<std::string>& releases, const char* first, const char* second)
{
    const auto left = std::find(releases.begin(), releases.end(), first);
    const auto right = std::find(releases.begin(), releases.end(), second);
    REQUIRE(left != releases.end());
    REQUIRE(right != releases.end());
    CHECK_LT(left - releases.begin(), right - releases.begin());
}

// 在真实 Avatar 子树里提交回调，证明捕获确实延迟到 Renderer 执行。
class CaptureProbe final : public ax::Node
{
public:
    explicit CaptureProbe(int& executed) : m_executed(executed) {}
    void draw(ax::Renderer* renderer, const ax::Mat4&, uint32_t) override
    {
        renderer->addCallbackCommand([this] { ++m_executed; });
    }

private:
    int& m_executed;  // 用例在帧池排空后仍保留计数。
};

// 正式装配只选择真实房间，关闭 AI 以隔离表现生命周期。
WorldSetup battleSetup(int32_t roleId = 101)
{
    WorldSetup setup;
    setup.roomId = 2010101;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(roleId);
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    return setup;
}

// 不改共享配置；关系只从 mapKey 的显式相等性选择。
const conf::RoomConfig& destinationRoom(bool sameKey)
{
    const auto& config = conf::Config::instance();
    const auto& initial = config.get<conf::RoomConfig>(battleSetup().roomId);
    const auto& rooms = config.table<conf::RoomConfig>();
    const auto found = std::find_if(rooms.begin(), rooms.end(), [&](const auto& row) {
        return row.id != initial.id && !row.mapKey.empty() && (row.mapKey == initial.mapKey) == sameKey;
    });
    REQUIRE(found != rooms.end());
    return *found;
}

// 使用生产出生入口与公开玩家槽位，不手工伪造可视组件。
World battleWorld(int32_t roleId = 101)
{
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, battleSetup(roleId)).empty());
    town::setTownEntityPosition(world, view::playerEntity(world, 0), {Fixed::fromInt(700), {}, Fixed::fromInt(210)});
    return world;
}

// 真正推进完整调度；换房入口身份只能由 P12 写入。
void tick(World& world)
{
    FrameInput input;
    input.frame = world.frame() + 1;
    world.tick(input);
}

// 夹具播种已准入 Transfer 门与匹配请求；入口帧仍由完整 P12 写入。
MapPresentationView transfer(World& world, int32_t roomId)
{
    const auto before = view::readMapPresentation(world);
    const auto& target = conf::Config::instance().get<conf::RoomConfig>(roomId);
    MapRegion targetRegion;
    targetRegion.mapKey = target.mapKey;
    REQUIRE_FALSE(target.mapKey.empty());
    REQUIRE(targetRegion.load(target.mapKey.ends_with(".layer") ? target.mapKey : "/mugen/map/" + target.mapKey + ".layer"));
    // 候选取自目标地图几何；真实玩家的完整队形仍由公开规则准入。
    std::vector<room::rules::PlayerRoomSpawn> spawns;
    std::string spawnError;
    const auto center = [](const MoveRange& range) {
        return FixedVec3{range.x + range.width / Fixed::fromInt(2), {},
                         range.y + range.height / Fixed::fromInt(2)};
    };
    const auto arrival = std::find_if(targetRegion.moveRanges.begin(), targetRegion.moveRanges.end(),
                                     [&](const MoveRange& range) {
        return room::rules::queryTransferPlayerSpawns(world, targetRegion, center(range), 1, spawns, spawnError);
    });
    INFO("Transfer fixture requires a walkable rectangle center that fits the current players: " << spawnError);
    REQUIRE(arrival != targetRegion.moveRanges.end());
    test::admitTransferRequest(world, roomId, center(*arrival), 1);
    tick(world);
    const auto entered = view::readMapPresentation(world);
    REQUIRE_EQ(entered.roomId, roomId);
    REQUIRE_EQ(entered.enteredFrame, world.frame());
    REQUIRE(entered != before);
    return entered;
}

// 选择已导入的宠物，不依赖主键数字隐含资源关系。
const conf::PetConfig& petConfig()
{
    const auto& pets = conf::Config::instance().table<conf::PetConfig>();
    const auto found = std::find_if(pets.begin(), pets.end(), [](const auto& pet) {
        return pet.spineId > 0 && AvatarPaths::resolveSpine(pet.spineId).valid;
    });
    REQUIRE(found != pets.end());
    return *found;
}

// 跟随角色显式使用对应职业基础外观，不依赖测试进程不存在的会话。
FashionAppearance baseFashionAppearance(int32_t roleId = 101)
{
    FashionAppearance look;
    look.roleId = roleId;
    return look;
}

// 幻影描述是公开、明确可观察的外观意图，不读取材质或私有时装缓存。
FashionAppearance appearance()
{
    auto look = baseFashionAppearance();
    look.equipFashion[FashionPosition::kPhantom] = 7300;
    return look;
}

// 手工事件只隔离表现路由；地图身份和帧号仍来自真实世界。
PresentationEvent numberEvent(Entity entity, uint64_t frame, uint64_t seq, int64_t value)
{
    PresentationEvent event;
    event.entity = entity;
    event.frame = frame;
    event.seq = seq;
    mugen::sim::HurtNumber number;
    number.value = value;
    number.hasContact = true;
    number.contact = {Fixed::fromInt(700), Fixed::fromInt(400)};
    event.payload = number;
    return event;
}

// 持续效果由真实片段及已合闩 Buff 实例恢复，诊断事件不再拥有画布。
void bindGhost(World& world, Entity entity)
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

std::vector<PresentationEvent> continuousEvents(World& world, Entity entity, uint64_t frame)
{
    bindGhost(world, entity);
    const auto& rows = conf::Config::instance().table<conf::battle::BuffDef>();
    const auto found = std::find_if(rows.begin(), rows.end(), [](const auto& def) {
        return std::any_of(def.persistent.begin(), def.persistent.end(), [](const auto& op) {
            return op.kind == conf::battle::BuffOpKind::Visual &&
                   op.visual == conf::battle::VisualKind::SuperArmorOutline;
        });
    });
    REQUIRE(found != rows.end());
    auto& buffs = world.ecs().get<BuffListComponent>(entity);
    buffs.instances.push_back(BuffInstance{.serial = buffs.nextSerial++, .id = found->id,
                                          .active = true, .latched = true});
    PresentationEvent ghost;
    ghost.entity = entity;
    ghost.frame = frame;
    ghost.payload = Ghost{Fixed::fromInt(-1)};
    auto armor = ghost;
    armor.payload = SuperArmorBorder{true};
    return {ghost, armor};
}

// 显示树必须活过 Presenter；析构前执行尚未提交完成的真实捕获命令。
class SceneFixture
{
public:
    SceneFixture() : m_presenter(std::make_unique<WorldPresenter>(m_root)) {}
    explicit SceneFixture(game::AudioManager& audio) : m_presenter(std::make_unique<WorldPresenter>(m_root, audio)) {}
    ~SceneFixture() { ax::Director::getInstance()->getRenderer()->render(); }
    ax::Node& root() { return m_root; }
    WorldPresenter& presenter() { return *m_presenter; }
    ax::Node& overlay()
    {
        auto* node = findNode(m_root, "overlay");
        REQUIRE(node);
        return *node;
    }
    void local(World& world)
    {
        complete(world, [&] { return m_presenter->present(world, 1.0f, 0.0f); });
    }
    void deliver(World& world, const std::vector<PresentationEvent>& events, float delta = 0.0f)
    {
        complete(world, [&] { return m_presenter->presentEvents(events, world, 1.0f, delta); });
    }
    void empty(World& world, float delta = 0.0f) { deliver(world, {}, delta); }
    void resync(World& world)
    {
        m_presenter->resetPortalDeniedPresentation();
        complete(world, [&] { return m_presenter->presentEvents({}, world, 1.0f, 0.0f); }, true);
    }
    // 显式销毁拥有者时仍让根树和待执行的捕获命令存活。
    void destroyPresenter() { m_presenter.reset(); }
    // 远端身体不阻塞入口发布；发布后只用新的空批次等待其装配。
    Avatar* settle(World& world, Entity player)
    {
        empty(world);
        return readyBody(world, player);
    }
    Avatar* readyBody(World& world, Entity player)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;)
        {
            auto* body = playerAvatar(m_root, world, player);
            if (body && body->isReady())
                return body;
            pump(deadline);
            empty(world);
        }
    }

private:
    // 旧树的捕获命令和帧池必须原样留给用例检查。
    static void pump(std::chrono::steady_clock::time_point deadline)
    {
        REQUIRE_MESSAGE(std::chrono::steady_clock::now() < deadline, "Presentation load deadline exceeded");
        ax::Director::getInstance()->getScheduler()->update(0.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    template <typename Attempt>
    void complete(World& world, Attempt attempt, bool reset = false)
    {
        const auto identity = view::readMapPresentation(world);
        const auto frame = world.frame();
        const auto previous = m_presenter->publishedIdentity();
        const auto revision = m_presenter->publishedRevision();
        const bool publish = reset || previous != identity || frame < m_lastFrame;
        INFO("room=" << identity.roomId << " frame=" << frame << " revision=" << revision);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;)
        {
            const auto status = attempt();
            REQUIRE(status != PresentationStatus::Failed);
            REQUIRE_EQ(world.frame(), frame);
            if (status == PresentationStatus::Presented)
                break;
            REQUIRE(status == PresentationStatus::Preparing);
            REQUIRE(m_presenter->publishedIdentity() == previous);
            REQUIRE_EQ(m_presenter->publishedRevision(), revision);
            pump(deadline);
        }
        REQUIRE(m_presenter->lastDelivery() == PresentationStatus::Presented);
        REQUIRE(m_presenter->publishedIdentity() == identity);
        REQUIRE_EQ(m_presenter->publishedRevision(), revision + (publish ? 1U : 0U));
        REQUIRE_FALSE(m_presenter->hasPending());
        m_lastFrame = frame;
    }

    uint64_t m_lastFrame = 0;                      // 同一入口内的时钟回退也必须重新发布。
    ax::Node m_root;                               // 独立显示树，不接管共享 Director 的场景。
    std::unique_ptr<WorldPresenter> m_presenter;    // 可在帧池排空前显式销毁节点拥有者。
};

// 用同一正式相机的新实例作参照，仅检验入口是否立即重置，而不复制相机数学。
void checkSnappedCamera(SceneFixture& scene, const World& world, Entity player)
{
    const auto entry = view::readMapPresentation(world);
    const auto path = entry.mapKey.ends_with(".layer") ? entry.mapKey : "/mugen/map/" + entry.mapKey + ".layer";
    const auto size = LayerLoader::load(path).size;
    FixedVec3 position;
    REQUIRE(view::readEntityPosition(world, player, position));
    auto camera = VirtualCamera::create();
    camera->setViewPortSize(ax::Director::getInstance()->getVisibleSize());
    camera->setRegion({static_cast<float>(size.x), static_cast<float>(size.y)});
    camera->setFocusPosition({position.x.toFloatForRender(), position.z.toFloatForRender()});
    camera->snapToFocus();
    auto* plane = findNode(scene.root(), "world");
    REQUIRE(plane);
    CHECK_EQ(plane->getPositionX(), doctest::Approx(camera->getViewPosition().x));
    CHECK_EQ(plane->getPositionY(), doctest::Approx(camera->getViewPosition().y));
    CHECK_EQ(plane->getScale(), doctest::Approx(1.0f));
}
}  // namespace

TEST_SUITE("WorldPresenter.MapLifecycle")
{
    TEST_CASE("map music starts only on commit and old world teardown preserves a newer owner")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        AudioTestBackend backend;
        game::AudioManager audio(backend);
        audio.playBGM("previous.mp3");
        const int previous = backend.nextId;
        World world;
        WorldSetup setup;
        setup.mode = WorldMode::Town;
        setup.roomId = 41;
        PlayerSetup playerSetup;
        playerSetup.slot = 0;
        playerSetup.roleId = 101;
        playerSetup.level = 1;
        setup.players.push_back(playerSetup);
        REQUIRE(world.init(setup));
        const auto player = town::spawnTownRole(world, 101, 1, {Fixed::fromInt(700), {}, Fixed::fromInt(210)}, 1, 0);
        const auto& town = conf::Config::instance().get<conf::TownConfig>(41);
        const auto metadata = LayerLoader::load(town.mapKey.ends_with(".layer") ? town.mapKey :
                                                "/mugen/map/" + town.mapKey + ".layer");
        REQUIRE(metadata.status == LayerLoadStatus::Success);
        REQUIRE_GT(metadata.soundId, 0);
        SceneFixture first(audio);
        first.presenter().loadMap(town.mapKey);
        CHECK_EQ(backend.starts, 1);
        CHECK(backend.playing.contains(previous));
        first.presenter().setFollowEntity(player);
        REQUIRE(first.presenter().setEntityAppearance(player, baseFashionAppearance()));
        first.empty(world);
        CHECK_EQ(backend.starts, 2);
        const int music = backend.nextId;
        CHECK_FALSE(backend.playing.contains(previous));
        const auto& sound = conf::Config::instance().get<conf::ResSoundConfig>(metadata.soundId);
        CHECK_EQ(backend.playing.at(music).path, sound.fileName);
        CHECK_EQ(backend.playing.at(music).volume, sound.volume.toFloatForRender());
        first.empty(world);
        CHECK_EQ(backend.starts, 2);

        // 失败候选既不能接管音乐，也不能清除已发布地图的所有权。
        auto& region = world.ecs().singleton<MapRegion>();
        const auto goodKey = region.mapKey;
        region.mapKey = "/missing-audio-map.layer";
        CHECK(first.presenter().presentEvents({}, world, 1.0f, 0.0f) == PresentationStatus::Failed);
        CHECK_EQ(backend.starts, 2);
        CHECK(backend.playing.contains(music));
        region.mapKey = goodKey;
        first.empty(world);

        SceneFixture second(audio);
        second.presenter().loadMap(town.mapKey);
        CHECK_EQ(backend.starts, 2);
        second.presenter().setFollowEntity(player);
        REQUIRE(second.presenter().setEntityAppearance(player, baseFashionAppearance()));
        second.empty(world);
        CHECK_EQ(backend.starts, 2);
        first.destroyPresenter();
        CHECK(backend.playing.contains(music));
        second.destroyPresenter();
        CHECK(backend.playing.empty());
    }

    TEST_CASE("initial matching preload adopts prewarm pet and appearance intents and rebuilds town NPCs")
    {
        REQUIRE(ensureResources());
        std::vector<std::string> releases;
        ax::AutoreleasePool pool;
        World world;
        WorldSetup setup;
        setup.mode = WorldMode::Town;
        setup.roomId = 41;
        PlayerSetup playerSetup;
        playerSetup.slot         = 0;
        playerSetup.roleId       = 101;
        playerSetup.level        = 1;
        playerSetup.clickRunMode = ClickRunMode::Run;
        setup.players.push_back(playerSetup);
        REQUIRE(world.init(setup));
        const auto player = town::spawnTownRole(world, 101, 1, {Fixed::fromInt(700), {}, Fixed::fromInt(210)}, 1, 0);
        REQUIRE_EQ(view::readMapPresentation(world).enteredFrame, 0U);
        SceneFixture scene;
        const auto& town = conf::Config::instance().get<conf::TownConfig>(41);
        scene.presenter().loadMap(town.mapKey);
        scene.presenter().setFollowEntity(player);
        REQUIRE(scene.presenter().setEntityAppearance(player, appearance()));
        REQUIRE(scene.presenter().setupTownNpcs(town.id));
        auto* npc = findNode(scene.root(), fmt::format("town_npc_{}", town.npcSlots.front()));
        REQUIRE(npc);
        observeRelease(*npc, releases, "npc");
        observeRelease(*npc->getParent(), releases, "tier");
        const auto preloadTargets = scene.presenter().townNpcTargets();
        REQUIRE_EQ(preloadTargets.size(), town.npcSlots.size());
        REQUIRE_FALSE(preloadTargets.empty());
        const auto epoch = scene.presenter().textEpoch();
        auto* map = mapNode(scene.root());
        REQUIRE(map);
        const auto& pet = petConfig();
        auto petData = SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId);
        REQUIRE(petData);
        scene.presenter().setPet(pet.id);
        // 预载阶段还没有合格的跟随身体，只登记宠物意图。
        REQUIRE(findSkeleton(scene.root(), petData.get()) == nullptr);

        const auto effects = present::collectBattleEffectIds(battleSetup());
        const auto effect = std::find_if(effects.begin(), effects.end(), [](int32_t id) {
            return conf::Config::instance().get<conf::battle::EffectDef>(id).preloadCount > 0;
        });
        REQUIRE(effect != effects.end());
        const auto& effectDef = conf::Config::instance().get<conf::battle::EffectDef>(*effect);
        auto effectData = SpineSkeletonCache::getInstance()->getOrCreate(effectDef.resSpineId);
        REQUIRE(effectData);
        const auto beforePrewarm = effectData.use_count();
        scene.presenter().prewarmEffects(battleSetup());
        pool.clear();
        const auto prewarmed = effectData.use_count();
        REQUIRE_GT(prewarmed, beforePrewarm);
        const auto hash = world.hash();
        SUBCASE("local entry") { scene.local(world); }
        SUBCASE("empty network entry") { scene.empty(world); }
        CHECK_EQ(scene.presenter().textEpoch(), epoch + 1);
        auto* body = scene.readyBody(world, player);
        REQUIRE(body->phantomDesc().has_value());
        CHECK_EQ(body->phantomDesc()->resourceId, 17101);
        pool.clear();
        CHECK(mapNode(scene.root()) == map);
        checkReleasedBefore(releases, "npc", "tier");
        CHECK_EQ(scene.presenter().townNpcTargets().size(), town.npcSlots.size());
        for (const auto& target : preloadTargets)
        {
            CHECK(target.handle.occurrence.expired());
            CHECK_FALSE(scene.presenter().queryTownNpc(target.handle).has_value());
            CHECK_EQ(countNamed(scene.root(), fmt::format("town_npc_{}", target.handle.placementSlot)), 1U);
        }
        auto* petNode = findSkeleton(scene.root(), petData.get());
        REQUIRE(petNode);
        observeRelease(*petNode, releases, "pet");
        scene.empty(world);
        CHECK(findSkeleton(scene.root(), petData.get()) == petNode);
        CHECK(std::find(releases.begin(), releases.end(), "pet") == releases.end());
        CHECK_GE(effectData.use_count(), prewarmed);
        CHECK(scene.presenter().presentationReady());
        CHECK_EQ(world.hash(), hash);
    }

    TEST_CASE("first late same-key snapshot discards room-owned preload on either presentation entry")
    {
        REQUIRE(ensureResources());
        World authority = battleWorld();
        transfer(authority, authority.setup().roomId);
        ByteBuffer snapshot;
        authority.serialize(snapshot);
        World world;
        snapshot.resetPosition();
        REQUIRE(world.deserialize(snapshot));
        REQUIRE_GT(view::readMapPresentation(world).enteredFrame, 0U);
        std::vector<std::string> releases;
        ax::AutoreleasePool pool;
        SceneFixture scene;
        scene.presenter().loadMap(view::readMapPresentation(world).mapKey);
        const auto player = view::playerEntity(world, 0);
        scene.presenter().setFollowEntity(player);
        REQUIRE(scene.presenter().setEntityAppearance(player, baseFashionAppearance()));
        REQUIRE(scene.presenter().setupTownNpcs(41));
        const auto& town = conf::Config::instance().get<conf::TownConfig>(41);
        auto* npc = findNode(scene.root(), fmt::format("town_npc_{}", town.npcSlots.front()));
        REQUIRE(npc);
        observeRelease(*npc, releases, "npc");
        auto* tier = npc->getParent();
        observeRelease(*tier, releases, "tier");
        auto* map = mapNode(scene.root());
        pool.clear();
        SUBCASE("local entry") { scene.local(world); }
        SUBCASE("empty network entry") { scene.empty(world); }
        checkReleasedBefore(releases, "npc", "tier");
        CHECK(mapNode(scene.root()) == map);
        CHECK(findNode(scene.root(), fmt::format("town_npc_{}", town.npcSlots.front())) == nullptr);
        scene.settle(world, player);
        CHECK_EQ(countNamed(scene.root(), "ground_shadow_1"), 1U);
        CHECK_EQ(countNamed(scene.root(), "phantom_ground"), 1U);
    }

    TEST_CASE("P12 entries release buffs pets and tiers while pending captures finish on the old subtree")
    {
        REQUIRE(ensureResources());
        World world = battleWorld();
        int32_t destination = world.setup().roomId;
        SUBCASE("self entry") {}
        SUBCASE("same-key other room") { destination = destinationRoom(true).id; }
        SUBCASE("different-key room") { destination = destinationRoom(false).id; }
        const auto player = view::playerEntity(world, 0);
        world.ecs().get<BuffListComponent>(player).instances = {BuffInstance{.serial = 11, .id = 58, .active = true}};
        std::vector<std::string> releases;
        int capturesExecuted = 0;
        ax::AutoreleasePool pool;
        SceneFixture scene;
        scene.presenter().setFollowEntity(player);
        REQUIRE(scene.presenter().setEntityAppearance(player, baseFashionAppearance()));
        auto* body = scene.settle(world, player);
        MgSkeletonAnimation* skeleton = nullptr;
        for (auto* child : body->getChildren())
            if (auto* candidate = dynamic_cast<MgSkeletonAnimation*>(child);
                candidate && child->getLocalZOrder() == AvatarAccessoryRules::kBodyZOrder)
            {
                REQUIRE(skeleton == nullptr);
                skeleton = candidate;
            }
        REQUIRE(skeleton);
        auto* probe = new CaptureProbe(capturesExecuted);
        REQUIRE(probe->init());
        skeleton->addChild(probe);
        probe->release();
        // Buff 锚点按玩家身体坐标识别；同层首个同名锚点可能属于其他角色。
        auto* front = findNamedAt(*body->getParent(), "buff_front", body->getPosition());
        auto* back = findNamedAt(*body->getParent(), "buff_back", body->getPosition());
        REQUIRE(front);
        REQUIRE(back);
        REQUIRE_EQ(front->getChildrenCount(), 1U);
        auto* buff = front->getChildren().at(0);
        auto* oldTier = body->getParent();
        auto* oldMap = mapNode(scene.root());
        REQUIRE(oldMap);
        observeRelease(*buff, releases, "buff");
        observeRelease(*front, releases, "front");
        observeRelease(*back, releases, "back");
        observeRelease(*body, releases, "body");
        observeRelease(*oldTier, releases, "bodyTier");
        observeRelease(*oldMap, releases, "map");
        const auto& pet = petConfig();
        auto petData = SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId);
        scene.presenter().setPet(pet.id);
        auto* oldPet = findSkeleton(scene.root(), petData.get());
        REQUIRE(oldPet);
        observeRelease(*oldPet, releases, "pet");
        const char* petTierName = oldPet->getParent() == oldTier ? "bodyTier" : "petTier";
        if (oldPet->getParent() != oldTier)
            observeRelease(*oldPet->getParent(), releases, petTierName);
        scene.deliver(world, continuousEvents(world, player, world.frame()));
        scene.empty(world);
        auto* renderer = ax::Director::getInstance()->getRenderer();
        renderer->render();
        pool.clear();
        REQUIRE_GE(capturesExecuted, 2);
        REQUIRE_EQ(body->getReferenceCount(), 1U);
        capturesExecuted = 0;
        scene.empty(world);
        std::vector<ax::RenderTexture*> canvases;
        collectCanvases(scene.root(), canvases);
        const auto pending = std::find_if(canvases.begin(), canvases.end(), [&](auto* canvas) { return pool.contains(canvas); });
        REQUIRE(pending != canvases.end());
        auto* pendingCanvas = *pending;
        observeRelease(*pendingCanvas, releases, "capture");
        REQUIRE(pool.contains(body));
        REQUIRE_EQ(capturesExecuted, 0);
        const auto oldEntry = view::readMapPresentation(world);
        const auto entered = transfer(world, destination);
        bindGhost(world, player);
        const auto hash = world.hash();
        scene.empty(world);
        REQUIRE_EQ(capturesExecuted, 0);
        checkReleasedBefore(releases, "buff", "front");
        checkReleasedBefore(releases, "front", "bodyTier");
        checkReleasedBefore(releases, "back", "bodyTier");
        checkReleasedBefore(releases, "pet", petTierName);
        if (entered.mapKey != oldEntry.mapKey)
        {
            checkReleasedBefore(releases, "bodyTier", "map");
            checkReleasedBefore(releases, petTierName, "map");
        }
        else
        {
            CHECK(mapNode(scene.root()) == oldMap);
            CHECK(std::find(releases.begin(), releases.end(), "map") == releases.end());
        }
        const bool captureAlive = std::find(releases.begin(), releases.end(), "capture") == releases.end();
        const bool bodyAlive = std::find(releases.begin(), releases.end(), "body") == releases.end();
        CHECK(captureAlive);
        CHECK(bodyAlive);
        if (captureAlive && bodyAlive)
        {
            CHECK(body->getParent() == nullptr);
            CHECK(pendingCanvas->getParent() == nullptr);
            renderer->render();
            CHECK_GT(capturesExecuted, 0);
        }
        else
            renderer->clean();
        pool.clear();
        CHECK_EQ(std::count(releases.begin(), releases.end(), "capture"), 1);
        CHECK_EQ(std::count(releases.begin(), releases.end(), "body"), 1);
        auto* restored = scene.settle(world, player);
        REQUIRE(restored->isReady());
        // 同一实体跨前进入口保留采样相位，等待下一次正式采样而不人为重启计时器。
        scene.empty(world, 0.121f);
        std::vector<ax::RenderTexture*> restoredCanvases;
        collectCanvases(scene.root(), restoredCanvases);
        // Ghost 与描边均从新入口的当前权威事实恢复。
        CHECK_GE(restoredCanvases.size(), 2U);
        CHECK_EQ(countNamed(scene.root(), "tier_2"), 1U);
        CHECK_EQ(countNamed(scene.root(), "ground_shadow_1"), 1U);
        scene.presenter().setPet(0);
        CHECK(findSkeleton(scene.root(), petData.get()) == nullptr);
        scene.presenter().setPet(pet.id);
        scene.empty(world);
        renderer->render();
        pool.clear();
        auto* finalPet = findSkeleton(scene.root(), petData.get());
        REQUIRE(finalPet);
        CHECK_EQ(world.hash(), hash);
        auto* finalTier = finalPet->getParent();
        observeRelease(*finalPet, releases, "finalPet");
        observeRelease(*finalTier, releases, "finalTier");
        // 再次释放整个 Presenter，不能让跟随器析构访问上一入口已释放的 tier。
        scene.empty(world);
        scene.destroyPresenter();
        checkReleasedBefore(releases, "finalPet", "finalTier");
        renderer->render();
        pool.clear();
    }

    TEST_CASE("room reset keeps hidden policy appearance and pet intent but rejects a reused look identity")
    {
        REQUIRE(ensureResources());
        // 两个真实玩家槽位分离跟随角色与身份复用目标，均由正式出生入口创建。
        const auto identityWorld = [](int32_t roleId) {
            auto setup = battleSetup();
            auto remote = loadout::defaultSetup(roleId);
            remote.slot = 1;
            remote.camp = setup.players.front().camp;
            setup.players.push_back(remote);
            World world;
            REQUIRE_EQ(bootstrapBattle(world, setup).size(), 2U);
            town::setTownEntityPosition(world, view::playerEntity(world, 0),
                                        {Fixed::fromInt(700), {}, Fixed::fromInt(210)});
            town::setTownEntityPosition(world, view::playerEntity(world, 1),
                                        {Fixed::fromInt(900), {}, Fixed::fromInt(210)});
            return world;
        };
        World world = identityWorld(101);
        const auto followed = view::playerEntity(world, 0);
        const auto player = view::playerEntity(world, 1);
        REQUIRE(followed != player);
        ax::AutoreleasePool pool;
        SceneFixture scene;
        scene.presenter().setFollowEntity(followed);
        REQUIRE(scene.presenter().setEntityAppearance(followed, baseFashionAppearance()));
        scene.presenter().setTownRemotePresentation(player, {TownRemoteDetail::Full, true});
        REQUIRE(scene.presenter().setEntityAppearance(player, appearance()));
        const auto& pet = petConfig();
        auto petData = SpineSkeletonCache::getInstance()->getOrCreate(pet.spineId);
        scene.presenter().setEntityPet(player, pet.id);
        auto* original = scene.settle(world, player);
        REQUIRE(original->phantomDesc().has_value());
        scene.presenter().setTownRemotePresentation(player, {TownRemoteDetail::Hidden, false});
        pool.clear();
        transfer(world, world.setup().roomId);
        // P12 按入口建立队形；公开定位让远端身体查找保持唯一。
        town::setTownEntityPosition(world, player, {Fixed::fromInt(1400), {}, Fixed::fromInt(300)});
        scene.empty(world);
        CHECK(playerAvatar(scene.root(), world, player) == nullptr);
        CHECK(findSkeleton(scene.root(), petData.get()) == nullptr);
        scene.presenter().setTownRemotePresentation(player, {TownRemoteDetail::Full, true});
        auto* restored = scene.settle(world, player);
        REQUIRE(restored->phantomDesc().has_value());
        CHECK_EQ(restored->phantomDesc()->resourceId, 17101);
        CHECK(findSkeleton(scene.root(), petData.get()) != nullptr);

        // 新快照从真实的另一职业出生和换房产生，句柄相同但配置身份不同。
        World replacement = identityWorld(102);
        REQUIRE(view::playerEntity(replacement, 0) == followed);
        REQUIRE(view::playerEntity(replacement, 1) == player);
        transfer(replacement, replacement.setup().roomId);
        transfer(replacement, replacement.setup().roomId);
        town::setTownEntityPosition(replacement, player, {Fixed::fromInt(1400), {}, Fixed::fromInt(300)});
        ByteBuffer snapshot;
        replacement.serialize(snapshot);
        snapshot.resetPosition();
        REQUIRE(world.deserialize(snapshot));
        restored = scene.settle(world, player);
        CHECK_FALSE(restored->phantomDesc().has_value());
        CHECK(findSkeleton(scene.root(), petData.get()) == nullptr);
        CHECK_EQ(view::readEntityRoleInfo(world, player).roleId, 102);
    }

    TEST_CASE("same-key entry snaps camera cancels old shake and preserves the overlay debug owner")
    {
        REQUIRE(ensureResources());
        World world = battleWorld();
        const auto player = view::playerEntity(world, 0);
        ax::AutoreleasePool pool;
        SceneFixture scene;
        scene.presenter().setFollowEntity(player);
        REQUIRE(scene.presenter().setEntityAppearance(player, baseFashionAppearance()));
        scene.settle(world, player);
        auto* overlay = &scene.overlay();
        auto* debug = &scene.presenter().debugDraw();
        scene.presenter().debugDraw().setEnabled(true);
        ax::DrawNode* drawing = nullptr;
        for (auto* child : overlay->getChildren())
            if (auto* node = dynamic_cast<ax::DrawNode*>(child))
                drawing = node;
        REQUIRE(drawing);
        auto* plane = findNode(scene.root(), "world");
        REQUIRE(plane);
        const ax::Vec2 beforeShake = plane->getPosition();
        const auto& cameras = conf::Config::instance().table<conf::CameraConfig>();
        const auto camera = std::find_if(cameras.begin(), cameras.end(), [](const auto& row) {
            return row.amplitudeX > 0 && row.duration > 0 && row.times > 0 && row.modifier == "i";
        });
        REQUIRE(camera != cameras.end());
        PresentationEvent shake;
        shake.frame = world.frame();
        shake.payload = CameraShake{{}, {}, camera->id};
        // 增长曲线从零开始；先推进到首个周期的八分之一，再采样非零位移。
        const float shakeStep = static_cast<float>(camera->duration) / (8.0f * camera->times * 1000.0f);
        scene.deliver(world, {shake}, shakeStep);
        scene.empty(world);
        const ax::Vec2 shaken = plane->getPosition();
        CHECK(shaken != beforeShake);
        transfer(world, world.setup().roomId);
        scene.empty(world, 1.0f / 60.0f);
        checkSnappedCamera(scene, world, player);
        CHECK(plane->getPosition() != shaken);
        const ax::Vec2 snapped = plane->getPosition();
        scene.empty(world, 1.0f / 60.0f);
        CHECK(plane->getPosition() == snapped);
        CHECK(&scene.overlay() == overlay);
        CHECK(&scene.presenter().debugDraw() == debug);
        CHECK(debug->enabled());
        CHECK(drawing->getParent() == overlay);
        CHECK(drawing->isVisible());
    }

    TEST_CASE("local catch up batches deliver every tick number once through presentEvents")
    {
        int tickCount = 1;
        SUBCASE("one tick") { tickCount = 1; }
        SUBCASE("two ticks") { tickCount = 2; }
        SUBCASE("four ticks") { tickCount = 4; }

        REQUIRE(ensureResources());
        World world = battleWorld();
        const auto player = view::playerEntity(world, 0);
        REQUIRE(view::readEntityRoleInfo(world, player).valid);
        ax::AutoreleasePool pool;
        SceneFixture scene;
        scene.presenter().setFollowEntity(player);
        REQUIRE(scene.presenter().setEntityAppearance(player, baseFashionAppearance()));
        scene.settle(world, player);
        REQUIRE_EQ(world.frame(), 0U);

        gameui::LocalPresentationBatch batch;
        batch.collect(world);
        // 各 tick 用不同数值，使最后一 tick 无法掩盖早 tick 的事件丢失。
        constexpr int64_t damageByTick[] = {9101, 9202, 9303, 9404};
        for (int i = 0; i < tickCount; ++i)
        {
            HitEvent hit;
            hit.target = player;
            hit.result = HitResult::Hit;
            hit.damage = Fixed::fromInt(damageByTick[i]);
            hit.contact = {Fixed::fromInt(700), Fixed::fromInt(190), Fixed::fromInt(210)};
            world.ecs().singleton<EventQueue<HitEvent>>().push(hit);
            tick(world);
            const auto& current = view::worldEvents(world);
            REQUIRE(std::any_of(current.begin(), current.end(), [&](const auto& event) {
                const auto* number = std::get_if<mugen::sim::HurtNumber>(&event.payload);
                return event.frame == world.frame() && event.entity == player && number &&
                       number->value == damageByTick[i];
            }));
            batch.collect(world);
            CHECK_EQ(countNumber(scene.overlay(), damageByTick[i]), 0U);
        }

        scene.deliver(world, batch.events());
        for (int i = 0; i < tickCount; ++i)
            CHECK_EQ(countNumber(scene.overlay(), damageByTick[i]), 1U);
        batch.clear();
        REQUIRE(batch.events().empty());

        // 零 delta 保持已显示实例存活；零 tick 的空批次不得重复增加实例。
        for (int render = 0; render < 3; ++render)
        {
            scene.deliver(world, batch.events());
            CHECK_EQ(world.frame(), static_cast<uint64_t>(tickCount));
            for (int i = 0; i < tickCount; ++i)
                CHECK_EQ(countNumber(scene.overlay(), damageByTick[i]), 1U);
        }
    }

    TEST_CASE("mixed batches obey entry frame windows while only the local path owns a sequence cursor")
    {
        REQUIRE(ensureResources());
        World world = battleWorld();
        const auto player = view::playerEntity(world, 0);
        ax::AutoreleasePool pool;
        SceneFixture scene;
        scene.presenter().setFollowEntity(player);
        REQUIRE(scene.presenter().setEntityAppearance(player, baseFashionAppearance()));
        auto& events = world.ecs().singleton<PresentationEvents>().events;
        events = {numberEvent(player, 0, 0, 8100), numberEvent(player, 1, 1, 8101)};
        scene.local(world);
        CHECK_EQ(countNumber(scene.overlay(), 8100), 1U);
        CHECK_EQ(countNumber(scene.overlay(), 8101), 0U);
        tick(world);
        events = {numberEvent(player, 1, 1, 8102), numberEvent(player, 1, 2, 8103)};
        scene.local(world);
        CHECK_EQ(countNumber(scene.overlay(), 8102), 0U);
        CHECK_EQ(countNumber(scene.overlay(), 8103), 1U);
        const auto entry = transfer(world, world.setup().roomId);
        tick(world);
        tick(world);
        const auto now = world.frame();
        events = {numberEvent(player, entry.enteredFrame - 1, 10, 8200),
                  numberEvent(player, entry.enteredFrame, 11, 8201),
                  numberEvent(player, entry.enteredFrame + 1, 12, 8202),
                  numberEvent(player, now, 13, 8203), numberEvent(player, now + 1, 14, 8204)};
        scene.local(world);
        CHECK_EQ(countNumber(scene.overlay(), 8100), 0U);
        CHECK_EQ(countNumber(scene.overlay(), 8200), 0U);
        CHECK_EQ(countNumber(scene.overlay(), 8201), 0U);
        CHECK_EQ(countNumber(scene.overlay(), 8202), 1U);
        CHECK_EQ(countNumber(scene.overlay(), 8203), 1U);
        CHECK_EQ(countNumber(scene.overlay(), 8204), 0U);
        scene.local(world);
        CHECK_EQ(countNumber(scene.overlay(), 8202), 1U);
        tick(world);
        events = {numberEvent(player, world.frame(), 14, 8205), numberEvent(player, world.frame(), 15, 8206)};
        scene.local(world);
        CHECK_EQ(countNumber(scene.overlay(), 8205), 0U);
        CHECK_EQ(countNumber(scene.overlay(), 8206), 1U);

        // 会话负责联机稳定键去重；Presenter 不得再次以 seq 排除合法回滚批次。
        scene.deliver(world, {numberEvent(player, entry.enteredFrame, 90, 8300),
                              numberEvent(player, world.frame() + 1, 91, 8301),
                              numberEvent(player, entry.enteredFrame + 1, 0, 8302),
                              numberEvent(player, world.frame(), 0, 8303),
                              numberEvent(player, world.frame(), 0, 8304)});
        CHECK_EQ(countNumber(scene.overlay(), 8300), 0U);
        CHECK_EQ(countNumber(scene.overlay(), 8301), 0U);
        CHECK_EQ(countNumber(scene.overlay(), 8302), 1U);
        CHECK_EQ(countNumber(scene.overlay(), 8303), 1U);
        CHECK_EQ(countNumber(scene.overlay(), 8304), 1U);
        scene.settle(world, player);
    }

    TEST_CASE("both entry paths reconcile HP after accepted retirement without changing world hash")
    {
        bool liveWorld = true;
        SUBCASE("live world sequence") {}
        SUBCASE("delivered batch") { liveWorld = false; }
        REQUIRE(ensureResources());
        World world = battleWorld();
        const auto player = view::playerEntity(world, 0);
        // 隔离生命条准入事实；沿用正式出生的角色及其健康与显示资源。
        world.ecs().get<IdentityComponent>(player).roleType = EntityRoleType::kMonster;
        ax::AutoreleasePool pool;
        SceneFixture scene;
        scene.presenter().setFollowEntity(player);
        REQUIRE(scene.presenter().setEntityAppearance(player, baseFashionAppearance()));
        scene.settle(world, player);
        auto* layer = LayerRuntimeLoader::findLayer(*mapNode(scene.root()), "entity");
        REQUIRE(layer);
        const auto before = countHpBars(*layer);
        REQUIRE_GT(before, 0U);

        std::vector<VisualEntityView> visuals;
        view::collectVisualEntities(world, visuals);
        std::vector<PresentationEvent> batch;
        for (const auto& visual : visuals)
            if (visual.showOverheadHp)
                batch.push_back({world.frame() + 1, visual.entity, 0, batch.size(),
                                 EntityDespawned{PresentEntityKind::Role, visual.configId}});
        REQUIRE_EQ(batch.size(), before);
        auto present = [&] {
            if (liveWorld)
                world.ecs().singleton<PresentationEvents>().events = batch;
            const auto hash = world.hash();
            if (liveWorld)
                scene.local(world);
            else
                scene.deliver(world, batch);
            CHECK_EQ(world.hash(), hash);
        };
        present();
        CHECK_EQ(countHpBars(*layer), before);
        // 未来帧丢弃也会推进世界队列游标，因此重新交付必须使用更大的序号。
        for (auto& event : batch)
        {
            event.frame = world.frame();
            event.seq += batch.size();
        }
        present();
        CHECK_EQ(countHpBars(*layer), 0U);
    }

    TEST_CASE("accepted text waits without a HUD and drains once in order on both entry paths")
    {
        REQUIRE(ensureResources());
        World world = battleWorld();
        const auto player = view::playerEntity(world, 0);
        ax::AutoreleasePool pool;
        SceneFixture scene;
        scene.presenter().setFollowEntity(player);
        REQUIRE(scene.presenter().setEntityAppearance(player, baseFashionAppearance()));
        scene.presenter().loadMap(view::readMapPresentation(world).mapKey);
        const auto epoch = scene.presenter().textEpoch();
        bool localPath = true;
        SUBCASE("local sequence cursor") {}
        SUBCASE("caller owns network deduplication") { localPath = false; }
        std::vector<PresentationEvent> batch{
            {0, player, 0, 10, SceneTitle{101}},
            numberEvent(player, 0, 11, 9100),
            {0, player, 2, 12, FightTip{102}},
            {0, player, 3, 13, PortalDenied{PortalDenialReason::KeyShortage, 103, player}},
            {1, player, 4, 14, FightTip{104}}};
        if (localPath)
        {
            world.ecs().singleton<PresentationEvents>().events = batch;
            scene.local(world);
            scene.local(world);
        }
        else
        {
            for (auto& event : batch)
                event.seq = 0;
            scene.deliver(world, batch);
        }
        scene.empty(world);
        scene.empty(world);
        CHECK_EQ(scene.presenter().textEpoch(), epoch + 1);
        const auto delivered = scene.presenter().takeTextBatch();
        REQUIRE_EQ(delivered.size(), 3U);
        CHECK_EQ(std::get<SceneTitle>(delivered[0].payload).nameTextId, 101);
        CHECK_EQ(std::get<FightTip>(delivered[1].payload).fightTipsId, 102);
        CHECK_EQ(std::get<PortalDenied>(delivered[2].payload).contentTextId, 103);
        CHECK(std::get<PortalDenied>(delivered[2].payload).portalEntity == player);
        CHECK(delivered[2].entity == player);
        CHECK_EQ(delivered[1].seq, batch[2].seq);
        CHECK_EQ(delivered[1].ordinal, batch[2].ordinal);
        scene.empty(world);
        if (localPath)
            scene.local(world);
        CHECK(scene.presenter().takeTextBatch().empty());
        // 用例结束前等待异步骨架装配完成，避免工作线程在全局析构后仍向调度器回投。
        scene.settle(world, player);
    }

    TEST_CASE("portal denial overrides exactly the denied portal spine and clears on base motion change and resync")
    {
        REQUIRE(ensureResources());
        World world = battleWorld();
        const auto player = view::playerEntity(world, 0);
        FixedVec3 playerPos;
        REQUIRE(view::readEntityPosition(world, player, playerPos));
        // 房间入口已生成一座正式传送门；再用正式出生入口补第二座，两门共用同一骨架资源。
        const auto& rooms = conf::Config::instance().table<conf::RoomConfig>();
        const auto portalRoom = std::find_if(rooms.begin(), rooms.end(), [](const auto& row) {
            return row.portalIds.size() >= 2;
        });
        REQUIRE(portalRoom != rooms.end());
        const int32_t extraPortalId = portalRoom->portalIds.front();
        const auto* extraRow = conf::Config::instance().find<conf::PortalConfig>(extraPortalId);
        REQUIRE(extraRow);
        REQUIRE(AvatarPaths::resolveSpine(extraRow->resSpineId).valid);
        TransformComponent extraTransform;
        extraTransform.position = {Fixed::fromInt(720), {}, Fixed::fromInt(215)};
        extraTransform.towardX = 1;
        extraTransform.vectorX = Fixed::fromInt(1);
        const Entity extra = room::rules::spawnPortal(world, extraPortalId, extraTransform, 0, 1,
                                                       PortalLimitType::None, 0, {});
        REQUIRE_NE(extra.value, 0);
        ax::AutoreleasePool pool;
        SceneFixture scene;
        scene.presenter().setFollowEntity(player);
        REQUIRE(scene.presenter().setEntityAppearance(player, baseFashionAppearance()));
        scene.settle(world, player);
        scene.empty(world);

        // 两座门都是活跃可视事实；拒绝目标按“离玩家更远”计算，句柄路由不得退化为近邻推断。
        std::vector<VisualEntityView> visuals;
        view::collectVisualEntities(world, visuals);
        std::vector<const VisualEntityView*> portalViews;
        for (const auto& v : visuals)
            if (v.kind == VisualEntityKind::Portal)
                portalViews.push_back(&v);
        REQUIRE_EQ(portalViews.size(), 2U);
        const auto distanceToPlayer = [&](const VisualEntityView& v) {
            const auto dx = v.position.x - playerPos.x;
            const auto dz = v.position.z - playerPos.z;
            return dx * dx + dz * dz;
        };
        const bool frontIsNearest = distanceToPlayer(*portalViews[0]) < distanceToPlayer(*portalViews[1]);
        const auto* nearest = frontIsNearest ? portalViews[0] : portalViews[1];
        const auto* deniedView = frontIsNearest ? portalViews[1] : portalViews[0];
        MgSkeletonAnimation* deniedNode = portalNodeAt(scene.root(), deniedView->position);
        MgSkeletonAnimation* nearestNode = portalNodeAt(scene.root(), nearest->position);
        REQUIRE(deniedNode);
        REQUIRE(nearestNode);
        REQUIRE(deniedNode != nearestNode);

        // 期望动作直接取被拒门配置行的作者状态数组第 8 项，不从生产解析器复制实现。
        const auto& deniedRow = conf::Config::instance().get<conf::PortalConfig>(deniedView->configId);
        REQUIRE_GT(deniedRow.spineAnimations.size(), 7U);
        REQUIRE_FALSE(deniedRow.spineAnimations[7].empty());
        std::string deniedName;
        if (const auto* text = std::get_if<std::string>(&deniedRow.spineAnimations[7].front()))
            deniedName = *text;
        else if (const auto* id = std::get_if<int32_t>(&deniedRow.spineAnimations[7].front()))
            deniedName = std::to_string(*id);
        REQUIRE_FALSE(deniedName.empty());
        REQUIRE_GE(deniedRow.closeSystemPx.size(), 2U);

        // 事件按生产链路送达：内容文本取门配置 closeSystemPx 第二项，句柄指向非最近门。
        PresentationEvent denial;
        denial.entity = player;
        denial.frame = world.frame();
        denial.payload = PortalDenied{PortalDenialReason::KeyShortage, deniedRow.closeSystemPx[1],
                                      deniedView->entity};
        scene.deliver(world, {denial});
        const auto deniedTrack = deniedNode->getCurrent();
        REQUIRE(deniedTrack.valid());
        CHECK_EQ(std::string(deniedTrack.animationName()), deniedName);
        const auto nearestTrack = nearestNode->getCurrent();
        REQUIRE(nearestTrack.valid());
        CHECK_EQ(std::string(nearestTrack.animationName()), nearest->motionName);
        // 若作者把两门的基础与拒绝动作写成同名，本用例将失去身份判别力。
        CHECK_NE(std::string(nearestTrack.animationName()), deniedName);

        // 重复送达不重置覆盖；空批次重播也不得把覆盖清回基础动作。
        scene.deliver(world, {denial});
        CHECK_EQ(std::string(deniedNode->getCurrent().animationName()), deniedName);
        scene.empty(world);
        CHECK_EQ(std::string(deniedNode->getCurrent().animationName()), deniedName);

        // 基础动作事实变化（开门）清除覆盖，两门都回到各自的新基础动作。
        room::rules::openPortals(world);
        std::vector<VisualEntityView> opened;
        view::collectVisualEntities(world, opened);
        const auto openedView = [&](Entity entity) {
            const auto found = std::find_if(opened.begin(), opened.end(), [&](const auto& v) {
                return v.entity == entity && v.kind == VisualEntityKind::Portal;
            });
            REQUIRE(found != opened.end());
            return *found;
        };
        const auto deniedOpened = openedView(deniedView->entity);
        const auto nearestOpened = openedView(nearest->entity);
        REQUIRE_NE(deniedOpened.motionName, deniedName);
        scene.empty(world);
        CHECK_EQ(std::string(deniedNode->getCurrent().animationName()), deniedOpened.motionName);
        CHECK_EQ(std::string(nearestNode->getCurrent().animationName()), nearestOpened.motionName);

        // 覆盖可重新建立；显式重同步入口清覆盖后，一次呈现恢复基础动作。
        scene.deliver(world, {denial});
        CHECK_EQ(std::string(deniedNode->getCurrent().animationName()), deniedName);
        scene.resync(world);
        deniedNode = portalNodeAt(scene.root(), deniedOpened.position);
        nearestNode = portalNodeAt(scene.root(), nearestOpened.position);
        REQUIRE(deniedNode);
        REQUIRE(nearestNode);
        REQUIRE(deniedNode != nearestNode);
        CHECK_EQ(std::string(deniedNode->getCurrent().animationName()), deniedOpened.motionName);
        CHECK_EQ(std::string(nearestNode->getCurrent().animationName()), nearestOpened.motionName);
    }

    TEST_CASE("text epochs discard pending batches on entries rewind and explicit resync reset")
    {
        REQUIRE(ensureResources());
        World world = battleWorld();
        const auto player = view::playerEntity(world, 0);
        ax::AutoreleasePool pool;
        SceneFixture scene;
        scene.presenter().setFollowEntity(player);
        REQUIRE(scene.presenter().setEntityAppearance(player, baseFashionAppearance()));
        scene.empty(world);
        ByteBuffer earlier;
        world.serialize(earlier);
        scene.deliver(world, {{0, player, 0, 0, FightTip{201}}});
        auto epoch = scene.presenter().textEpoch();
        int32_t destination = world.setup().roomId;
        SUBCASE("same-map entry") {}
        SUBCASE("different-map entry") { destination = destinationRoom(false).id; }
        const auto entry = transfer(world, destination);
        tick(world);
        // 入口前、入口帧及未来事件均不能污染新入口唯一有效的文本。
        scene.deliver(world, {{entry.enteredFrame - 1, player, 0, 0, FightTip{202}},
                              {entry.enteredFrame, player, 1, 0, SceneTitle{203}},
                              {world.frame() + 1, player, 2, 0, FightTip{204}},
                              {world.frame(), player, 3, 0, SceneTitle{205}}});
        CHECK_EQ(scene.presenter().textEpoch(), epoch + 1);
        const auto delivered = scene.presenter().takeTextBatch();
        REQUIRE_EQ(delivered.size(), 1U);
        CHECK_EQ(std::get<SceneTitle>(delivered.front().payload).nameTextId, 205);
        // 留下独立的新文本，验证回退会丢弃尚未提取的批次。
        scene.deliver(world, {{world.frame(), player, 4, 0, FightTip{207}}});
        epoch = scene.presenter().textEpoch();
        earlier.resetPosition();
        REQUIRE(world.deserialize(earlier));
        scene.empty(world);
        CHECK_EQ(scene.presenter().textEpoch(), epoch + 1);
        CHECK(scene.presenter().takeTextBatch().empty());
        // 同帧和前进帧重同步都由调用方显式重置，稳定入口自身不得误触发。
        for (int advance = 0; advance < 2; ++advance)
        {
            epoch = scene.presenter().textEpoch();
            if (advance != 0)
                tick(world);
            scene.empty(world);
            CHECK_EQ(scene.presenter().textEpoch(), epoch);
            scene.deliver(world, {{world.frame(), player, 0, 0, FightTip{206}}});
            scene.presenter().resetTextPresentation();
            CHECK_EQ(scene.presenter().textEpoch(), epoch + 1);
            CHECK(scene.presenter().takeTextBatch().empty());
        }
    }

    TEST_CASE("backwards identity and clock snapshots reset room layers and invalidate continuous intent")
    {
        REQUIRE(ensureResources());
        World world = battleWorld();
        const auto player = view::playerEntity(world, 0);
        transfer(world, world.setup().roomId);
        tick(world);
        const auto earlyEntry = view::readMapPresentation(world);
        ByteBuffer earlier;
        world.serialize(earlier);
        bool changedIdentity = false;
        SUBCASE("earlier entry identity") { changedIdentity = true; }
        SUBCASE("earlier clock in the same entry") {}
        if (changedIdentity)
            transfer(world, world.setup().roomId);
        else
            tick(world);
        tick(world);
        std::vector<std::string> releases;
        ax::AutoreleasePool pool;
        SceneFixture scene;
        scene.presenter().setFollowEntity(player);
        REQUIRE(scene.presenter().setEntityAppearance(player, baseFashionAppearance()));
        auto* body = scene.settle(world, player);
        observeRelease(*body->getParent(), releases, "tier");
        scene.deliver(world, continuousEvents(world, player, world.frame()));
        scene.empty(world);
        std::vector<ax::RenderTexture*> canvases;
        collectCanvases(scene.root(), canvases);
        REQUIRE_GE(canvases.size(), 2U);
        for (auto* canvas : canvases)
            observeRelease(*canvas, releases, "canvas");
        ax::Director::getInstance()->getRenderer()->render();
        pool.clear();
        world.ecs().singleton<PresentationEvents>().events = {numberEvent(player, world.frame(), 100, 8400)};
        scene.local(world);
        CHECK_EQ(countNumber(scene.overlay(), 8400), 1U);
        earlier.resetPosition();
        REQUIRE(world.deserialize(earlier));
        REQUIRE(view::readMapPresentation(world) == earlyEntry);
        world.ecs().singleton<PresentationEvents>().events = {numberEvent(player, world.frame(), 1, 8401)};
        scene.local(world);
        CHECK_EQ(countNumber(scene.overlay(), 8401), 1U);
        std::vector<ax::RenderTexture*> after;
        collectCanvases(scene.root(), after);
        CHECK(after.empty());
        ax::Director::getInstance()->getRenderer()->render();
        pool.clear();
        CHECK_EQ(std::count(releases.begin(), releases.end(), "canvas"), static_cast<int>(canvases.size()));
        CHECK_EQ(std::count(releases.begin(), releases.end(), "tier"), 1);
        CHECK_EQ(countNumber(scene.overlay(), 8400), 0U);
        checkSnappedCamera(scene, world, player);
        // 较早快照没有 Ghost 绑定，也没有描边事件；新身份不得继承旧画布。
        scene.settle(world, player);
    }
}

#endif
