#include "doctest/doctest.h"

#include "mugen/render/battle/AvatarPresenter.h"

#if defined(RUNTIME_IN_AXMOL) && MG_SPINE_USE_3_4

#    include "PresenterFixtureReady.h"

#    include "mugen/avatar/AvatarAccessoryRules.h"
#    include "mugen/avatar/AvatarPaths.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/CharacterClassRules.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/render/spine/InnerSpine34Animation.h"
#    include "mugen/render/spine/SpineSkeletonCache.h"
#    include "spine_3_4/SkeletonAnimation.h"

#    include <algorithm>
#    include <chrono>
#    include <cmath>
#    include <memory>
#    include <optional>
#    include <string_view>
#    include <thread>

namespace
{
using namespace mugen;

constexpr float kRenderDelta = 1.0f / 64.0f;
constexpr int kLogicalPoseMs = 100;

// 控制台测试入口同样加载真实图形设备、生产配置和动作数据。
bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("AvatarWarningClock", ax::Rect(0, 0, 1136, 640));
        if (!view)
            return false;
        director->setRenderView(view);
        view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    }
    auto& config = conf::Config::instance();
    auto& assets = *AvatarAssetCache::getInstance();
    return (config.loaded() || config.load("/mugen/config/config.bin")) &&
           (assets.isLoaded() || assets.load("/mugen/config/avatar.bin"));
}

// 断言只读公开视图，测试装配写入的组件不作为 Presenter 的旁路输入。
sim::VisualEntityView visual(const sim::World& world, Entity entity)
{
    std::vector<sim::VisualEntityView> views;
    sim::view::collectVisualEntities(world, views);
    const auto found = std::find_if(views.begin(), views.end(), [entity](const auto& view) {
        return view.entity == entity;
    });
    REQUIRE(found != views.end());
    return *found;
}

// 从正式显示树读取真实 Spine 轨道，能发现自动调度与手动步进叠加。
float trackSeconds(MgSkeletonAnimation& skeleton)
{
    REQUIRE_EQ(skeleton.getChildrenCount(), 1U);
    auto* inner = dynamic_cast<InnerSpine34Animation*>(skeleton.getChildren().front());
    REQUIRE(inner);
    auto* track = inner->getCurrent(0);
    REQUIRE(track);
    return track->time;
}

// 根据职业层级找到身体或独立挂件，不读取 Avatar 的私有状态。
MgSkeletonAnimation* avatarPart(Avatar& avatar, int zOrder)
{
    for (auto* child : avatar.getChildren())
        if (child->getLocalZOrder() == zOrder)
            if (auto* skeleton = dynamic_cast<MgSkeletonAnimation*>(child))
                return skeleton;
    return nullptr;
}

// 武器和翅膀可以同层；用已绑定的共享数据身份核对，不能只按 z-order 误认同一个节点。
MgSkeletonAnimation* avatarAccessory(Avatar& avatar, int32_t resourceId)
{
    const auto data = SpineSkeletonCache::getInstance()->getOrCreate(resourceId);
    REQUIRE(data);
    for (auto* child : avatar.getChildren())
        if (auto* skeleton = dynamic_cast<MgSkeletonAnimation*>(child); skeleton && skeleton->skeletonDataPtr() == data)
            return skeleton;
    return nullptr;
}

// 按部位与职业选择真实翅膀资源，不从编号推断资源关系。
int32_t wingResource()
{
    const auto& config = conf::Config::instance();
    const auto& rows = config.table<conf::FashionConfig>();
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
        return row.position == static_cast<int32_t>(FashionPosition::kWing) &&
               (row.occupation == 0 || row.occupation == static_cast<int32_t>(CharacterClass::kSwordman)) &&
               row.spineUiId > 0 && config.find<conf::ResSpineConfig>(row.spineUiId);
    });
    REQUIRE(found != rows.end());
    return found->spineUiId;
}

// 只装配渲染边界夹具：同一个 World 的哈希和动作时间在渲染循环中保持不变。
class ClockFixture
{
public:
    ClockFixture()
    {
        sim::WorldSetup setup;
        setup.mode = sim::WorldMode::Battle;
        setup.roomId = 2010101;
        REQUIRE(m_world.init(setup));
        m_world.ecs().singleton<sim::RoomState>().roomId = setup.roomId;
        m_presenter.setEntityLayer(m_root);
        m_root.onEnter();
        setWarning(true);
    }

    ~ClockFixture()
    {
        m_presenter.clear();
        m_root.removeAllChildren();
        m_root.onExit();
        presenter_fixture::pumpCancelledCallbacks();
    }

