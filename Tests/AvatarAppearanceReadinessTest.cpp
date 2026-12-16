#include "doctest/doctest.h"
#include "mugen/avatar/render/Avatar.h"
#include "mugen/avatar/render/SpineBody.h"

#ifdef RUNTIME_IN_AXMOL

#    include "WidgetTestContext.h"
#    include "mugen/avatar/AvatarAccessoryRules.h"
#    include "mugen/avatar/AvatarPaths.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/render/battle/AvatarPresenter.h"
#    include "mugen/render/battle/WorldPresenter.h"
#    include "mugen/render/spine/SpineSkeletonCache.h"
#    include "mugen/sim/Systems.h"
#    include "mugen/sim/World.h"
#    include "mugen/sim/life/EntityFactory.h"
#    include "mugen/sim/skill/LoadoutRules.h"
#    include "spine_3_4/SkeletonAnimation.h"
#    include "spine_3_4/Skin.h"

#    include <array>
#    include <chrono>
#    include <concepts>
#    include <functional>
#    include <limits>
#    include <memory>
#    include <string>
#    include <thread>
#    include <utility>
#    include <vector>

namespace
{
using namespace mugen;

// 只检测真实类的 const 查询，拒绝可转换但不精确为 bool 的返回类型。
template <class T>
concept AppearanceQuery = requires(const T& value) {
    { value.currentAppearanceReady() } -> std::same_as<bool>;
};

template <class T>
concept LookQuery = requires(const T& value) {
    { value.currentLookReady() } -> std::same_as<bool>;
};

// 缺失方法的访问始终保持依赖且受保护；各用例的首条能力断言先终止执行。
template <class T>
bool appearanceReady(const T& value)
{
    if constexpr (AppearanceQuery<T>)
        return value.currentAppearanceReady();
    else
    {
        FAIL("Missing const bool Avatar::currentAppearanceReady() capability");
        return false;
    }
}

template <class T>
bool lookReady(const T& value)
{
    if constexpr (LookQuery<T>)
        return value.currentLookReady();
    else
    {
        FAIL("Missing const bool SpineBody::currentLookReady() capability");
        return false;
    }
}

// 编号和路径仅固定真实测试资源，不改变配置、缓存表或生产内容规则。
constexpr const char* kHeroSkeleton = "/mugen/spine/hero/rw_newzhujue_lishihe.skel";
constexpr const char* kHeroAtlas = "/mugen/spine/hero/rw_newzhujue_lishihe.atlas";
constexpr const char* kHeroPage = "/mugen/spine/hero/rw_newzhujue_lishihe.png";
constexpr const char* kMissingAtlas = "/mugen/spine/fashion/v4_readiness_missing.atlas";
constexpr const char* kMissingSkin = "v4_readiness_missing_skin";
constexpr int32_t kMissingAccessory = std::numeric_limits<int32_t>::max();

const std::vector<std::string> kFashionAtlases{
    "/mugen/spine/fashion/shenyue/rw_sy_body.atlas",
    "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_chushi_cap.atlas",
    "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_chushi_clothes.atlas",
    "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_chushi_head.atlas",
    "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_chushi_face.atlas",
    "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_skin_tiankong.atlas"};

const std::vector<std::string> kFashionPages{
    "/mugen/spine/fashion/shenyue/rw_sy_body.png",
    "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_chushi_cap.png",
    "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_chushi_clothes.png",
    "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_chushi_head.png",
    "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_chushi_face.png",
    "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_skin_tiankong.png"};

// 控制台入口也使用正式设备、VFS 配置和动作数据，不创建 AppContext。
bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("AvatarAppearanceReadiness", ax::Rect(0, 0, 1136, 640));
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

// 截止时间只限制等待，不把经过的时间作为资源已应用的证据。
template <class Predicate>
void until(Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate())
    {
        REQUIRE_MESSAGE(std::chrono::steady_clock::now() < deadline, "Real resource completion deadline exceeded");
        {
            ax::AutoreleasePool callbacks("AvatarAppearanceReadiness.callbacks");
            ax::Director::getInstance()->getScheduler()->update(0.0f);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

// 默认武器来自正式解析，翅膀使用已固定的真实外观输入。
FashionAppearance appearance()
{
    FashionAppearance result;
    result.roleId = 101;
    result.baseFashion[FashionPosition::kWing] = 16101;
    return result;
}

// 先验证整个解析描述，再用它构造真实 Avatar 与 SpineBody。
AvatarDesc descriptor()
{
    AvatarDesc desc;
    REQUIRE(FashionResolver::resolve(appearance(), desc));
    REQUIRE_EQ(desc.skeleton, kHeroSkeleton);
    REQUIRE_EQ(desc.scale, doctest::Approx(0.25f));
    REQUIRE(desc.characterClass == CharacterClass::kSwordman);
    REQUIRE_EQ(desc.skin, "tiankong");
    REQUIRE_EQ(desc.motionFile, "/mugen/motion/hero/rw_newzhujue_lishihe.motion");
    REQUIRE(desc.atlases == kFashionAtlases);
    REQUIRE((desc.accessories == std::array<int32_t, 4>{14001, 16101, 0, 0}));
    REQUIRE_FALSE(desc.phantom.has_value());
    return desc;
}

// 同一个角色骨架的原始图集是独立、已固定的合法替换输入。
AvatarDesc originalAtlasDescriptor()
{
    auto desc = descriptor();
    desc.atlases = {kHeroAtlas};
    return desc;
}

// 原生访问来自正式节点公开的子树与 Spine 3.4 接口，不触碰私有成员。
spine34::SkeletonAnimation& native(MgSkeletonAnimation& node)
{
    REQUIRE(node.isValid());
    REQUIRE(node.skeletonData()->runtime() == MgSpineRuntime::Spine34);
    REQUIRE_EQ(node.getChildrenCount(), 1U);
    auto* inner = dynamic_cast<spine34::SkeletonAnimation*>(node.getChildren().front());
    REQUIRE(inner);
    REQUIRE(inner->getSkeleton());
    REQUIRE(inner->getState());
    return *inner;
}

// 实际 atlas 页及纹理绑定身份，而非请求描述或 appearanceRevision。
std::vector<std::string> atlasPages(MgSkeletonAnimation& node)
{
    auto* atlas = static_cast<spAtlas*>(node.skeletonData()->nativeAtlas());
    REQUIRE(atlas);
    std::vector<std::string> result;
    for (auto* page = atlas->pages; page; page = page->next)
    {
        REQUIRE(page->texturePath);
        REQUIRE_GT(page->width, 0);
        REQUIRE_GT(page->height, 0);
        auto* texture = static_cast<ax::Texture2D*>(page->rendererObject);
        REQUIRE(texture);
        REQUIRE(texture->getBackendTexture());
        result.emplace_back(page->texturePath);
    }
    REQUIRE_FALSE(result.empty());
    return result;
}

// z-order 由现有正式身体约定提供，不按子节点插入顺序推断身份。
MgSkeletonAnimation* bodyNode(Avatar& avatar)
{
    MgSkeletonAnimation* result = nullptr;
    for (auto* child : avatar.getChildren())
        if (auto* candidate = dynamic_cast<MgSkeletonAnimation*>(child);
            candidate && child->getLocalZOrder() == AvatarAccessoryRules::kBodyZOrder)
        {
            REQUIRE(result == nullptr);
            result = candidate;
        }
    return result;
}

// 只使用公开显示树匹配加载后的真实 donor 数据。
MgSkeletonAnimation* donorNode(Avatar& avatar, const MgSkeletonDataPtr& data)
{
    MgSkeletonAnimation* result = nullptr;
    for (auto* child : avatar.getChildren())
        if (auto* candidate = dynamic_cast<MgSkeletonAnimation*>(child);
            candidate && candidate->skeletonData() == data.get())
        {
            REQUIRE(result == nullptr);
            result = candidate;
        }
    return result;
}

// 检查当前皮肤实际上存在且已被选中，不能只相信请求字符串被记录。
void selectedSkin(MgSkeletonAnimation& node, const std::string& expected)
{
    REQUIRE(node.skeletonData()->hasSkin(expected.c_str()));
    auto* skin = native(node).getSkeleton()->skin;
    REQUIRE(skin);
    CHECK_EQ(std::string(skin->name), expected);
}

// 骨架和控制器的共同父节点活过控制器；回调由现有令牌在析构时取消。
class BodyFixture final
{
public:
    explicit BodyFixture(const AvatarDesc& desc, AvatarLoadMode mode = AvatarLoadMode::kAsyncExclusive,
                         bool deferred = false)
        : m_body(&m_root, desc, mode, deferred)
    {
        m_root.onEnter();
    }
    ~BodyFixture() { m_root.onExit(); }
    void load(std::function<void()> observer = {})
    {
        m_body.load([this, observer = std::move(observer)] {
            ++m_callbacks;
            if (observer)
                observer();
        });
    }
    SpineBody& body() { return m_body; }
    ax::Node& root() { return m_root; }
    int callbacks() const { return m_callbacks; }
    MgSkeletonAnimation& node()
    {
        REQUIRE(m_body.node());
        return *m_body.node();
    }
    void loaded()
    {
        until([&] { return m_callbacks == 1; });
        REQUIRE(m_body.isReady());
        REQUIRE(m_body.node()->isValid());
    }

private:
    ax::Node m_root;       // 最后销毁的父节点。
    int m_callbacks = 0;  // 在真实完成通知中递增。
    SpineBody m_body;      // 先于父节点与回调计数销毁。
};

// Avatar 自己拥有身体和挂件，测试根不依赖 Scene、AppContext 或产品生命周期。
class AvatarFixture final
{
public:
    explicit AvatarFixture(const AvatarDesc& desc, AvatarLoadMode mode = AvatarLoadMode::kAsyncExclusive)
        : m_avatar(Avatar::create(desc, mode))
    {
        attach();
    }
    AvatarFixture(const FashionAppearance& look, bool decorations, bool deferred)
        : m_avatar(Avatar::create(look, decorations, deferred))
    {
        attach();
    }
    ~AvatarFixture()
    {
        m_avatar->setPresentationActive(false);
        m_root.onExit();
        m_avatar->removeFromParent();
    }
    Avatar& avatar() { return *m_avatar; }
    ax::Node& root() { return m_root; }
    MgSkeletonAnimation& body()
    {
        auto* node = bodyNode(*m_avatar);
        REQUIRE(node);
        return *node;
    }
    void revealed()
    {
        until([&] { return m_avatar->isReady(); });
        REQUIRE(body().isValid());
    }
    void pose()
    {
        m_avatar->setMotion("10806", "", false);
        m_avatar->seek(100);
    }

private:
    void attach()
    {
        REQUIRE(m_avatar.get());
        m_root.addChild(m_avatar.get());
        m_root.onEnter();
    }
    ax::Node m_root;                // 活过 Avatar 的显式脱离。
    ax::RefPtr<Avatar> m_avatar;    // 跨越回调池排空的真实节点引用。
};

// 实际 donor attachment 已安装；此查询不要求它在当前动作中可见或绘制。
void checkGraft(MgSkeletonAnimation& body, const MgSkeletonDataPtr& donor, AvatarAccessorySlot slot)
{
    const auto rule = AvatarAccessoryRules::rule(slot, CharacterClass::kSwordman);
    REQUIRE(rule.graftSlots);
    REQUIRE_FALSE(rule.graftSlots->empty());
    auto* data = static_cast<spSkeletonData*>(donor->nativeSkeletonData());
    auto* source = spSkeletonData_findSkin(data, AvatarAccessoryRules::kDonorSkin);
    REQUIRE(source);
    auto* skeleton = native(body).getSkeleton();
    size_t matches = 0;
    for (const auto& name : *rule.graftSlots)
    {
        auto* expected = spSkin_getAttachment(source, -1, name.c_str());
        if (!expected)
            continue;
        for (const auto* skin : {skeleton->data->defaultSkin, skeleton->skin})
            if (skin)
                if (auto* installed = spSkin_getAttachment(skin, -1, name.c_str()))
                {
                    CHECK(installed == expected);
                    matches += installed == expected ? 1U : 0U;
                }
    }
    REQUIRE_GT(matches, 0U);
}

// 绝对动作来自真实 MotionMap，不伪造动画或动画时长。
void poseBody(BodyFixture& fixture, const AvatarDesc& desc, int milliseconds = 100)
{
    auto* map = AvatarAssetCache::getInstance()->getMotionMap(desc.motionFile);
    REQUIRE(map);
    auto* motion = map->findMotion("10806");
    REQUIRE(motion);
    size_t index = 0;
    int local = 0;
    auto* clip = motion->clipAt(milliseconds, &local, &index);
    REQUIRE(clip);
    fixture.body().applyClip(index, *clip, local);
}

// 比较公开树、轨道、骨骼/插槽与资源身份，避免用姿态边界代替完整的纯查询观察。
struct DisplayFacts
{
    std::vector<const void*> identities;
    std::vector<float> values;
    std::vector<std::string> strings;
    std::vector<uint64_t> flags;
    bool operator==(const DisplayFacts&) const = default;
};

// 不执行 update/seek/visit，只读取当前正式节点状态。
void record(ax::Node& node, DisplayFacts& facts)
{
    facts.identities.insert(facts.identities.end(), {&node, node.getParent(), node.getProgramState()});
    const auto matrix = node.getNodeToParentTransform();
    facts.values.insert(facts.values.end(), matrix.m, matrix.m + 16);
    facts.flags.insert(facts.flags.end(), {node.isVisible(), node.isRunning(), node.getOpacity(),
                                          node.getDisplayedOpacity(), static_cast<uint64_t>(node.getChildrenCount())});
    if (auto* avatar = dynamic_cast<Avatar*>(&node))
    {
        facts.flags.insert(facts.flags.end(), {avatar->isReady(), avatar->appearanceRevision(),
                                              static_cast<uint64_t>(avatar->getCurrentTimeMs()), avatar->isLoop()});
        facts.strings.push_back(avatar->getCurrentMotionName());
        facts.strings.push_back(avatar->getCurrentEntryId());
    }
    if (auto* body = dynamic_cast<MgSkeletonAnimation*>(&node))
    {
        auto& inner = native(*body);
        auto* skeleton = inner.getSkeleton();
        facts.identities.insert(facts.identities.end(), {body->skeletonData(), body->skeletonData()->nativeAtlas(),
                                                         skeleton, skeleton->skin, inner.getState()});
        facts.values.insert(facts.values.end(), {skeleton->time, inner.getTimeScale(), inner.getState()->timeScale});
        facts.strings.push_back(skeleton->skin ? skeleton->skin->name : "");
        for (int i = 0; i < inner.getState()->tracksCount; ++i)
        {
            auto* track = inner.getState()->tracks[i];
            facts.identities.push_back(track);
            if (track)
            {
                facts.identities.insert(facts.identities.end(), {track->animation, track->next, track->previous});
                facts.values.insert(facts.values.end(), {track->time, track->lastTime, track->timeScale,
                                                         track->endTime, track->mixTime, track->mixDuration, track->mix});
                facts.flags.push_back(track->loop);
            }
        }
        for (int i = 0; i < skeleton->bonesCount; ++i)
        {
            const auto* bone = skeleton->bones[i];
            facts.values.insert(facts.values.end(), {bone->x, bone->y, bone->rotation, bone->scaleX, bone->scaleY,
                                                     bone->a, bone->b, bone->c, bone->d, bone->worldX, bone->worldY});
        }
        for (int i = 0; i < skeleton->slotsCount; ++i)
        {
            const auto* slot = skeleton->drawOrder[i];
            facts.identities.insert(facts.identities.end(), {slot, slot->attachment});
            facts.values.insert(facts.values.end(), {slot->r, slot->g, slot->b, slot->a});
        }
    }
    for (auto* child : node.getChildren())
        record(*child, facts);
}

// 对象保持存活，查询前后完全相同的取样顺序排除测试本身重排节点。
DisplayFacts displayFacts(ax::Node& root)
{
    DisplayFacts result;
    record(root, result);
    return result;
}
}  // namespace

TEST_SUITE("AvatarAppearanceReadiness")
{
    TEST_CASE("production query capability")
    {
        REQUIRE_MESSAGE((AppearanceQuery<Avatar> && LookQuery<SpineBody>),
                        "Missing const bool readiness queries on real Avatar and/or SpineBody");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        const auto desc = descriptor();
        BodyFixture body(desc, AvatarLoadMode::kSyncShared);
        CHECK_FALSE(lookReady(body.body()));
        body.load();
        body.loaded();
        CHECK(lookReady(body.body()));
        AvatarFixture avatar(desc, AvatarLoadMode::kSyncShared);
        REQUIRE(avatar.avatar().isReady());
        CHECK(appearanceReady(avatar.avatar()));
    }

    TEST_CASE("loaded current body and required graft resources are ready")
    {
        REQUIRE_MESSAGE((AppearanceQuery<Avatar> && LookQuery<SpineBody>),
                        "Missing const bool readiness queries on real Avatar and/or SpineBody");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        const auto desc = descriptor();
        AvatarFixture avatar(appearance(), true, false);
        avatar.revealed();
        REQUIRE(avatar.body().isDataExclusive());
        CHECK(atlasPages(avatar.body()) == kFashionPages);
        selectedSkin(avatar.body(), desc.skin);
        avatar.pose();
        for (const auto slot : {AvatarAccessorySlot::kWeapon, AvatarAccessorySlot::kWing})
        {
            const auto donor = SpineSkeletonCache::getInstance()->getOrCreate(desc.accessory(slot));
            REQUIRE(donor);
            auto* node = donorNode(avatar.avatar(), donor);
            REQUIRE(node);
            REQUIRE(node->isValid());
            const std::string page = slot == AvatarAccessorySlot::kWeapon ?
                "/mugen/spine/weapon/01_shenyue/wuqi/wuqi_shenyue_lv00_chu.png" :
                "/mugen/spine/wing/shenyue/rw_chibang_shenyue_tiankong01.png";
            CHECK(atlasPages(*node) == std::vector<std::string>{page});
            CHECK_FALSE(node->isVisible());
            checkGraft(avatar.body(), donor, slot);
        }
        CHECK(appearanceReady(avatar.avatar()));
        const auto revision = avatar.avatar().appearanceRevision();
        auto* atlas = avatar.body().skeletonData()->nativeAtlas();
        REQUIRE(avatar.avatar().setAppearance(appearance()));
        CHECK_GT(avatar.avatar().appearanceRevision(), revision);
        CHECK(avatar.body().skeletonData()->nativeAtlas() == atlas);
        CHECK(appearanceReady(avatar.avatar()));
        // 资源就绪与显示资格独立，隐藏且脱离父层的有效资源仍然就绪。
        avatar.avatar().setPresentationActive(false);
        avatar.avatar().removeFromParent();
        CHECK_FALSE(avatar.avatar().isVisible());
        CHECK(appearanceReady(avatar.avatar()));

        BodyFixture body(desc);
        body.load();
        body.loaded();
        CHECK(lookReady(body.body()));
        body.body().setLook(desc.atlases, desc.skin);
        CHECK(lookReady(body.body()));
        body.body().setLook(desc.atlases, "");
        CHECK(lookReady(body.body()));
        body.body().setPoseEnabled(false);
        body.body().setVisible(false);
        CHECK(lookReady(body.body()));
    }

    TEST_CASE("transform restores explicit fashion on a fresh hero handle and reconciles rollback without events")
    {
        using namespace mugen::sim;
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        constexpr int32_t heroId = 101;
        constexpr int32_t targetId = 60170;
        WorldSetup setup;
        setup.mode = WorldMode::Battle;
        setup.roomId = 2010101;
        setup.players.push_back(loadout::defaultSetup(heroId));
        setup.players.front().slot = 0;
        setup.players.front().camp = 2;
        World world;
        REQUIRE(world.init(setup));
        SpawnRequest spawn;
        spawn.kind = SpawnKind::Role;
        spawn.configId = heroId;
        spawn.level = 1;
        spawn.camp = setup.players.front().camp;
        spawn.hasPlayerSlot = true;
        spawn.playerSlot = 0;
        const Entity hero = life::rules::materialize(world, spawn, SpawnStage::Lifecycle);
        REQUIRE_NE(hero.value, 0U);

        auto custom = appearance();
        custom.baseFashion[FashionPosition::kHat] = 101011;
        auto customPages = kFashionPages;
        customPages[1] = "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_heizhishi_cap.png";
        auto transform = [&](Entity from, int32_t roleId) {
            TransformRequest request;
            request.entity = from;
            request.targetRoleId = roleId;
            request.type = 0;
            world.ecs().singleton<EventQueue<TransformRequest>>().push(request);
            runTransform(world);
            REQUIRE(world.ecs().has<InactiveComponent>(from));
            const Entity to = world.ecs().singleton<PlayerSlots>().entities.at(0);
            REQUIRE_NE(to.value, from.value);
            REQUIRE_EQ(world.ecs().get<IdentityComponent>(to).configId, roleId);
            return to;
        };

        auto checkStand = [](Avatar& avatar, MgSkeletonAnimation& body, int32_t roleId) {
            const auto spine = AvatarPaths::resolveRoleSpine(roleId);
            REQUIRE(spine.valid);
            const auto motionFile = AvatarPaths::motionFileFromSpine(spine.skeleton);
            const auto* map = AvatarAssetCache::getInstance()->getMotionMap(motionFile);
            REQUIRE(map);
            const auto* stand = map->findMotion("stand");
            REQUIRE(stand);
            REQUIRE_EQ(avatar.getCurrentMotionName(), "stand");
            CHECK_EQ(avatar.durationMs(), stand->durationMs());
            int local = 0;
            const auto* clip = stand->clipAt(0, &local);
            REQUIRE(clip);
            auto& inner = native(body);
            REQUIRE(inner.isVisible());
            REQUIRE_GT(inner.getState()->tracksCount, 0);
            auto* track = inner.getState()->tracks[0];
            REQUIRE(track);
            REQUIRE(track->animation);
            CHECK_EQ(std::string(track->animation->name), clip->source);
        };

        bool refreshSession = false;
        bool followMonster = false;
        bool updateWhileAway = false;
        bool pendingOutfit = false;
        bool foreignOutfit = false;
        SUBCASE("pending same-role outfit preserves the published body") { pendingOutfit = true; }
        SUBCASE("a live hero rejects another role's resolved outfit") { foreignOutfit = true; }
        SUBCASE("refresh while following the inactive original") { refreshSession = true; }
        SUBCASE("refresh while following the active monster and then the inactive intermediate")
        {
            refreshSession = true;
            followMonster = true;
        }
        SUBCASE("retain the initial outfit") {}
        SUBCASE("update the inactive original after consecutive transforms") { updateWhileAway = true; }
        if (refreshSession)
        {
            gameui::test::WidgetTestContext context;
            if (!AppContext::exists())
                context.create();
            REQUIRE(AppContext::exists());
            // 借用其他套件的上下文时，断言提前退出也必须归还原选角数据。
            class ScopedCharacter final
            {
            public:
                explicit ScopedCharacter(game::model::CharacterModel& current)
                    : m_current(current), m_saved(std::exchange(current, game::model::CharacterModel{}))
                {}
                ~ScopedCharacter() { m_current = std::move(m_saved); }

            private:
                game::model::CharacterModel& m_current;
                game::model::CharacterModel m_saved;
            };
            auto& character = AppContext::get().gameSession()->selectedCharacter;
            ScopedCharacter restore(character);
            character.characterID = 99;
            character.classID = static_cast<int32_t>(CharacterClass::kSwordman);
            character.professionId = 1;
            world.ecs().singleton<mugen::sim::RoomState>().roomId = setup.roomId;
            ax::Node scene;
            WorldPresenter display(scene);
            display.setFollowEntity(hero);
            auto visibleBody = [&](int32_t roleId) {
                until([&] {
                    const auto status = display.presentEvents({}, world, 1.0f, 0.0f);
                    REQUIRE(status != PresentationStatus::Failed);
                    return status == PresentationStatus::Presented;
                });
                REQUIRE(display.presentationReady());
                Avatar* shown = nullptr;
                const auto visit = [&](const auto& self, ax::Node& node) -> void {
                    if (!node.isVisible())
                        return;
                    if (auto* avatar = dynamic_cast<Avatar*>(&node))
                    {
                        REQUIRE_FALSE(shown);
                        shown = avatar;
                        return;
                    }
                    for (auto* child : node.getChildren())
                        self(self, *child);
                };
                visit(visit, scene);
                REQUIRE(shown);
                auto* body = bodyNode(*shown);
                REQUIRE(body);
                REQUIRE(body->isVisible());
                checkStand(*shown, *body, roleId);
                return body;
            };
            REQUIRE(atlasPages(*visibleBody(heroId)) == kFashionPages);
            const Entity monster = transform(hero, targetId);
            const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(targetId);
            const auto data = SpineSkeletonCache::getInstance()->getOrCreate(role.resSpineId);
            REQUIRE(data);
            REQUIRE(visibleBody(targetId)->skeletonData() == data.get());
            if (followMonster)
                display.setFollowEntity(monster);
            character.defaultSkins = {{static_cast<int32_t>(FashionPosition::kHat), 101011}};
            REQUIRE(display.refreshLocalPlayerAppearance(world));
            // 改动会话但暂不下发，确保回变使用的是上次被接受的外观。
            character.defaultSkins.clear();
            REQUIRE(visibleBody(targetId)->skeletonData() == data.get());
            const Entity returned = transform(monster, heroId);
            REQUIRE_NE(returned.value, hero.value);
            REQUIRE(atlasPages(*visibleBody(heroId)) == customPages);
            REQUIRE(display.refreshLocalPlayerAppearance(world));
            REQUIRE(atlasPages(*visibleBody(heroId)) == kFashionPages);
            ax::Director::getInstance()->getRenderer()->render();
            return;
        }

        ax::Node root;
        AvatarPresenter presenter;
        presenter.setEntityLayer(root);
        root.onEnter();
        const auto wing = SpineSkeletonCache::getInstance()->getOrCreate(custom.baseFashion.at(FashionPosition::kWing));
        REQUIRE(wing);
        REQUIRE(presenter.setEntityAppearance(hero.value, custom));
        // 单角色场景中每次呈现都必须立即撤下旧身体，包括新身体尚在异步加载的帧。
        auto show = [&](Entity current, int32_t roleId, Entity previous, MgSkeletonAnimation* oldBody) {
            VisualPos offset;
            until([&] {
                presenter.present(world, 1.0f, 0.0f);
                if (oldBody)
                {
                    CHECK_FALSE(presenter.renderOffset(previous.value, 1.0f, &offset));
                    auto* node = static_cast<ax::Node*>(oldBody);
                    while (node && node != &root && node->isVisible())
                        node = node->getParent();
                    REQUIRE(node != &root);
                }
                REQUIRE_FALSE(presenter.hasSettledFailure());
                return presenter.renderOffset(current.value, 1.0f, &offset);
            });
            REQUIRE(presenter.presentationReady());
            const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(roleId);
            auto& tier = presenter.sharedTierLayer(role.tier);
            REQUIRE(tier.isVisible());
            Avatar* avatar = nullptr;
            for (auto* child : tier.getChildren())
                if (auto* candidate = dynamic_cast<Avatar*>(child); candidate && candidate->isVisible())
                {
                    REQUIRE_FALSE(avatar);
                    avatar = candidate;
                }
            REQUIRE(avatar);
            REQUIRE(appearanceReady(*avatar));
            auto* body = bodyNode(*avatar);
            REQUIRE(body);
            REQUIRE(body->isVisible());
            if (roleId == targetId)
            {
                const auto target = SpineSkeletonCache::getInstance()->getOrCreate(role.resSpineId);
                REQUIRE(target);
                REQUIRE(body->skeletonData() == target.get());
                CHECK(donorNode(*avatar, wing) == nullptr);
            }
            else
            {
                REQUIRE(atlasPages(*body) == customPages);
                selectedSkin(*body, "tiankong");
                REQUIRE(donorNode(*avatar, wing));
                checkGraft(*body, wing, AvatarAccessorySlot::kWing);
            }

            checkStand(*avatar, *body, roleId);
            return ax::RefPtr<MgSkeletonAnimation>(body);
        };

        const auto source = show(hero, heroId, {}, nullptr);
        if (pendingOutfit || foreignOutfit)
        {
            auto* avatar = dynamic_cast<Avatar*>(source->getParent());
            REQUIRE(avatar);
            const auto revision = avatar->appearanceRevision();
            const auto oldBody = displayFacts(*source.get());
            VisualPos offset;
            if (foreignOutfit)
            {
                FashionAppearance other;
                other.roleId = 102;
                AvatarDesc resolved;
                REQUIRE(FashionResolver::resolve(other, resolved));
                REQUIRE(resolved.skeleton != kHeroSkeleton);
                CHECK_FALSE(presenter.setEntityAppearance(hero.value, other));
                CHECK_EQ(avatar->appearanceRevision(), revision);
            }
            else
            {
                REQUIRE(presenter.setEntityAppearance(hero.value, appearance()));
                CHECK_GT(avatar->appearanceRevision(), revision);
                CHECK_FALSE(appearanceReady(*avatar));
                CHECK_FALSE(presenter.hasSettledFailure());
            }
            presenter.present(world, 1.0f, 0.0f);
            CHECK(source->getParent() == avatar);
            CHECK(avatar->isVisible());
            CHECK(source->isVisible());
            CHECK(displayFacts(*source.get()) == oldBody);
            CHECK(atlasPages(*source.get()) == customPages);
            if (pendingOutfit)
            {
                CHECK_FALSE(presenter.renderOffset(hero.value, 1.0f, &offset));
                CHECK_FALSE(presenter.presentationReady());
                customPages = kFashionPages;
                const auto updated = show(hero, heroId, {}, nullptr);
                CHECK(updated.get() == source.get());
            }
            presenter.clear();
            root.onExit();
            return;
        }
        const Entity target = transform(hero, targetId);
        const auto transformed = show(target, targetId, hero, source.get());
        REQUIRE(transformed->skeletonData() != source->skeletonData());
        ByteBuffer snapshot;
        world.serialize(snapshot);
        Entity active = target;
        auto activeBody = transformed;
        if (updateWhileAway)
        {
            active = transform(target, targetId);
            activeBody = show(active, targetId, target, transformed.get());
            REQUIRE(presenter.setEntityAppearance(hero.value, appearance()));
            customPages = kFashionPages;
            activeBody = show(active, targetId, target, transformed.get());
        }
        const Entity reverted = transform(active, heroId);
        REQUIRE_NE(reverted.value, hero.value);
        const auto returned = show(reverted, heroId, active, activeBody.get());
        CHECK(returned->skeletonData() != transformed->skeletonData());
        // 回滚到不同形态，直接从世界事实恢复，不向表现层投递切换事件。
        snapshot.resetPosition();
        REQUIRE(world.deserialize(snapshot));
        show(target, targetId, reverted, returned.get());
        presenter.clear();
        root.onExit();
    }

    TEST_CASE("initial deferred loading stays unready until materialized")
    {
        REQUIRE_MESSAGE((AppearanceQuery<Avatar> && LookQuery<SpineBody>),
                        "Missing const bool readiness queries on real Avatar and/or SpineBody");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        SUBCASE("Avatar public deferred body budget")
        {
            AvatarFixture avatar(appearance(), true, true);
            REQUIRE_FALSE(avatar.avatar().isReady());
            REQUIRE(bodyNode(avatar.avatar()) == nullptr);
            for (int i = 0; i < 16; ++i)
                CHECK_FALSE(appearanceReady(avatar.avatar()));
            REQUIRE(bodyNode(avatar.avatar()) == nullptr);
            until([&] {
                CHECK_FALSE(appearanceReady(avatar.avatar()));
                CHECK(bodyNode(avatar.avatar()) == nullptr);
                return avatar.avatar().materializePendingBody();
            });
            avatar.revealed();
            CHECK(atlasPages(avatar.body()) == kFashionPages);
            CHECK(appearanceReady(avatar.avatar()));
        }
        SUBCASE("SpineBody pending data and queued graft")
        {
            const auto desc = descriptor();
            const auto donor = SpineSkeletonCache::getInstance()->getOrCreate(14001);
            REQUIRE(donor);
            const auto rule = AvatarAccessoryRules::rule(AvatarAccessorySlot::kWeapon, desc.characterClass);
            BodyFixture body(desc, AvatarLoadMode::kAsyncExclusive, true);
            body.body().setGraft(AvatarAccessorySlot::kWeapon, donor, rule.graftSlots);
            body.load();
            until([&] {
                CHECK_FALSE(lookReady(body.body()));
                CHECK(body.body().node() == nullptr);
                CHECK_EQ(body.callbacks(), 0);
                return body.body().materializePending();
            });
            body.loaded();
            checkGraft(body.node(), donor, AvatarAccessorySlot::kWeapon);
            CHECK(lookReady(body.body()));
        }
    }

    TEST_CASE("synchronous weapon and wing both settle before creation returns")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        const auto desc = descriptor();
        AvatarFixture fixture(desc, AvatarLoadMode::kSyncShared);
        REQUIRE(fixture.avatar().isReady());
        REQUIRE(appearanceReady(fixture.avatar()));
        CHECK(fixture.body().isVisible());
        CHECK_EQ(fixture.avatar().getChildrenCount(), 3U);
        for (const auto slot : {AvatarAccessorySlot::kWeapon, AvatarAccessorySlot::kWing})
        {
            const auto donor = SpineSkeletonCache::getInstance()->getOrCreate(desc.accessory(slot));
            REQUIRE(donor);
            auto* node = donorNode(fixture.avatar(), donor);
            REQUIRE(node);
            CHECK(node->isValid());
        }
    }

    TEST_CASE("first reveal follows the last outstanding accessory after body materialization")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        const auto desc = descriptor();
        auto withoutWing = appearance();
        withoutWing.baseFashion.erase(FashionPosition::kWing);
        AvatarDesc initial;
        REQUIRE(FashionResolver::resolve(withoutWing, initial));
        REQUIRE((initial.accessories == std::array<int32_t, 4>{14001, 0, 0, 0}));
        REQUIRE(initial.atlases == desc.atlases);
        REQUIRE(initial.skin == desc.skin);

        auto* cache = SpineSkeletonCache::getInstance();
        cache->clear();
        const auto weapon = cache->getOrCreate(initial.accessory(AvatarAccessorySlot::kWeapon));
        REQUIRE(weapon);
        AvatarFixture fixture(withoutWing, true, true);
        auto& avatar = fixture.avatar();
        REQUIRE(donorNode(avatar, weapon));
        until([] { return SpineBody::pendingResourceRequests() == 0; });
        REQUIRE_FALSE(bodyNode(avatar));
        // 身体数据已到，插入冷缓存翅膀后不推进调度器，先落地身体。
        REQUIRE(avatar.setAppearance(appearance()));
        auto completed = std::make_shared<MgSkeletonDataPtr>();
        cache->loadAsync(desc.accessory(AvatarAccessorySlot::kWing),
                         [completed](MgSkeletonDataPtr data) { *completed = std::move(data); });
        REQUIRE_FALSE(*completed);
        REQUIRE(avatar.materializePendingBody());
        auto* body = &fixture.body();
        REQUIRE(body->isValid());
        REQUIRE_FALSE(body->isVisible());
        REQUIRE_FALSE(avatar.isReady());
        REQUIRE_FALSE(appearanceReady(avatar));
        checkGraft(*body, weapon, AvatarAccessorySlot::kWeapon);

        bool removed = false;
        SUBCASE("removing the last pending donor reveals immediately")
        {
            removed = true;
            REQUIRE(avatar.setAppearance(withoutWing));
            CHECK(avatar.isReady());
            CHECK(body->isVisible());
            CHECK(appearanceReady(avatar));
        }
        SUBCASE("keeping the pending donor waits for its graft") {}
        // 同一在途队列中排在挂件之后的观察者，确保取消后的回调也已交付。
        until([&] { return static_cast<bool>(*completed); });
        REQUIRE(&fixture.body() == body);
        CHECK(avatar.isReady());
        CHECK(body->isVisible());
        CHECK(appearanceReady(avatar));
        CHECK_FALSE(avatar.hasSettledFailure());
        CHECK_EQ(avatar.getChildrenCount(), removed ? 2U : 3U);
        CHECK((donorNode(avatar, *completed) != nullptr) == !removed);
        checkGraft(*body, weapon, AvatarAccessorySlot::kWeapon);
        if (!removed)
            checkGraft(*body, *completed, AvatarAccessorySlot::kWing);
    }