    // raw 只删除公开视图中的动作文件，覆盖生产支持的直接 Spine 路径。
    Entity addRole(bool raw, bool wing = false)
    {
        const int32_t roleId = *character_class::defaultRoleId(CharacterClass::kSwordman);
        const auto spine = AvatarPaths::resolveRoleSpine(roleId);
        REQUIRE(spine.valid);
        const Entity entity = add(sim::SpawnKind::Role, roleId,
                                  raw ? "" : AvatarPaths::motionFileFromSpine(spine.skeleton), "stand");
        if (!raw && wing)
        {
            FashionAppearance appearance;
            appearance.roleId = roleId;
            appearance.baseFashion[FashionPosition::kWing] = wingResource();
            REQUIRE(m_presenter.setEntityAppearance(entity.value, appearance));
        }
        return entity;
    }

    // 使用已有 Spine 回归夹具的真实特效，分别覆盖复合与原始非角色时钟。
    Entity addEffect(bool raw)
    {
        const auto& rows = conf::Config::instance().table<conf::battle::EffectDef>();
        const auto found = std::find_if(rows.begin(), rows.end(), [](const auto& row) {
            return AvatarPaths::resolveSpine(row.resSpineId).skeleton ==
                   "/mugen/spine/effect/tx_lilimu_pugong.skel";
        });
        REQUIRE(found != rows.end());
        return add(sim::SpawnKind::Effect, found->id,
                   raw ? "" : "/mugen/motion/effect/tx_lilimu_pugong.motion", "0");
    }

    // 明确组装逻辑进度，不在渲染代码中添加模拟写入口。
    void setFrame(uint64_t frame) { m_world.ecs().singleton<sim::WorldClock>().frame = frame; }
    void setWorldDelta(Fixed dtMs)
    {
        auto& clock = m_world.ecs().singleton<sim::WorldClock>();
        clock.dtMs = dtMs;
        clock.dtSec = dtMs / Fixed::fromInt(1000);
    }
    void setTime(Entity entity, int timeMs)
    {
        m_world.ecs().get<sim::MotionStateComponent>(entity).timeMs = Fixed::fromInt(timeMs);
    }
    void setExactTime(Entity entity, Fixed timeMs)
    {
        m_world.ecs().get<sim::MotionStateComponent>(entity).timeMs = timeMs;
    }
    void setMotion(Entity entity, const std::string& motion, int timeMs)
    {
        m_world.ecs().get<sim::MotionStateComponent>(entity).motionName = motion;
        setTime(entity, timeMs);
    }
    void setRaw(Entity entity, bool raw)
    {
        auto& motion = m_world.ecs().get<sim::MotionStateComponent>(entity);
        motion.motionFile = raw ? "" : AvatarPaths::motionFileFromSpine(
            AvatarPaths::resolveRoleSpine(visual(m_world, entity).configId).skeleton);
    }
    void setPaused(Entity entity, bool paused) { m_world.ecs().get<sim::PauseComponent>(entity).paused = paused; }
    void setWarning(bool active, uint64_t startFrame = 10)
    {
        auto& warning = m_world.ecs().singleton<sim::RoomState>().warning;
        warning.phase = active ? sim::BossWarningPhase::BossBlocking : sim::BossWarningPhase::Inactive;
        warning.startFrame = startFrame;
        warning.durationFrames = 180;
        setFrame(startFrame + 1);
    }

    void present(float delta) { m_presenter.present(m_world, 1.0f, delta); }
    void render(float delta)
    {
        ax::Director::getInstance()->getScheduler()->update(delta);
        present(delta);
    }

    // 零 delta 排空异步回调，加载等待本身不能给角色增加一段警告时间。
    void ready(Entity entity)
    {
        REQUIRE_MESSAGE(presenter_fixture::waitForAppearances(m_root, [this] { present(0.0f); }),
                        "Current fixture appearances did not become ready");
        // 就绪后仍须按实体最终坐标证明身体存在。
        (void)body(entity);
    }

    // 身体坐标来自公开视图；共享 tier 中的锚点与影子不能被误认作身体。
    ax::Node& body(Entity entity)
    {
        const auto view = visual(m_world, entity);
        const auto& config = conf::Config::instance();
        const int tier = view.kind == sim::VisualEntityKind::Role
            ? config.get<conf::battle::RoleDef>(view.configId).tier
            : config.get<conf::battle::EffectDef>(view.configId).tier;
        const auto& offset = view.kind == sim::VisualEntityKind::Role
            ? config.get<conf::battle::RoleDef>(view.configId).spineRelativePosition
            : config.get<conf::battle::EffectDef>(view.configId).spineRelativePosition;
        const float x = view.position.x.toFloatForRender() + (offset.empty() ? 0.0f : offset[0]);
        for (auto* child : m_presenter.sharedTierLayer(tier).getChildren())
            if (std::abs(child->getPositionX() - x) < 0.001f &&
                (dynamic_cast<Avatar*>(child) || dynamic_cast<MgSkeletonAnimation*>(child)))
                return *child;
        FAIL("Entity body was not created");
        return m_root;
    }

    float bodyMs(Entity entity)
    {
        auto& node = body(entity);
        if (auto* avatar = dynamic_cast<Avatar*>(&node))
            return static_cast<float>(avatar->getCurrentTimeMs());
        return trackSeconds(static_cast<MgSkeletonAnimation&>(node)) * 1000.0f;
    }
    sim::World& world() { return m_world; }
    AvatarPresenter& presenter() { return m_presenter; }
    ax::Node& root() { return m_root; }

private:
    // 每个实体使用独立坐标，测试可以只通过显示树确定其节点。
    Entity add(sim::SpawnKind kind, int32_t configId, const std::string& motionFile, const std::string& motionName)
    {
        const Entity entity = m_world.ecs().create();
        sim::IdentityComponent identity;
        identity.kind = kind;
        identity.configId = configId;
        identity.born.frame = sim::view::worldFrame(m_world);
        m_world.ecs().add(entity, identity);
        sim::TransformComponent transform;
        transform.position.x = Fixed::fromInt(m_nextX);
        transform.position.z = Fixed::fromInt(100);
        m_nextX += 300;
        m_world.ecs().add(entity, transform);
        sim::MotionStateComponent motion;
        motion.motionFile = motionFile;
        motion.motionName = motionName;
        motion.timeMs = Fixed::fromInt(kLogicalPoseMs);
        m_world.ecs().add(entity, motion);
        m_world.ecs().add(entity, sim::PauseComponent{});
        return entity;
    }

    sim::World m_world;            // 仅由用例显式改变的模拟输入。
    ax::Node m_root;               // 已进入场景树，使自动调度回归能够被检测。
    AvatarPresenter m_presenter;   // 正式生产表现入口。
    int m_nextX = 200;             // 夹具分配的显示坐标。
};

// 只排空身体资源回调，不调用 present。超时仅用于防止资源故障挂住测试。
void drainBodyRequests()
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (SpineBody::pendingResourceRequests() && std::chrono::steady_clock::now() < deadline)
    {
        ax::Director::getInstance()->getScheduler()->update(0.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE_EQ(SpineBody::pendingResourceRequests(), 0U);
}

// 与真实换装就绪用例共用剑士帽子，改变身体图集，挂件保持不变。
FashionAppearance swordLook(bool custom)
{
    FashionAppearance look;
    look.roleId = *character_class::defaultRoleId(CharacterClass::kSwordman);
    if (custom)
        look.baseFashion[FashionPosition::kHat] = 101011;
    return look;
}

// 从实际绑定的身体页确认换装落地，排除仅修改请求描述的情况。
bool hasBodyPage(Avatar& avatar, std::string_view path)
{
    auto* body = avatarPart(avatar, AvatarAccessoryRules::kBodyZOrder);
    REQUIRE(body);
    auto* atlas = static_cast<spAtlas*>(body->skeletonData()->nativeAtlas());
    REQUIRE(atlas);
    for (auto* page = atlas->pages; page; page = page->next)
    {
        REQUIRE(page->texturePath);
        if (std::string_view(page->texturePath) == path)
            return true;
    }
    return false;
}

bool wearsCustomHat(Avatar& avatar)
{
    return hasBodyPage(avatar, "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_heizhishi_cap.png");
}

// 先登记全体预算。已有壳全部就绪并不能证明后排已创建。
std::vector<Entity> addRemotes(ClockFixture& fixture, size_t count)
{
    std::vector<Entity> roles;
    for (size_t i = 0; i < count; ++i)
    {
        const Entity role = fixture.addRole(false);
        fixture.presenter().setTownRemotePresentation(role, {TownRemoteDetail::Full, true});
        roles.push_back(role);
    }
    return roles;
}

// 仅计复合角色的身体，排除未实体化的壳、独立挂件和直接 Spine。
size_t compositeBodies(ClockFixture& fixture)
{
    const auto tier = conf::Config::instance().get<conf::battle::RoleDef>(swordLook(false).roleId).tier;
    size_t bodies = 0;
    for (auto* child : fixture.presenter().sharedTierLayer(tier).getChildren())
        if (auto* avatar = dynamic_cast<Avatar*>(child); avatar && avatarPart(*avatar, AvatarAccessoryRules::kBodyZOrder))
            ++bodies;
    return bodies;
}

// 从实体的最终坐标取得已就绪的复合角色。
Avatar& readyAvatar(ClockFixture& fixture, Entity role)
{
    auto* avatar = dynamic_cast<Avatar*>(&fixture.body(role));
    REQUIRE(avatar);
    REQUIRE(avatar->currentAppearanceReady());
    return *avatar;
}
}  // namespace