    TEST_CASE("clearing a named skin restores the original empty skin slot attachments")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        auto desc = descriptor();
        const auto named = std::exchange(desc.skin, std::string{});
        BodyFixture body(desc);
        body.load();
        body.loaded();
        auto* skeleton = native(body.node()).getSkeleton();
        const auto* emptySkin = skeleton->skin;
        auto attachments = [&] {
            std::vector<const spAttachment*> result;
            for (int i = 0; i < skeleton->slotsCount; ++i)
                result.push_back(skeleton->slots[i]->attachment);
            return result;
        };
        const auto emptySlots = attachments();
        body.body().setLook(desc.atlases, named);
        selectedSkin(body.node(), named);
        REQUIRE(attachments() != emptySlots);
        body.body().setLook(desc.atlases, "");
        REQUIRE(native(body.node()).getSkeleton() == skeleton);
        CHECK(skeleton->skin == emptySkin);
        CHECK(attachments() == emptySlots);
        CHECK(lookReady(body.body()));
    }

    TEST_CASE("returning to applied A ignores late success and failure of B")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        const auto a = descriptor();
        auto b = originalAtlasDescriptor();
        SUBCASE("valid superseded atlas") {}
        SUBCASE("missing superseded atlas")
        {
            REQUIRE_FALSE(ax::FileUtils::getInstance()->isFileExist(kMissingAtlas));
            b.atlases = {kMissingAtlas};
        }
        BodyFixture body(a);
        body.load();
        body.loaded();
        body.body().setVisible(true);
        poseBody(body, a);
        until([] { return SpineBody::pendingResourceRequests() == 0; });
        const auto displayed = displayFacts(body.root());
        body.body().setLook(b.atlases, b.skin);
        REQUIRE_GT(SpineBody::pendingResourceRequests(), 0U);
        CHECK_FALSE(lookReady(body.body()));
        CHECK(displayFacts(body.root()) == displayed);
        body.body().setLook(a.atlases, a.skin);
        REQUIRE(lookReady(body.body()));
        const auto restored = displayFacts(body.root());
        until([] { return SpineBody::pendingResourceRequests() == 0; });
        CHECK_FALSE(body.body().hasSettledFailure());
        CHECK(lookReady(body.body()));
        CHECK(displayFacts(body.root()) == restored);
        CHECK(atlasPages(body.node()) == kFashionPages);
        selectedSkin(body.node(), a.skin);
        CHECK_EQ(body.callbacks(), 1);
    }

    TEST_CASE("same skeleton atlas replacement is ready only after application")
    {
        REQUIRE_MESSAGE((AppearanceQuery<Avatar> && LookQuery<SpineBody>),
                        "Missing const bool readiness queries on real Avatar and/or SpineBody");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        const auto initial = originalAtlasDescriptor();
        const auto requested = descriptor();
        SUBCASE("Avatar initial reveal does not certify a hot swap")
        {
            AvatarFixture avatar(initial);
            avatar.revealed();
            REQUIRE(atlasPages(avatar.body()) == std::vector<std::string>{kHeroPage});
            REQUIRE(appearanceReady(avatar.avatar()));
            auto* node = &avatar.body();
            auto* data = node->skeletonData();
            auto* atlas = data->nativeAtlas();
            REQUIRE(avatar.avatar().setAppearance(appearance()));
            REQUIRE(avatar.avatar().isReady());
            CHECK(&avatar.body() == node);
            CHECK(node->skeletonData() == data);
            CHECK(data->nativeAtlas() == atlas);
            CHECK_FALSE(appearanceReady(avatar.avatar()));
            until([&] { return atlasPages(*node) == kFashionPages; });
            selectedSkin(*node, requested.skin);
            CHECK(data->nativeAtlas() != atlas);
            CHECK(appearanceReady(avatar.avatar()));
        }
        SUBCASE("SpineBody requested atlas differs from the displayed atlas")
        {
            BodyFixture body(initial);
            body.load();
            body.loaded();
            auto* node = &body.node();
            auto* atlas = node->skeletonData()->nativeAtlas();
            REQUIRE(lookReady(body.body()));
            body.body().setLook(requested.atlases, requested.skin);
            CHECK(body.body().isReady());
            CHECK(body.body().node() == node);
            CHECK(node->skeletonData()->nativeAtlas() == atlas);
            CHECK_FALSE(lookReady(body.body()));
            until([&] { return atlasPages(*node) == kFashionPages; });
            selectedSkin(*node, requested.skin);
            CHECK(lookReady(body.body()));
            body.body().setLook(requested.atlases, requested.skin);
            CHECK(lookReady(body.body()));
        }
    }

    TEST_CASE("failed requested atlas preserves old display and recovery succeeds")
    {
        REQUIRE_MESSAGE((AppearanceQuery<Avatar> && LookQuery<SpineBody>),
                        "Missing const bool readiness queries on real Avatar and/or SpineBody");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        REQUIRE_FALSE(ax::FileUtils::getInstance()->isFileExist(kMissingAtlas));
        const auto desc = descriptor();
        BodyFixture body(desc);
        body.load();
        body.loaded();
        body.body().setVisible(true);
        poseBody(body, desc);
        auto* node = &body.node();
        auto* atlas = node->skeletonData()->nativeAtlas();
        const auto old = displayFacts(body.root());
        body.body().setLook({kMissingAtlas}, desc.skin);
        CHECK_FALSE(lookReady(body.body()));
        CHECK(displayFacts(body.root()) == old);
        // 独立真实加载回调证明该负输入确实失败；它不是原换装请求的完成通知。
        auto invalid = desc;
        invalid.atlases = {kMissingAtlas};
        BodyFixture failed(invalid);
        failed.load();
        until([&] { return failed.callbacks() == 1; });
        REQUIRE(failed.body().node() == nullptr);
        CHECK_FALSE(lookReady(failed.body()));
        CHECK_FALSE(lookReady(body.body()));
        CHECK(node->skeletonData()->nativeAtlas() == atlas);
        CHECK(node->isVisible());
        CHECK(displayFacts(body.root()) == old);
        const auto recovery = originalAtlasDescriptor();
        body.body().setLook(recovery.atlases, recovery.skin);
        CHECK_FALSE(lookReady(body.body()));
        until([&] { return atlasPages(*node) == std::vector<std::string>{kHeroPage}; });
        CHECK(body.body().node() == node);
        CHECK(node->isVisible());
        CHECK(lookReady(body.body()));
    }

    TEST_CASE("settled failed required accessory stays unready until replaced")
    {
        REQUIRE_MESSAGE((AppearanceQuery<Avatar> && LookQuery<SpineBody>),
                        "Missing const bool readiness queries on real Avatar and/or SpineBody");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        REQUIRE(conf::Config::instance().find<conf::ResSpineConfig>(kMissingAccessory) == nullptr);
        auto desc = descriptor();
        AvatarAccessorySlot slot = AvatarAccessorySlot::kWeapon;
        SUBCASE("required weapon failure") {}
        SUBCASE("required wing failure") { slot = AvatarAccessorySlot::kWing; }
        SUBCASE("optional halos are excluded only when decorations are disabled")
        {
            desc.setAccessory(AvatarAccessorySlot::kHaloBack, kMissingAccessory);
            desc.setAccessory(AvatarAccessorySlot::kHaloFront, kMissingAccessory);
            slot = AvatarAccessorySlot::kHaloBack;
        }
        const int32_t goodId = desc.accessory(slot);
        desc.setAccessory(slot, kMissingAccessory);
        AvatarFixture avatar(desc);
        avatar.revealed();
        REQUIRE(avatar.avatar().isReady());
        REQUIRE(avatar.body().isValid());
        CHECK(atlasPages(avatar.body()) == kFashionPages);
        // 初始 reveal 等待所有 settled，因此此时不是仅测仍在途的失败请求。
        CHECK_FALSE(appearanceReady(avatar.avatar()));
        if (slot == AvatarAccessorySlot::kHaloBack)
        {
            avatar.avatar().setDecorationsEnabled(false);
            CHECK(appearanceReady(avatar.avatar()));
            avatar.avatar().setDecorationsEnabled(true);
            CHECK_FALSE(appearanceReady(avatar.avatar()));
        }
        else
        {
            const auto donor = SpineSkeletonCache::getInstance()->getOrCreate(goodId);
            REQUIRE(donor);
            CHECK(donorNode(avatar.avatar(), donor) == nullptr);
        }
        auto* oldBody = &avatar.body();
        REQUIRE(avatar.avatar().setAppearance(appearance()));
        for (const auto donorId : {14001, 16101})
        {
            const auto donor = SpineSkeletonCache::getInstance()->getOrCreate(donorId);
            REQUIRE(donor);
            until([&] { return donorNode(avatar.avatar(), donor) != nullptr; });
            REQUIRE(donorNode(avatar.avatar(), donor)->isValid());
        }
        CHECK(&avatar.body() == oldBody);
        CHECK(avatar.avatar().isReady());
        CHECK(appearanceReady(avatar.avatar()));
        // 明确零资源的描述也不产生额外必需挂件。
        auto bare = descriptor();
        bare.accessories = {};
        AvatarFixture noAccessories(bare);
        noAccessories.revealed();
        CHECK_EQ(noAccessories.avatar().getChildrenCount(), 1U);
        CHECK(appearanceReady(noAccessories.avatar()));
    }

    TEST_CASE("missing requested skin stays unready without changing initial reveal")
    {
        REQUIRE_MESSAGE((AppearanceQuery<Avatar> && LookQuery<SpineBody>),
                        "Missing const bool readiness queries on real Avatar and/or SpineBody");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        const auto desc = descriptor();
        BodyFixture body(desc);
        body.load();
        body.loaded();
        selectedSkin(body.node(), desc.skin);
        REQUIRE_FALSE(body.node().skeletonData()->hasSkin(kMissingSkin));
        auto* oldSkin = native(body.node()).getSkeleton()->skin;
        body.body().setLook(desc.atlases, kMissingSkin);
        CHECK(body.body().isReady());
        CHECK(native(body.node()).getSkeleton()->skin == oldSkin);
        CHECK_FALSE(lookReady(body.body()));
        body.body().setLook(desc.atlases, kMissingSkin);
        CHECK_FALSE(lookReady(body.body()));
        body.body().setLook(desc.atlases, "");
        CHECK(lookReady(body.body()));
        body.body().setLook(desc.atlases, desc.skin);
        selectedSkin(body.node(), desc.skin);
        CHECK(lookReady(body.body()));

        auto invalid = desc;
        invalid.skin = kMissingSkin;
        AvatarFixture avatar(invalid);
        avatar.revealed();
        REQUIRE(avatar.avatar().isReady());
        CHECK_FALSE(avatar.body().skeletonData()->hasSkin(kMissingSkin));
        CHECK_FALSE(appearanceReady(avatar.avatar()));
        auto* node = &avatar.body();
        REQUIRE(avatar.avatar().setAppearance(appearance()));
        CHECK(&avatar.body() == node);
        selectedSkin(*node, desc.skin);
        CHECK(avatar.avatar().isReady());
        CHECK(appearanceReady(avatar.avatar()));
    }

    TEST_CASE("readiness queries preserve playback and presentation state")
    {
        REQUIRE_MESSAGE((AppearanceQuery<Avatar> && LookQuery<SpineBody>),
                        "Missing const bool readiness queries on real Avatar and/or SpineBody");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        const auto desc = descriptor();
        AvatarFixture avatar(appearance(), true, false);
        avatar.revealed();
        avatar.pose();
        avatar.avatar().setOpacity(77);
        avatar.avatar().setPresentationActive(false);
        BodyFixture body(desc);
        body.load();
        body.loaded();
        poseBody(body, desc);
        body.body().setPoseEnabled(false);
        body.body().setVisible(false);
        const auto avatarFacts = displayFacts(avatar.root());
        const auto bodyFacts = displayFacts(body.root());
        const auto callbacks = body.callbacks();
        for (int i = 0; i < 64; ++i)
        {
            CHECK(appearanceReady(avatar.avatar()));
            CHECK(lookReady(body.body()));
        }
        CHECK(displayFacts(avatar.root()) == avatarFacts);
        CHECK(displayFacts(body.root()) == bodyFacts);
        CHECK_EQ(body.callbacks(), callbacks);
        // 若查询错误地启用了休眠求姿态，后续正式 seek/applyClip 会暴露变化。
        const auto avatarPose = displayFacts(avatar.body());
        avatar.avatar().seek(200);
        CHECK(displayFacts(avatar.body()) == avatarPose);
        poseBody(body, desc, 200);
        CHECK(displayFacts(body.root()) == bodyFacts);
        avatar.avatar().setPresentationActive(true);
        CHECK(avatar.avatar().isVisible());
        CHECK(appearanceReady(avatar.avatar()));
        body.body().setPoseEnabled(true);
        poseBody(body, desc, 200);
        CHECK_FALSE(displayFacts(body.root()) == bodyFacts);
        CHECK(lookReady(body.body()));
    }

    TEST_CASE("superseded completion cannot satisfy the latest requested look")
    {
        REQUIRE_MESSAGE((AppearanceQuery<Avatar> && LookQuery<SpineBody>),
                        "Missing const bool readiness queries on real Avatar and/or SpineBody");
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        const auto initial = originalAtlasDescriptor();
        const auto latest = descriptor();
        SUBCASE("SpineBody initial completion cannot certify a newer atlas request")
        {
            bool readyAtOldCompletion = true;
            std::vector<std::string> pagesAtOldCompletion;
            BodyFixture body(initial);
            body.load([&] {
                pagesAtOldCompletion = atlasPages(body.node());
                readyAtOldCompletion = lookReady(body.body());
            });
            body.body().setLook(latest.atlases, latest.skin);
            REQUIRE_FALSE(lookReady(body.body()));
            until([&] { return body.callbacks() == 1; });
            CHECK(pagesAtOldCompletion == std::vector<std::string>{kHeroPage});
            CHECK_FALSE(readyAtOldCompletion);
            until([&] { return atlasPages(body.node()) == kFashionPages; });
            selectedSkin(body.node(), latest.skin);
            CHECK(lookReady(body.body()));
        }
        SUBCASE("latest invalid skin is not satisfied by successful old loading")
        {
            bool readyAtOldCompletion = true;
            BodyFixture body(initial);
            body.load([&] { readyAtOldCompletion = lookReady(body.body()); });
            body.body().setLook(latest.atlases, latest.skin);
            body.body().setLook(latest.atlases, kMissingSkin);
            until([&] { return body.callbacks() == 1 && atlasPages(body.node()) == kFashionPages; });
            CHECK_FALSE(readyAtOldCompletion);
            CHECK_FALSE(body.node().skeletonData()->hasSkin(kMissingSkin));
            CHECK_FALSE(lookReady(body.body()));
            body.body().setLook(latest.atlases, latest.skin);
            selectedSkin(body.node(), latest.skin);
            CHECK(lookReady(body.body()));
        }
        SUBCASE("Avatar appearance submitted before initial body completion")
        {
            AvatarFixture avatar(initial);
            REQUIRE_FALSE(avatar.avatar().isReady());
            REQUIRE(avatar.avatar().setAppearance(appearance()));
            CHECK_FALSE(appearanceReady(avatar.avatar()));
            avatar.revealed();
            until([&] { return atlasPages(avatar.body()) == kFashionPages; });
            selectedSkin(avatar.body(), latest.skin);
            CHECK(appearanceReady(avatar.avatar()));
        }
    }
}

#endif  // RUNTIME_IN_AXMOL