TEST_SUITE("AvatarWarningClock")
{
    TEST_CASE("remote requests and materialization are independent of ordinary roles and local rejection feedback")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ClockFixture fixture;
        fixture.setWarning(false);
        const auto roles = addRemotes(fixture, 3);
        const Entity ordinary = fixture.addRole(true);
        const Entity self = fixture.addRole(true);
        fixture.world().ecs().add(self, sim::RoleStateComponent{});
        auto& presenter = fixture.presenter();
        presenter.setFollowEntity(self);
        drainBodyRequests();
        fixture.present(0.0f);
        CHECK_EQ(SpineBody::pendingResourceRequests(), 1U);
        REQUIRE(presenter.presentationReady());
        CHECK_FALSE(presenter.hasSettledFailure());
        CHECK(fixture.body(ordinary).isVisible());
        auto& local = fixture.body(self);
        const float x = local.getPositionX();
        REQUIRE(visual(fixture.world(), self).roleActivity == sim::VisualRoleActivity::Idle);
        sim::PresentationEvent rejected;
        rejected.entity = self;
        rejected.payload = sim::CastRejected{sim::InputKey::Attack};
        presenter.consumeVisualEffect(rejected);
        fixture.present(0.02f);
        CHECK_EQ(local.getPositionX(), doctest::Approx(x - 4.0f));
        CHECK_EQ(SpineBody::pendingResourceRequests(), 2U);
        fixture.present(0.0f);
        CHECK_EQ(SpineBody::pendingResourceRequests(), roles.size());

        // 同批数据全部回投，允许挂件尚未就绪，直接计数新挂载的身体骨架。
        drainBodyRequests();
        for (size_t expected = 0; expected <= roles.size(); ++expected)
        {
            if (expected != 0)
                fixture.present(0.0f);
            CHECK_EQ(compositeBodies(fixture), expected);
            CHECK(presenter.presentationReady());
        }
        fixture.ready(roles.back());
    }

    TEST_CASE("remote refits and first appearances share one request while a pending body can materialize")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ClockFixture fixture;
        const auto existing = addRemotes(fixture, 2);
        fixture.present(0.0f);
        fixture.present(0.0f);
        fixture.ready(existing.back());
        const Entity pending = addRemotes(fixture, 1).front();
        fixture.present(0.0f);
        drainBodyRequests();
        const Entity newcomer = addRemotes(fixture, 1).front();
        for (const Entity role : existing)
            REQUIRE(fixture.presenter().setEntityAppearance(role.value, swordLook(true)));

        // 已回投的壳可消耗实体化额度，同时两个换装与一个新壳竞争请求额度。
        REQUIRE_EQ(compositeBodies(fixture), existing.size());
        for (size_t pass = 1; pass <= 3; ++pass)
        {
            fixture.present(0.0f);
            CHECK_EQ(SpineBody::pendingResourceRequests(), pass);
            CHECK_EQ(compositeBodies(fixture), existing.size() + 1);
        }
        fixture.ready(newcomer);
        CHECK_FALSE(wearsCustomHat(readyAvatar(fixture, pending)));
        for (const Entity role : existing)
            CHECK(wearsCustomHat(readyAvatar(fixture, role)));
    }

    TEST_CASE("simultaneous remote refits share the request budget and keep old bodies following the world")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ClockFixture fixture;
        fixture.setWarning(false);
        const auto roles = addRemotes(fixture, 3);
        for (size_t i = 0; i < roles.size(); ++i)
            fixture.present(0.0f);
        fixture.ready(roles.back());
        drainBodyRequests();
        std::vector<Avatar*> avatars;
        std::vector<ax::Vec2> positions;
        for (const Entity role : roles)
        {
            auto& avatar = readyAvatar(fixture, role);
            REQUIRE_FALSE(wearsCustomHat(avatar));
            avatars.push_back(&avatar);
            positions.push_back(avatar.getPosition());
            REQUIRE(fixture.presenter().setEntityAppearance(role.value, swordLook(true)));
            auto& position = fixture.world().ecs().get<sim::TransformComponent>(role).position;
            position.x += Fixed::fromInt(40);
            position.z += Fixed::fromInt(20);
        }
        CHECK_EQ(SpineBody::pendingResourceRequests(), 0U);
        fixture.setFrame(sim::view::worldFrame(fixture.world()) + 1);
        // 不泵调度器，使每次提交的在途增量与本次 present 一一对应。
        for (size_t pass = 1; pass <= roles.size(); ++pass)
        {
            fixture.present(0.0f);
            CHECK_EQ(SpineBody::pendingResourceRequests(), pass);
            CHECK(fixture.presenter().presentationReady());
            for (size_t i = 0; i < roles.size(); ++i)
            {
                auto& avatar = *avatars[i];
                REQUIRE(avatar.getParent());
                CHECK(avatar.isVisible());
                auto* body = avatarPart(avatar, AvatarAccessoryRules::kBodyZOrder);
                REQUIRE(body);
                CHECK(body->isVisible());
                CHECK_FALSE(wearsCustomHat(avatar));
                CHECK_EQ(avatar.getPositionX(), doctest::Approx(positions[i].x + 40.0f));
                CHECK_EQ(avatar.getPositionY(), doctest::Approx(positions[i].y + 20.0f));
            }
        }
        drainBodyRequests();
        for (size_t i = 0; i < roles.size(); ++i)
            fixture.present(0.0f);
        for (const Entity role : roles)
            CHECK(wearsCustomHat(readyAvatar(fixture, role)));
    }

    TEST_CASE("G6-B1 superseded remote B cannot publish while the next request belongs to another remote")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        const auto a = swordLook(false);
        const auto b = swordLook(true);
        auto firstB = b;
        int32_t wing = 0;
        SUBCASE("late successful atlas") {}
        SUBCASE("late failed atlas")
        {
            // 只保留配置中缺文件的帽子。合并图集允许跳过缺页，不能混入有效的默认页。
            for (auto slot : {FashionPosition::kBody, FashionPosition::kClothes, FashionPosition::kSkin,
                              FashionPosition::kHair, FashionPosition::kFace})
                firstB.baseFashion[slot] = 0;
            firstB.baseFashion[FashionPosition::kHat] = 104031;
            // 对照请求必须先在途、后失败，避免资源补齐后把成功路径当成失败覆盖。
            ClockFixture control;
            const Entity role = addRemotes(control, 1).front();
            control.ready(role);
            drainBodyRequests();
            auto& avatar = readyAvatar(control, role);
            REQUIRE(control.presenter().setEntityAppearance(role.value, firstB));
            control.present(0.0f);
            REQUIRE_EQ(SpineBody::pendingResourceRequests(), 1U);
            REQUIRE_FALSE(avatar.hasSettledFailure());
            drainBodyRequests();
            REQUIRE(avatar.hasSettledFailure());
        }
        SUBCASE("late last accessory with body already applied")
        {
            // R1 的 B 只增加一件翅膀，使它必然是最后一个部件，无需猜测两个工作线程的顺序。
            firstB = a;
            wing = wingResource();
            firstB.baseFashion[FashionPosition::kWing] = wing;
            SpineSkeletonCache::getInstance()->purgeUnused();
        }

        ClockFixture fixture;
        const auto roles = addRemotes(fixture, 2);
        fixture.present(0.0f);
        fixture.present(0.0f);
        fixture.ready(roles.back());
        drainBodyRequests();
        auto& first = readyAvatar(fixture, roles.front());
        auto& second = readyAvatar(fixture, roles.back());
        REQUIRE(hasBodyPage(second, "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_chushi_cap.png"));
        REQUIRE_FALSE(wearsCustomHat(second));
        const auto checkA = [&] {
            REQUIRE(first.getParent());
            CHECK(first.isVisible());
            auto* body = avatarPart(first, AvatarAccessoryRules::kBodyZOrder);
            REQUIRE(body);
            CHECK(body->isVisible());
            CHECK(hasBodyPage(first, "/mugen/spine/fashion/shenyue/rw_sy_taozhuang_chushi_cap.png"));
            CHECK_FALSE(wearsCustomHat(first));
            CHECK_FALSE(first.hasSettledFailure());
            CHECK_EQ(compositeBodies(fixture), 2U);
        };
        checkA();
        auto& presenter = fixture.presenter();
        REQUIRE(presenter.setEntityAppearance(roles.front().value, firstB));
        fixture.present(0.0f);
        const size_t firstRequests = wing ? 0U : 1U;
        REQUIRE_EQ(SpineBody::pendingResourceRequests(), firstRequests);
        REQUIRE_FALSE(first.currentAppearanceReady());
        REQUIRE(second.currentAppearanceReady());
        checkA();

        // 同键等待者在 Avatar 的挂件回调之后执行。同步命中缓存无法证明迟到，必须拒绝。
        auto wingResult = std::make_shared<std::optional<MgSkeletonDataPtr>>();
        if (wing)
        {
            SpineSkeletonCache::getInstance()->loadAsync(wing, [wingResult](MgSkeletonDataPtr data) {
                *wingResult = std::move(data);
            });
            REQUIRE_FALSE(wingResult->has_value());
        }
        REQUIRE(presenter.setEntityAppearance(roles.front().value, a));
        REQUIRE(presenter.setEntityAppearance(roles.back().value, b));
        REQUIRE_EQ(SpineBody::pendingResourceRequests(), firstRequests);
        fixture.present(0.0f);
        REQUIRE_EQ(SpineBody::pendingResourceRequests(), firstRequests + 1);
        REQUIRE_FALSE(second.currentAppearanceReady());
        checkA();

        // 第三次 present 会处理 R1 的 A，可能掩盖旧 B 的短暂提交。这里只泵回调。
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while ((SpineBody::pendingResourceRequests() || (wing && !wingResult->has_value())) &&
               std::chrono::steady_clock::now() < deadline)
        {
            ax::Director::getInstance()->getScheduler()->update(0.0f);
            checkA();
            if (wingResult->has_value())
            {
                REQUIRE(wingResult->value());
                for (auto* child : first.getChildren())
                    if (auto* part = dynamic_cast<MgSkeletonAnimation*>(child))
                        if (part->skeletonDataPtr() == wingResult->value())
                            CHECK_FALSE(part->isVisible());
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE_EQ(SpineBody::pendingResourceRequests(), 0U);
        if (wing)
            REQUIRE(wingResult->has_value());
        CHECK(second.currentAppearanceReady());
        CHECK(wearsCustomHat(second));
        fixture.present(0.0f);
        CHECK_EQ(SpineBody::pendingResourceRequests(), 0U);
        checkA();
        CHECK(first.currentAppearanceReady());
        if (wing)
            CHECK(avatarAccessory(first, wing) == nullptr);
        CHECK(wearsCustomHat(readyAvatar(fixture, roles.back())));
    }

    TEST_CASE("continuous front refits cannot starve a queued rear outfit")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ClockFixture fixture;
        const auto roles = addRemotes(fixture, 3);
        for (size_t i = 0; i < roles.size(); ++i)
            fixture.present(0.0f);
        fixture.ready(roles.back());
        auto& rear = readyAvatar(fixture, roles.back());
        REQUIRE_FALSE(wearsCustomHat(rear));
        // 前两名持续交替提交，覆盖两轮请求与实体化机会。每轮先等上一批资源返回。
        for (size_t pass = 0; pass < 2 * roles.size(); ++pass)
        {
            drainBodyRequests();
            for (size_t i = 0; i + 1 < roles.size(); ++i)
                REQUIRE(fixture.presenter().setEntityAppearance(roles[i].value, swordLook(pass % 2 == 0)));
            if (pass == 0)
                REQUIRE(fixture.presenter().setEntityAppearance(roles.back().value, swordLook(true)));
            fixture.present(0.0f);
            CHECK_LE(SpineBody::pendingResourceRequests(), 1U);
        }
        CHECK(wearsCustomHat(readyAvatar(fixture, roles.back())));
    }

    TEST_CASE("stale nonzero role appearance cannot replace a known identity or its queued look")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ClockFixture fixture;
        const Entity role = fixture.addRole(false);
        SUBCASE("remote") { fixture.presenter().setTownRemotePresentation(role, {TownRemoteDetail::Full, true}); }
        SUBCASE("ordinary") {}
        fixture.ready(role);
        auto& avatar = readyAvatar(fixture, role);
        auto* body = avatarPart(avatar, AvatarAccessoryRules::kBodyZOrder);
        REQUIRE(body);
        auto stale = swordLook(false);
        stale.roleId = *character_class::defaultRoleId(CharacterClass::kRanger);
        REQUIRE_GT(stale.roleId, 0);
        REQUIRE_NE(stale.roleId, visual(fixture.world(), role).configId);
        REQUIRE(fixture.presenter().setEntityAppearance(role.value, swordLook(true)));
        (void)fixture.presenter().setEntityAppearance(role.value, stale);
        fixture.present(0.0f);
        CHECK(avatarPart(avatar, AvatarAccessoryRules::kBodyZOrder) == body);
        fixture.ready(role);
        CHECK(wearsCustomHat(readyAvatar(fixture, role)));
    }

    TEST_CASE("role bodies advance once while world time is frozen and effects retain their own clocks")
    {
        bool raw = false;
        SUBCASE("composite body weapon and wings") {}
        SUBCASE("raw role Spine") { raw = true; }
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ClockFixture fixture;
        const Entity role = fixture.addRole(raw, !raw);
        const Entity effect = fixture.addEffect(false);
        const Entity rawEffect = fixture.addEffect(true);
        fixture.ready(role);
        REQUIRE(sim::view::readBossWarning(fixture.world()).blocking);
        REQUIRE_EQ(fixture.bodyMs(role), doctest::Approx(kLogicalPoseMs));
        auto* avatar = dynamic_cast<Avatar*>(&fixture.body(role));
        std::vector<std::pair<MgSkeletonAnimation*, float>> parts;
        if (avatar)
        {
            REQUIRE_GT(avatar->durationMs(), kLogicalPoseMs + 125);
            const auto& avatarClass = conf::Config::instance().get<conf::AvatarClassConfig>(
                static_cast<int32_t>(CharacterClass::kSwordman));
            for (const int32_t resourceId : {avatarClass.defaultWeapon, wingResource()})
            {
                auto* part = avatarAccessory(*avatar, resourceId);
                REQUIRE(part);
                REQUIRE(part->isVisible());
                parts.emplace_back(part, trackSeconds(*part));
            }
            REQUIRE(parts.front().first != parts.back().first);
            auto* body = avatarPart(*avatar, AvatarAccessoryRules::kBodyZOrder);
            REQUIRE(body);
            parts.emplace_back(body, trackSeconds(*body));
        }
        // 地图逻辑慢放不成为角色警告绘制时钟；挂件也只吃一份 render delta。
        fixture.setWorldDelta(sim::view::logicDtMs() / Fixed::fromInt(4));
        const auto hash = fixture.world().hash();
        const auto roleView = visual(fixture.world(), role);
        const auto effectView = visual(fixture.world(), effect);
        const float effectMs = fixture.bodyMs(effect);
        const float rawEffectMs = fixture.bodyMs(rawEffect);
        for (int frame = 0; frame < 8; ++frame)
            fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(kLogicalPoseMs + 125).epsilon(0.0001));
        for (const auto& [part, before] : parts)
            CHECK_EQ(trackSeconds(*part) - before, doctest::Approx(0.125f).epsilon(0.0001));
        CHECK_EQ(fixture.bodyMs(effect), doctest::Approx(effectMs));
        CHECK_EQ(fixture.bodyMs(rawEffect) - rawEffectMs, doctest::Approx(125.0f).epsilon(0.0001));
        CHECK_EQ(fixture.world().hash(), hash);
        CHECK(visual(fixture.world(), role).timeMs == roleView.timeMs);
        CHECK(visual(fixture.world(), effect).timeMs == effectView.timeMs);

        fixture.setWorldDelta(sim::view::logicDtMs());
        fixture.setFrame(sim::view::worldFrame(fixture.world()) + 1);
        fixture.setTime(effect, 200);
        fixture.present(0.0f);
        CHECK_EQ(fixture.bodyMs(effect), doctest::Approx(200.0f));
        fixture.setFrame(sim::view::worldFrame(fixture.world()) + 1);
        fixture.setTime(effect, 233);
        fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(effect), doctest::Approx(215.0f));
    }

    TEST_CASE("observed role keeps its displayed phase on warning entry and anchors on unlock")
    {
        bool raw = false;
        SUBCASE("composite body weapon and wings") {}
        SUBCASE("raw role Spine") { raw = true; }
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ClockFixture fixture;
        fixture.setWarning(false);
        const Entity role = fixture.addRole(raw, !raw);
        fixture.ready(role);

        // 正常纠偏允许身体在一逻辑帧范围内领先；暂停组更新不能把已显示的身体倒拨。
        fixture.setFrame(sim::view::worldFrame(fixture.world()) + 1);
        fixture.setTime(role, 133);
        fixture.present(0.0f);
        for (int frame = 0; frame < 4; ++frame)
            fixture.render(kRenderDelta);
        const float shownMs = fixture.bodyMs(role);
        REQUIRE_GT(shownMs, 133.0f);
        const auto beforeEntry = visual(fixture.world(), role);
        std::vector<std::pair<MgSkeletonAnimation*, float>> parts;
        if (auto* avatar = dynamic_cast<Avatar*>(&fixture.body(role)))
        {
            REQUIRE_GT(avatar->durationMs(), shownMs + 125.0f);
            const auto& avatarClass = conf::Config::instance().get<conf::AvatarClassConfig>(
                static_cast<int32_t>(CharacterClass::kSwordman));
            for (const int32_t resourceId : {avatarClass.defaultWeapon, wingResource()})
            {
                auto* part = avatarAccessory(*avatar, resourceId);
                REQUIRE(part);
                REQUIRE(part->isVisible());
                parts.emplace_back(part, trackSeconds(*part));
            }
            REQUIRE(parts.front().first != parts.back().first);
            auto* body = avatarPart(*avatar, AvatarAccessoryRules::kBodyZOrder);
            REQUIRE(body);
            parts.emplace_back(body, trackSeconds(*body));
        }

        fixture.setWarning(true, sim::view::worldFrame(fixture.world()));
        REQUIRE(sim::view::readBossWarning(fixture.world()).blocking);
        const auto hash = fixture.world().hash();
        fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(shownMs + (raw ? 15.625f : 16.0f)));
        for (int frame = 1; frame < 8; ++frame)
            fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(shownMs + 125.0f).epsilon(0.0001));
        for (const auto& [part, before] : parts)
            CHECK_EQ(trackSeconds(*part) - before, doctest::Approx(0.125f).epsilon(0.0001));
        CHECK_EQ(fixture.world().hash(), hash);
        const auto afterEntry = visual(fixture.world(), role);
        CHECK(afterEntry.timeMs == beforeEntry.timeMs);
        CHECK(afterEntry.motionName == beforeEntry.motionName);
        CHECK(afterEntry.entryId == beforeEntry.entryId);
        CHECK(afterEntry.loop == beforeEntry.loop);

        // 保持帧号与逻辑姿态不回退，单独验证解除警告本身要求一次逻辑定位。
        fixture.setWarning(false, sim::view::readBossWarning(fixture.world()).startFrame);
        const auto unlockedHash = fixture.world().hash();
        fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(133.0f));
        CHECK_EQ(fixture.world().hash(), unlockedHash);
    }

    TEST_CASE("unlock seeks once then normal logical correction and ordinary hitstop resume")
    {
        bool raw = false;
        SUBCASE("composite") {}
        SUBCASE("raw Spine") { raw = true; }
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ClockFixture fixture;
        const Entity role = fixture.addRole(raw);
        fixture.ready(role);
        fixture.render(0.125f);
        REQUIRE_EQ(fixture.bodyMs(role), doctest::Approx(225.0f));
        fixture.setWarning(false);
        fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(kLogicalPoseMs));
        fixture.setFrame(sim::view::worldFrame(fixture.world()) + 1);
        fixture.setTime(role, 133);
        fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(raw ? 115.625f : 115.0f));
        fixture.setPaused(role, true);
        fixture.setFrame(sim::view::worldFrame(fixture.world()) + 1);
        fixture.present(0.0f);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(133.0f));
        const float stopped = fixture.bodyMs(role);
        const auto hash = fixture.world().hash();
        for (int frame = 0; frame < 8; ++frame)
            fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(stopped));
        CHECK_EQ(fixture.world().hash(), hash);
    }

    TEST_CASE("action change same-frame rewind identity change and map release reanchor to logical pose")
    {
        bool raw = false;
        SUBCASE("composite") {}
        SUBCASE("raw Spine") { raw = true; }
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ClockFixture fixture;
        const Entity role = fixture.addRole(raw);
        fixture.ready(role);
        fixture.render(0.125f);
        fixture.setMotion(role, "walk", 40);
        fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(40.0f));
        fixture.render(kRenderDelta);
        CHECK_GT(fixture.bodyMs(role), 50.0f);
        fixture.setExactTime(role, "40.75"_fx);
        fixture.present(0.0f);
        fixture.setExactTime(role, "40.25"_fx);
        fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(raw ? 40.25f : 40.0f));
        fixture.setTime(role, 20);
        fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(20.0f));
        fixture.render(kRenderDelta);
        CHECK_GT(fixture.bodyMs(role), 30.0f);
        fixture.setWarning(true, 20);
        fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(20.0f));
        fixture.setRaw(role, !raw);
        fixture.ready(role);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(20.0f));
        fixture.render(0.125f);
        CHECK_GT(fixture.bodyMs(role), 100.0f);
        fixture.presenter().releaseMapNodes();
        fixture.presenter().setEntityLayer(fixture.root());
        fixture.ready(role);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(20.0f));
        fixture.render(kRenderDelta);
        CHECK_GT(fixture.bodyMs(role), 30.0f);
    }

    TEST_CASE("late snapshot newborn and observed rollback use logical anchors rather than invented warning age")
    {
        bool raw = false;
        SUBCASE("composite") {}
        SUBCASE("raw Spine") { raw = true; }
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ClockFixture fixture;
        const Entity role = fixture.addRole(raw);
        fixture.setFrame(30);
        ByteBuffer snapshot;
        fixture.world().serialize(snapshot);
        const auto hash = fixture.world().hash();
        fixture.ready(role);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(kLogicalPoseMs));
        fixture.render(0.125f);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(225.0f));

        // 相同公开事实无法识别同帧恢复；本地连续观察保留相位，新的 Presenter 选择逻辑姿态。
        snapshot.resetPosition();
        REQUIRE(fixture.world().deserialize(snapshot));
        fixture.render(kRenderDelta);
        CHECK_GT(fixture.bodyMs(role), 230.0f);
        ClockFixture restored;
        snapshot.resetPosition();
        REQUIRE(restored.world().deserialize(snapshot));
        restored.ready(role);
        CHECK_EQ(restored.bodyMs(role), doctest::Approx(kLogicalPoseMs));
        CHECK_EQ(restored.world().hash(), hash);

        fixture.setFrame(31);
        fixture.render(kRenderDelta);
        snapshot.resetPosition();
        REQUIRE(fixture.world().deserialize(snapshot));
        fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(kLogicalPoseMs));
        fixture.render(kRenderDelta);
        CHECK_GT(fixture.bodyMs(role), 110.0f);
        CHECK_EQ(fixture.world().hash(), hash);
        const Entity newborn = fixture.addRole(raw);
        fixture.ready(newborn);
        CHECK_EQ(fixture.bodyMs(newborn), doctest::Approx(kLogicalPoseMs));
        fixture.render(kRenderDelta);
        CHECK_GT(fixture.bodyMs(newborn), 110.0f);
    }

    TEST_CASE("reduced warning bodies keep their pose budget and hidden bodies do not advance")
    {
        bool raw = false;
        SUBCASE("composite") {}
        SUBCASE("raw Spine") { raw = true; }
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        ClockFixture fixture;
        const Entity role = fixture.addRole(raw);
        fixture.presenter().setTownRemotePresentation(role, {TownRemoteDetail::Reduced, false});
        fixture.ready(role);
        const float initial = fixture.bodyMs(role);
        for (int frame = 0; frame < 3; ++frame)
            fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(initial));
        fixture.render(kRenderDelta);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(initial + (raw ? 62.5f : 62.0f)));
        fixture.presenter().setTownRemotePresentation(role, {TownRemoteDetail::Hidden, false});
        const float hidden = fixture.bodyMs(role);
        fixture.render(0.25f);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(hidden));
        fixture.presenter().setTownRemotePresentation(role, {TownRemoteDetail::Reduced, false});
        fixture.ready(role);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(kLogicalPoseMs));
        fixture.setWarning(false);
        fixture.render(0.0625f);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(kLogicalPoseMs));
        fixture.setTime(role, 180);
        fixture.setFrame(sim::view::worldFrame(fixture.world()) + 1);
        fixture.render(0.0625f);
        CHECK_EQ(fixture.bodyMs(role), doctest::Approx(180.0f));
    }
}

#endif
