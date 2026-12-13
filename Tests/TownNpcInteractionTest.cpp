#include "doctest/doctest.h"
#include "mugen/sim/town/TownCommands.h"

#include "ui/town/TownNpcInteraction.h"

#ifdef RUNTIME_IN_AXMOL

#    include "WidgetTestContext.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/BattleConst.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/render/battle/AvatarPresenter.h"
#    include "mugen/render/spine/MgSkeletonAnimation.h"
#    include "mugen/sim/World.h"
#    include "ui/input/InputFocus.h"
#    include "ui/town/NpcInteractionData.h"
#    include "ui/widgets/common/VirtualJoystick.h"

#    include <algorithm>
#    include <cstddef>
#    include <cstring>
#    include <utility>

namespace
{
using namespace mugen;
using namespace mugen::sim;
using namespace gameui;
using namespace fairygui;

constexpr std::string_view kInteractionText =
    R"({"names":{"15":"  名字  "},"speech":{},"chat":{"100":"甲$乙","101":"另一句话"}})";
constexpr std::string_view kInteractionFunctions =
    R"({"functions":{"1":{"name":"装备","openLevel":1,"subsystems":[]},"2":{"name":"装扮","openLevel":1,"subsystems":[]},"23":{"name":"宠物","openLevel":5,"subsystems":[]},"32":{"name":"技能","openLevel":0,"subsystems":[]},"128":{"name":"武装","openLevel":1,"subsystems":[]}}})";

bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("TownNpcInteraction", ax::Rect(0, 0, 1136, 640));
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

class InputCameraAccess final : public ax::Camera
{
public:
    static ax::Camera* current() { return _visitingCamera; }
    static void set(ax::Camera* camera) { _visitingCamera = camera; }
};

class InputCameraScope
{
public:
    explicit InputCameraScope(ax::Camera& camera) : m_previous(InputCameraAccess::current())
    {
        auto* director = ax::Director::getInstance();
        director->pushMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);
        director->pushMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        director->loadMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION, camera.getViewProjectionMatrix());
        director->loadIdentityMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        InputCameraAccess::set(&camera);
    }
    ~InputCameraScope()
    {
        InputCameraAccess::set(m_previous);
        auto* director = ax::Director::getInstance();
        director->popMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        director->popMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);
    }

private:
    ax::Camera* m_previous;
};

// 只接管动画完成时机；显示、输入、正文和关闭通知仍使用正式组件。
class ControlledDialogue : public NpcDialogue
{
public:
    using NpcDialogue::NpcDialogue;
    void finishHide()
    {
        auto done = std::move(m_done);
        REQUIRE(done);
        done();
    }
    PortraitCallback portraitCompletion;

protected:
    void doHideAnimation(std::function<void()> done) override { m_done = std::move(done); }
    void requestPortrait(int32_t, PortraitCallback callback) override { portraitCompletion = std::move(callback); }
    void onDestroy() override
    {
        portraitCompletion = {};
        m_done = {};
        NpcDialogue::onDestroy();
    }

private:
    std::function<void()> m_done;
};

class ControlledOverlay : public UIWidget
{
public:
    ControlledOverlay() { m_options.hasBackground = true; }
    void finishHide()
    {
        auto done = std::move(m_done);
        REQUIRE(done);
        done();
    }

protected:
    void doHideAnimation(std::function<void()> done) override { m_done = std::move(done); }
    void onDestroy() override { m_done = {}; }

private:
    std::function<void()> m_done;
};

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

// 三个定点坐标逐一精确比较，不经浮点转换或容差。
void checkPosition(const FixedVec3& actual, const FixedVec3& expected)
{
    CHECK_EQ(actual.x.raw, expected.x.raw);
    CHECK_EQ(actual.y.raw, expected.y.raw);
    CHECK_EQ(actual.z.raw, expected.z.raw);
}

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

// 隔离配置只改变交互类型和明确的测试路由，不更改共享配置或生成物。
bool interactionConfig(conf::Config& config, int32_t type, const std::vector<int32_t>& route, bool closeLevelGate)
{
    conf::ConfigArchive archive;
#    define MG_COPY_INTERACTION_TABLE(kind, Type, Key) archive.kind = conf::Config::instance().table<conf::Type>();
    MG_CONFIG_TABLES(MG_COPY_INTERACTION_TABLE)
#    undef MG_COPY_INTERACTION_TABLE
    const auto npc = std::find_if(archive.npc.begin(), archive.npc.end(), [](const auto& row) { return row.id == 15; });
    if (npc == archive.npc.end())
        return false;
    npc->npcType = type;
    npc->systemId = route;
    npc->chatText = {0, -1, 100, 101, 99999};
    npc->closeSystemPx = {closeLevelGate ? 1 : 0, 0};
    mugen::ByteBuffer buffer;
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

class InteractionFixture
{
private:
    gameui::test::WidgetTestContext m_appContext;

public:
    explicit InteractionFixture(int32_t type = 1, std::vector<int32_t> route = {0}, bool closeLevelGate = false)
    {
        REQUIRE(ensureResources());
        m_appContext.create();
        m_previousRoot = GRoot::getInstance();
        m_previousForcedRoot = GRoot::_forceRefInst;
        m_previousCamera = InputCameraAccess::current();
        m_previousSampler = InputFocus::sampler();
        m_root = m_previousRoot;
        if (!m_root)
        {
            m_scene = ax::Scene::create();
            m_root = GRoot::create(m_scene.get());
            m_scene->onEnter();
        }
        auto* scene = m_root->displayObject()->getScene();
        REQUIRE(scene);
        m_camera = scene->getDefaultCamera();
        m_processor = m_root->getInputProcessor();
        m_worldNode = ax::Node::create();
        scene->addChild(m_worldNode);
        m_avatars.setEntityLayer(*m_worldNode);
        REQUIRE(interactionConfig(m_config, type, route, closeLevelGate));
        m_town.id = 41;
        m_town.npcIds = {15};
        m_town.npcSlots = {23};
        m_town.npcPosX = {700};
        m_town.npcPosZ = {220};
        REQUIRE(m_npcs.setup(m_town, m_config, m_avatars));
        WorldSetup setup;
        setup.mode = WorldMode::Town;
        setup.roomId = 41;
        PlayerSetup player;
        player.slot         = 0;
        player.roleId       = 101;
        player.level        = 1;
        player.clickRunMode = ClickRunMode::Run;
        setup.players.push_back(player);
        REQUIRE(world.init(setup));
        m_hero = town::spawnTownRole(world, 101, 1, {Fixed::fromInt(300), {}, Fixed::fromInt(220)}, 1, 0);
        REQUIRE_NE(m_hero.value, 0U);
        std::string error;
        REQUIRE(data.load(kInteractionText, kInteractionFunctions, error));
        m_townUi = GComponent::create();
        m_townUi->setSize(m_root->getWidth(), m_root->getHeight());
        m_root->addChild(m_townUi);
        m_background = GComponent::create();
        m_background->setSize(m_townUi->getWidth(), m_townUi->getHeight());
        m_background->setOpaque(true);
        m_townUi->addChild(m_background);
        m_uiLayer = GComponent::create();
        m_uiLayer->setSize(m_root->getWidth(), m_root->getHeight());
        m_root->addChild(m_uiLayer);
        ui.init(nullptr, m_uiLayer);

        TownNpcInteractionServices services;
        services.townActive = [this] { return m_active && m_townUi->isVisible(); };
        services.overlayPresent = [this](const UIWidget* excluded) { return m_localOverlay || ui.hasRenderedWidget(excluded); };
        services.uiSequence = [this] { return ui.openSequence(); };
        services.logicFrame = [this] { return view::worldFrame(world); };
        const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(101);
        const Fixed step = role.velocity * conf::kRunRate * view::logicDtMs();
        services.maxLogicStep = {step, step * conf::kZRate};
        services.pick = [this](const ax::Vec2& point) { return m_npcs.pick(point); };
        services.query = [this](const TownNpcHandle& handle) { return m_npcs.query(handle); };
        services.targets = [this] { return m_npcs.targets(); };
        services.touching = [this](const TownNpcHandle& handle, const VisualEntityView& hero) {
            const auto contact = m_npcs.queryContact(handle, hero);
            return contact && contact->touching;
        };
        services.setPressed = [this](std::optional<TownNpcHandle> handle) {
            m_pressed = handle;
            m_npcs.setPressed(std::move(handle));
        };
        services.random = [](int32_t minimum, int32_t maximum) { return minimum <= 0 && maximum >= 0 ? 0 : minimum; };
        services.dialogue = [this](int32_t id) {
            ++dialogueRequests;
            return makeTownNpcDialogue(m_config.get<conf::NpcConfig>(id), data,
                                        [](int32_t, int32_t maximum) { return maximum; });
        };
        services.levelGateBeforeDialogue = [this](int32_t id) {
            return m_config.get<conf::NpcConfig>(id).closeSystemPx.front() > 0;
        };
        services.feature = [this](int32_t id) {
            ++featureQueries;
            return data.resolve(m_config.get<conf::NpcConfig>(id).systemId, roleLevel);
        };
        services.openDialogue = [this](NpcDialogueParams params) -> std::weak_ptr<NpcDialogue> {
            ++dialoguesOpened;
            dialogueOpenFrame = view::worldFrame(world);
            lastText = params.text;
            lastName = params.name;
            lastPortrait = params.portraitResourceId;
            lateClose = params.onClosed;
            m_dialogue = ui.open<ControlledDialogue>(std::move(params));
            return m_dialogue;
        };
        services.openFeature = [this](FeatureId feature) {
            CHECK_FALSE(ui.hasRenderedWidget());
            openedFeatures.push_back(feature);
        };
        services.feedback = [this](std::string message) {
            CHECK_FALSE(ui.hasRenderedWidget());
            if (const auto dialogue = m_dialogue.lock())
                CHECK(dialogue->getState() == UIState::Hidden);
            feedbackMessages.push_back(std::move(message));
        };
        interaction = std::make_shared<TownNpcInteraction>(std::move(services));
        interaction->bindPointer(*m_background);
        interaction->initializeContacts(hero());
        InputFocus::setSampler(&sampler);
        const std::weak_ptr<TownNpcInteraction> weak = interaction;
        InputFocus::setReleaseCallback(&sampler, [weak] {
            if (const auto owner = weak.lock())
                owner->cancel();
        });
        InputCameraAccess::set(m_previousCamera);
    }

    ~InteractionFixture()
    {
        interaction->shutdown();
        m_joystick.release();
        ui.closeAll();
        lateClose = {};
        m_dialogue.reset();
        interaction.reset();
        m_npcs.clear();
        m_avatars.clear();
        m_worldNode->removeFromParent();
        m_townUi->removeFromParent();
        m_uiLayer->removeFromParent();
        if (InputFocus::sampler() == &sampler)
            InputFocus::setSampler(m_previousSampler);
        if (m_scene)
        {
            m_scene->onExit();
            m_root->displayObject()->removeFromParent();
        }
        m_root.reset();
        m_scene.reset();
        m_appContext.clearAutoreleasedObjects();
        GRoot::_forceRefInst = m_previousForcedRoot;
        InputCameraAccess::set(m_previousCamera);
        CHECK(GRoot::getInstance() == m_previousRoot);
    }

    VisualEntityView hero() const
    {
        std::vector<VisualEntityView> entities;
        view::collectVisualEntities(world, entities);
        const auto found = std::find_if(entities.begin(), entities.end(), [this](const auto& item) { return item.entity == m_hero; });
        REQUIRE(found != entities.end());
        return *found;
    }

    MgSkeletonAnimation& body(int32_t slot = 23)
    {
        auto* body = dynamic_cast<MgSkeletonAnimation*>(findNode(*m_worldNode, fmt::format("town_npc_{}", slot)));
        REQUIRE(body);
        return *body;
    }
    ax::Vec2 bodyPoint(int32_t slot = 23)
    {
        auto& skeleton = body(slot);
        const auto bounds = skeleton.getBoundingBox();
        return skeleton.convertToWorldSpace({bounds.getMidX(), bounds.getMidY()});
    }
    void begin(ax::Touch& finger, int id, ax::Vec2 point)
    {
        InputCameraScope camera(*m_camera);
        const auto physical = ax::Director::getInstance()->convertToUI(point);
        finger.setTouchInfo(id, physical.x, physical.y);
        REQUIRE(m_processor->touchDown(&finger, nullptr));
    }
    void end(ax::Touch& finger, ax::Vec2 point)
    {
        InputCameraScope camera(*m_camera);
        const auto physical = ax::Director::getInstance()->convertToUI(point);
        finger.setTouchInfo(finger.getID(), physical.x, physical.y);
        m_processor->touchUp(&finger, nullptr);
    }
    void click(int32_t slot = 23)
    {
        ax::Touch finger;
        const auto point = bodyPoint(slot);
        begin(finger, 1, point);
        end(finger, point);
    }
    void tick(int count = 1)
    {
        for (int index = 0; index < count; ++index)
        {
            FrameInput frame;
            frame.frame = view::worldFrame(world) + 1;
            if (const auto input = interaction->sample(hero(), sampler, true))
            {
                CHECK(isValidPlayerInput(*input, m_previousHeld));
                m_previousHeld = input->held;
                emitted.push_back(*input);
                frame.players.push_back(*input);
            }
            CHECK(isValidFrameInput(frame));
            world.tick(frame);
            const auto targets = m_npcs.targets();
            if (!targets.empty())
            {
                const auto contact = m_npcs.queryContact(targets.front().handle, hero());
                if (contact && contact->touching && !firstContactFrame)
                    firstContactFrame = view::worldFrame(world);
            }
            interaction->observeContacts(hero());
            m_npcs.present(1.0f / 30.0f);
        }
    }
    void reachDialogue()
    {
        for (int frame = 0; frame < 300 && dialoguesOpened == 0; ++frame)
            tick();
        REQUIRE_EQ(dialoguesOpened, 1);
    }
    void moveHero(int32_t x, int32_t z = 220)
    {
        town::setTownEntityPosition(world, m_hero, {Fixed::fromInt(x), {}, Fixed::fromInt(z)});
    }
    void replace()
    {
        REQUIRE(m_npcs.setup(m_town, m_config, m_avatars));
        interaction->refreshBoundary();
    }
    void secondPlacement(int32_t x = 400)
    {
        m_town.npcIds.push_back(15);
        m_town.npcSlots.push_back(37);
        m_town.npcPosX.push_back(x);
        m_town.npcPosZ.push_back(220);
        REQUIRE(m_npcs.setup(m_town, m_config, m_avatars));
        interaction->initializeContacts(hero());
    }
    std::shared_ptr<ControlledDialogue> dialogue()
    {
        auto dialogue = m_dialogue.lock();
        REQUIRE(dialogue);
        return dialogue;
    }
    bool pressed() const { return m_pressed.has_value(); }
    void localOverlay(bool visible) { m_localOverlay = visible; interaction->refreshBoundary(); }
    void hideTown() { m_townUi->setVisible(false); interaction->refreshBoundary(); }
    void showTown() { m_townUi->setVisible(true); interaction->refreshBoundary(); }
    void joystickOverBody()
    {
        m_pad = GComponent::create();
        m_pad->setSize(100, 100);
        const auto position = m_root->worldToRoot(bodyPoint()) - ax::Vec2(50, 50);
        m_pad->setPosition(position.x, position.y);
        m_townUi->addChild(m_pad);
        auto* area = GComponent::create();
        area->name = "touchArea";
        area->setSize(100, 100);
        area->setOpaque(true);
        m_pad->addChild(area);
        auto* thumb = GComponent::create();
        thumb->name = "thumb";
        thumb->setSize(20, 20);
        thumb->setPosition(40, 40);
        thumb->setTouchable(false);
        m_pad->addChild(thumb);
        REQUIRE(m_joystick.bind(m_pad, [this](DirectionKey key, bool down) {
            sampler.setDirectionKey(key, down, InputSource::Touch);
        }));
    }

    World world;
    InputSampler sampler;
    NpcInteractionData data;
    UIManager ui;
    std::shared_ptr<TownNpcInteraction> interaction;
    std::vector<PlayerInput> emitted;
    std::vector<FeatureId> openedFeatures;
    std::vector<std::string> feedbackMessages;
    std::function<void(bool)> lateClose;
    std::string lastText;
    std::string lastName;
    int32_t lastPortrait = 0;
    int32_t roleLevel = 10;
    std::optional<uint64_t> firstContactFrame;
    uint64_t dialogueOpenFrame = 0;
    int dialogueRequests = 0;
    int dialoguesOpened = 0;
    int featureQueries = 0;

private:
    GRoot* m_previousRoot = nullptr;
    GRoot* m_previousForcedRoot = nullptr;
    ax::Camera* m_previousCamera = nullptr;
    InputSampler* m_previousSampler = nullptr;
    ax::RefPtr<ax::Scene> m_scene;
    ax::RefPtr<GRoot> m_root;
    ax::Camera* m_camera = nullptr;
    InputProcessor* m_processor = nullptr;
    ax::Node* m_worldNode = nullptr;
    GComponent* m_townUi = nullptr;
    GComponent* m_background = nullptr;
    GComponent* m_uiLayer = nullptr;
    GComponent* m_pad = nullptr;
    AvatarPresenter m_avatars;
    TownNpcPresenter m_npcs;
    conf::Config m_config;
    conf::TownConfig m_town;
    Entity m_hero;
    std::weak_ptr<ControlledDialogue> m_dialogue;
    std::optional<TownNpcHandle> m_pressed;
    VirtualJoystick m_joystick;
    InputKeyMask m_previousHeld = InputKey::None;
    bool m_active = true;
    bool m_localOverlay = false;
};
}  // namespace

TEST_SUITE("TownNpcInteraction")
{
    TEST_CASE("real background routing owns one pointer and only an inside release selects")
    {
        InteractionFixture fixture;
        ax::Touch first;
        ax::Touch second;
        const auto point = fixture.bodyPoint();
        fixture.begin(first, 1, point);
        REQUIRE(fixture.pressed());
        CHECK_EQ(shownIntensity(fixture.body()), doctest::Approx(1.2f));
        fixture.begin(second, 2, point);
        fixture.end(second, point);
        CHECK(fixture.pressed());
        fixture.end(first, point + ax::Vec2(300, 0));
        CHECK_FALSE(fixture.pressed());
        CHECK_EQ(shownIntensity(fixture.body()), doctest::Approx(1.0f));
        fixture.tick(90);
        CHECK_EQ(fixture.dialoguesOpened, 0);
        fixture.click();
        fixture.reachDialogue();
        CHECK_EQ(fixture.lastText, "另一句话");
        CHECK_EQ(fixture.lastName, "  名字  ");
        CHECK_EQ(fixture.lastPortrait, conf::Config::instance().get<conf::NpcConfig>(15).npcExpression);
    }

    TEST_CASE("cancelled capture and a replaced presenter cannot invoke the original body")
    {
        InteractionFixture fixture;
        ax::Touch finger;
        const auto point = fixture.bodyPoint();
        fixture.begin(finger, 1, point);
        REQUIRE(fixture.pressed());
        fixture.interaction->cancel();
        fixture.end(finger, point);
        fixture.tick(60);
        CHECK_EQ(fixture.dialoguesOpened, 0);
        fixture.begin(finger, 1, point);
        fixture.replace();
        CHECK_FALSE(fixture.pressed());
        CHECK_EQ(shownIntensity(fixture.body()), doctest::Approx(1.0f));
        fixture.end(finger, fixture.bodyPoint());
        fixture.tick(60);
        CHECK_EQ(fixture.dialoguesOpened, 0);
        CHECK_EQ(fixture.dialogueRequests, 0);
        fixture.click();
        fixture.reachDialogue();
    }

    TEST_CASE("joystick hit target wins over a body beneath it")
    {
        InteractionFixture fixture;
        fixture.joystickOverBody();
        ax::Touch finger;
        const auto point = fixture.bodyPoint();
        fixture.begin(finger, 1, point + ax::Vec2(35, 0));
        CHECK_FALSE(fixture.pressed());
        CHECK(fixture.sampler.direction() == InputDirection::Right);
        fixture.tick(3);
        fixture.end(finger, point + ax::Vec2(35, 0));
        CHECK(fixture.sampler.direction() == InputDirection::Neutral);
        fixture.tick(60);
        CHECK_EQ(fixture.dialoguesOpened, 0);
    }

    TEST_CASE("visible and hiding overlays cancel movement and keep background clicks blocked")
    {
        InteractionFixture fixture;
        fixture.click();
        fixture.tick(10);
        auto overlay = fixture.ui.open<ControlledOverlay>().lock();
        REQUIRE(overlay);
        fixture.interaction->refreshBoundary();
        fixture.tick();
        const auto stopped = fixture.hero().position;
        overlay->close();
        CHECK_FALSE(fixture.ui.hasVisibleWidget());
        CHECK(fixture.ui.hasRenderedWidget());
        CHECK(fixture.ui.getTopRenderedWidget() == overlay.get());
        fixture.click();
        fixture.tick(20);
        checkPosition(fixture.hero().position, stopped);
        CHECK_EQ(fixture.dialoguesOpened, 0);
        overlay->finishHide();
        CHECK_FALSE(fixture.ui.hasRenderedWidget());
        CHECK(fixture.ui.getTopRenderedWidget() == nullptr);
        fixture.tick(20);
        checkPosition(fixture.hero().position, stopped);
    }

    TEST_CASE("actual 30Hz world movement uses legal ordinary input and stops for one settled dialogue")
    {
        InteractionFixture fixture;
        const auto start = fixture.hero().position;
        const auto hash = fixture.world.hash();
        fixture.click();
        CHECK_EQ(fixture.world.hash(), hash);
        fixture.tick(3);
        checkPosition(fixture.hero().position, start);
        fixture.reachDialogue();
        REQUIRE_GT(fixture.hero().position.x.raw, start.x.raw);
        CHECK_EQ(fixture.dialogueRequests, 1);
        REQUIRE(fixture.firstContactFrame.has_value());
        CHECK_EQ(fixture.dialogueOpenFrame - *fixture.firstContactFrame, 15U);
        REQUIRE_FALSE(fixture.emitted.empty());
        CHECK(std::any_of(fixture.emitted.begin(), fixture.emitted.end(), [](const auto& input) {
            return input.direction != InputDirection::Neutral;
        }));
        CHECK(fixture.emitted.back().direction == InputDirection::Neutral);
        const auto stop = fixture.hero().position;
        const auto movement = view::readTownMovement(fixture.world, view::playerEntity(fixture.world, 0));
        CHECK(movement.valid);
        checkPosition(movement.position, stop);
        CHECK_FALSE(movement.moving);
        fixture.tick(90);
        checkPosition(fixture.hero().position, stop);
        CHECK_EQ(fixture.dialoguesOpened, 1);
        CHECK(fixture.openedFeatures.empty());
    }

    TEST_CASE("Talk1 and TalkToSystem3 require a click even when the hero walks into contact")
    {
        for (const int32_t type : {1, 3})
        {
            InteractionFixture fixture(type, {2});
            fixture.sampler.setDirectionKey(DirectionKey::Right, true, InputSource::Keyboard, 101);
            fixture.tick(30);
            fixture.sampler.setDirectionKey(DirectionKey::Right, false, InputSource::Keyboard, 101);
            fixture.tick();
            CHECK_EQ(fixture.dialoguesOpened, 0);
            CHECK(fixture.openedFeatures.empty());
            fixture.click();
            fixture.reachDialogue();
            fixture.tick(20);
            CHECK_EQ(fixture.dialoguesOpened, 1);
        }
    }

    TEST_CASE("System2 ignores clicks and opens once per actual entry until exit and reentry")
    {
        InteractionFixture fixture(2, {2});
        fixture.click();
        fixture.tick(10);
        CHECK_EQ(fixture.dialoguesOpened, 0);
        CHECK(fixture.openedFeatures.empty());
        fixture.moveHero(700);
        fixture.tick(20);
        REQUIRE_EQ(fixture.openedFeatures.size(), 1U);
        CHECK(fixture.openedFeatures.front() == FeatureId::Dress);
        fixture.tick(20);
        CHECK_EQ(fixture.openedFeatures.size(), 1U);
        fixture.moveHero(300);
        fixture.tick();
        fixture.moveHero(700);
        fixture.tick();
        CHECK_EQ(fixture.openedFeatures.size(), 2U);
    }

    TEST_CASE("wrong placement contact does not settle the selected occurrence")
    {
        InteractionFixture fixture;
        fixture.secondPlacement();
        fixture.click(23);
        fixture.tick(8);
        CHECK_EQ(fixture.dialoguesOpened, 0);
        fixture.reachDialogue();
        CHECK_GT(fixture.hero().position.x.raw, Fixed::fromInt(400).raw);
        CHECK_EQ(fixture.dialoguesOpened, 1);
    }

    TEST_CASE("manual direction and focus loss cancel automated movement without synthetic touch owners")
    {
        InteractionFixture fixture;
        fixture.click();
        fixture.tick(5);
        const auto beforeManual = fixture.hero().position;
        const auto firstManualInput = fixture.emitted.size();
        fixture.sampler.setDirectionKey(DirectionKey::Left, true, InputSource::Keyboard, 101);
        fixture.tick();
        REQUIRE_EQ(fixture.emitted.size(), firstManualInput + 1);
        CHECK(fixture.emitted.back().direction == InputDirection::Left);
        for (int frame = 0; frame < 3; ++frame)
        {
            fixture.sampler.setDirectionKey(DirectionKey::Left, true, InputSource::Keyboard, 101);
            fixture.tick();
        }
        for (std::size_t index = firstManualInput; index < fixture.emitted.size(); ++index)
            CHECK(fixture.emitted[index].direction == InputDirection::Left);
        const auto afterManualHold = fixture.hero().position;
        CHECK((afterManualHold.x.raw != beforeManual.x.raw || afterManualHold.z.raw != beforeManual.z.raw));
        fixture.sampler.setDirectionKey(DirectionKey::Left, false, InputSource::Keyboard, 101);
        fixture.tick();
        REQUIRE_FALSE(fixture.emitted.empty());
        CHECK(fixture.emitted.back().direction == InputDirection::Neutral);
        const auto manualStop = fixture.hero().position;
        fixture.tick(5);
        checkPosition(fixture.hero().position, manualStop);
        fixture.localOverlay(true);
        fixture.tick();
        CHECK(fixture.sampler.direction() == InputDirection::Neutral);
        fixture.localOverlay(false);
        fixture.click();
        fixture.tick(5);
        InputFocus::releaseHeld();
        fixture.tick();
        CHECK(fixture.emitted.back().direction == InputDirection::Neutral);
        const auto stopped = fixture.hero().position;
        fixture.tick(50);
        checkPosition(fixture.hero().position, stopped);
        CHECK_EQ(fixture.dialoguesOpened, 0);
    }

    TEST_CASE("local correction entry retry hidden screen and shutdown invalidate pending ready state")
    {
        for (int cancellation = 0; cancellation < 4; ++cancellation)
        {
            InteractionFixture fixture;
            fixture.click();
            fixture.tick(5);
            if (cancellation == 0)
            {
                fixture.interaction->cancel();
                fixture.moveHero(700);
            }
            else if (cancellation == 1)
                fixture.interaction->cancel();
            else if (cancellation == 2)
            {
                fixture.hideTown();
                fixture.showTown();
            }
            else
                fixture.interaction->shutdown();
            fixture.tick(50);
            CHECK_EQ(fixture.dialoguesOpened, 0);
            CHECK(fixture.openedFeatures.empty());
        }
    }

    TEST_CASE("completion routes one feature only after Hidden while close never routes")
    {
        for (const bool completed : {false, true})
        {
            InteractionFixture fixture(3, {2});
            fixture.click();
            fixture.reachDialogue();
            auto dialogue = fixture.dialogue();
            if (completed)
            {
                dialogue->advance();
                CHECK(dialogue->getState() == UIState::Visible);
                dialogue->advance();
            }
            else
                dialogue->cancel();
            CHECK(dialogue->getState() == UIState::Hiding);
            CHECK(fixture.ui.hasRenderedWidget());
            CHECK(fixture.openedFeatures.empty());
            dialogue->finishHide();
            CHECK(dialogue->getState() == UIState::None);
            CHECK_EQ(fixture.openedFeatures.size(), completed ? 1U : 0U);
            fixture.lateClose(true);
            CHECK_EQ(fixture.openedFeatures.size(), completed ? 1U : 0U);
        }
    }

    TEST_CASE("intervening UI town hide replacement and teardown reject late completed callbacks")
    {
        for (int cancellation = 0; cancellation < 4; ++cancellation)
        {
            InteractionFixture fixture(3, {2});
            fixture.click();
            fixture.reachDialogue();
            auto dialogue = fixture.dialogue();
            dialogue->reveal();
            dialogue->advance();
            if (cancellation == 0)
            {
                auto overlay = fixture.ui.open<ControlledOverlay>().lock();
                REQUIRE(overlay);
                overlay->close();
                overlay->finishHide();
            }
            else if (cancellation == 1)
                fixture.hideTown();
            else if (cancellation == 2)
                fixture.replace();
            else
                fixture.interaction->shutdown();
            dialogue->finishHide();
            fixture.lateClose(true);
            CHECK(fixture.openedFeatures.empty());
        }
    }

    TEST_CASE("late portrait delivery cannot reopen an abandoned dialogue")
    {
        InteractionFixture fixture(3, {2});
        fixture.click();
        fixture.reachDialogue();
        auto dialogue = fixture.dialogue();
        auto portrait = dialogue->portraitCompletion;
        REQUIRE(portrait);
        fixture.interaction->cancel();
        dialogue->finishHide();
        portrait(&fixture.body());
        fixture.lateClose(true);
        CHECK(dialogue->getState() == UIState::None);
        CHECK(fixture.openedFeatures.empty());
        CHECK_EQ(fixture.dialoguesOpened, 1);
    }

    TEST_CASE("locked unsupported argument and current zero routes never fabricate a feature")
    {
        for (const auto& route : {std::vector<int32_t>{0}, {1}, {2, 0}, {23}})
        {
            InteractionFixture fixture(3, route);
            fixture.roleLevel = 1;
            fixture.click();
            fixture.reachDialogue();
            auto dialogue = fixture.dialogue();
            dialogue->reveal();
            dialogue->advance();
            dialogue->finishHide();
            CHECK(fixture.openedFeatures.empty());
        }
        const auto& config = conf::Config::instance();
        for (const int32_t townId : {41, 42})
            for (const int32_t npcId : config.get<conf::TownConfig>(townId).npcIds)
            {
                const auto& npc = config.get<conf::NpcConfig>(npcId);
                REQUIRE_EQ(npc.systemId.size(), 1U);
                CHECK_EQ(npc.systemId.front(), 0);
            }
    }

    TEST_CASE("unavailable function feedback waits for Hidden and is consumed exactly once")
    {
        const std::pair<std::vector<int32_t>, std::string_view> cases[] = {
            {{23}, "宠物将在角色达到5级后开放"},
            {{32}, "该功能暂未开放"},
            {{1}, "暂时无法使用此功能"},
            {{2, 0}, "暂时无法使用此功能"},
            {{99999}, "暂时无法使用此功能"},
        };
        for (const auto& [route, message] : cases)
        {
            InteractionFixture fixture(3, route);
            fixture.roleLevel = 1;
            fixture.click();
            fixture.reachDialogue();
            CHECK(fixture.feedbackMessages.empty());
            CHECK_EQ(fixture.featureQueries, 0);
            auto dialogue = fixture.dialogue();
            dialogue->reveal();
            dialogue->advance();
            REQUIRE(dialogue->getState() == UIState::Hiding);
            fixture.tick(3);
            CHECK(fixture.feedbackMessages.empty());
            CHECK_EQ(fixture.featureQueries, 0);
            dialogue->finishHide();
            REQUIRE_EQ(fixture.feedbackMessages.size(), 1U);
            CHECK_EQ(fixture.feedbackMessages.front(), std::string(message));
            CHECK_EQ(fixture.featureQueries, 1);
            CHECK(fixture.openedFeatures.empty());
            fixture.lateClose(true);
            fixture.tick(30);
            CHECK_EQ(fixture.feedbackMessages.size(), 1U);
            CHECK_EQ(fixture.featureQueries, 1);
        }
    }

    TEST_CASE("cancelled or interrupted unavailable dialogue never reports completion feedback")
    {
        for (int cancellation = 0; cancellation < 6; ++cancellation)
        {
            InteractionFixture fixture(3, {23});
            fixture.roleLevel = 1;
            fixture.click();
            fixture.reachDialogue();
            auto dialogue = fixture.dialogue();
            if (cancellation == 0)
                dialogue->cancel();
            else if (cancellation == 1)
                fixture.interaction->cancel();
            else if (cancellation == 2)
                fixture.hideTown();
            else if (cancellation == 3)
                fixture.replace();
            else if (cancellation == 4)
                fixture.interaction->shutdown();
            else
            {
                auto overlay = fixture.ui.open<ControlledOverlay>().lock();
                REQUIRE(overlay);
                fixture.interaction->refreshBoundary();
                overlay->close();
                overlay->finishHide();
            }
            REQUIRE(dialogue->getState() == UIState::Hiding);
            CHECK(fixture.feedbackMessages.empty());
            dialogue->finishHide();
            fixture.lateClose(true);
            CHECK(fixture.feedbackMessages.empty());
            CHECK(fixture.openedFeatures.empty());
            CHECK_EQ(fixture.featureQueries, 0);
        }
    }

    TEST_CASE("dialogue completion revalidates current level and function capability")
    {
        SUBCASE("a newly locked final leaf reports the current requirement")
        {
            InteractionFixture fixture(3, {23});
            fixture.click();
            fixture.reachDialogue();
            fixture.roleLevel = 1;
            auto dialogue = fixture.dialogue();
            dialogue->reveal();
            dialogue->advance();
            CHECK(fixture.feedbackMessages.empty());
            dialogue->finishHide();
            REQUIRE_EQ(fixture.feedbackMessages.size(), 1U);
            CHECK_EQ(fixture.feedbackMessages.front(), "宠物将在角色达到5级后开放");
            CHECK(fixture.openedFeatures.empty());
        }
        SUBCASE("a newly unlocked final leaf opens its exact typed screen")
        {
            InteractionFixture fixture(3, {23});
            fixture.roleLevel = 1;
            fixture.click();
            fixture.reachDialogue();
            fixture.roleLevel = 10;
            auto dialogue = fixture.dialogue();
            dialogue->reveal();
            dialogue->advance();
            CHECK(fixture.openedFeatures.empty());
            dialogue->finishHide();
            REQUIRE_EQ(fixture.openedFeatures.size(), 1U);
            CHECK(fixture.openedFeatures.front() == FeatureId::Pet);
            CHECK(fixture.feedbackMessages.empty());
        }
        SUBCASE("a disabled capability cannot use previously ready facts")
        {
            InteractionFixture fixture(3, {2});
            fixture.click();
            fixture.reachDialogue();
            std::string error;
            REQUIRE(fixture.data.load(kInteractionText,
                R"({"functions":{"2":{"name":"装扮","openLevel":0,"subsystems":[]}}})", error));
            auto dialogue = fixture.dialogue();
            dialogue->reveal();
            dialogue->advance();
            CHECK(fixture.feedbackMessages.empty());
            dialogue->finishHide();
            REQUIRE_EQ(fixture.feedbackMessages.size(), 1U);
            CHECK_EQ(fixture.feedbackMessages.front(), "该功能暂未开放");
            CHECK(fixture.openedFeatures.empty());
        }
        SUBCASE("unavailable current data reports a normal message after Hidden")
        {
            InteractionFixture fixture(3, {2});
            fixture.click();
            fixture.reachDialogue();
            std::string error;
            REQUIRE_FALSE(fixture.data.load("invalid", kInteractionFunctions, error));
            auto dialogue = fixture.dialogue();
            dialogue->reveal();
            dialogue->advance();
            CHECK(fixture.feedbackMessages.empty());
            dialogue->finishHide();
            REQUIRE_EQ(fixture.feedbackMessages.size(), 1U);
            CHECK_EQ(fixture.feedbackMessages.front(), "暂时无法使用此功能");
            CHECK(fixture.openedFeatures.empty());
        }
        SUBCASE("an unresolved function label uses normal generic wording")
        {
            InteractionFixture fixture(3, {23});
            fixture.roleLevel = 1;
            fixture.click();
            fixture.reachDialogue();
            std::string error;
            REQUIRE(fixture.data.load(kInteractionText,
                R"({"functions":{"23":{"name":"","openLevel":5,"subsystems":[]}}})", error));
            auto dialogue = fixture.dialogue();
            dialogue->reveal();
            dialogue->advance();
            dialogue->finishHide();
            REQUIRE_EQ(fixture.feedbackMessages.size(), 1U);
            CHECK_EQ(fixture.feedbackMessages.front(), "该功能将在角色达到5级后开放");
        }
    }

    TEST_CASE("NoFunction remains silent for completed dialogue cancellation and System2 entry")
    {
        for (const bool completed : {false, true})
        {
            InteractionFixture fixture(3, {0});
            fixture.click();
            fixture.reachDialogue();
            auto dialogue = fixture.dialogue();
            if (completed)
            {
                dialogue->reveal();
                dialogue->advance();
            }
            else
                dialogue->cancel();
            dialogue->finishHide();
            fixture.lateClose(true);
            CHECK(fixture.feedbackMessages.empty());
            CHECK(fixture.openedFeatures.empty());
            CHECK_EQ(fixture.featureQueries, completed ? 1 : 0);
        }
        InteractionFixture fixture(2, {0});
        fixture.moveHero(700);
        fixture.tick(30);
        CHECK_EQ(fixture.featureQueries, 1);
        CHECK(fixture.feedbackMessages.empty());
        CHECK(fixture.openedFeatures.empty());
        CHECK_EQ(fixture.dialoguesOpened, 0);
    }

    TEST_CASE("System2 unavailable function feedback fires once per actual contact entry")
    {
        InteractionFixture fixture(2, {23});
        fixture.roleLevel = 1;
        fixture.tick(10);
        CHECK_EQ(fixture.featureQueries, 0);
        fixture.moveHero(700);
        fixture.tick(30);
        REQUIRE_EQ(fixture.feedbackMessages.size(), 1U);
        CHECK_EQ(fixture.feedbackMessages.front(), "宠物将在角色达到5级后开放");
        CHECK_EQ(fixture.featureQueries, 1);
        fixture.moveHero(300);
        fixture.tick();
        fixture.moveHero(700);
        fixture.tick(30);
        CHECK_EQ(fixture.feedbackMessages.size(), 2U);
        CHECK_EQ(fixture.featureQueries, 2);
        CHECK_EQ(fixture.dialoguesOpened, 0);
        CHECK(fixture.openedFeatures.empty());
    }

    TEST_CASE("configured pre dialogue level gate reports lock once without opening dialogue")
    {
        InteractionFixture fixture(3, {23}, true);
        fixture.roleLevel = 1;
        fixture.click();
        fixture.tick(300);
        REQUIRE_EQ(fixture.feedbackMessages.size(), 1U);
        CHECK_EQ(fixture.feedbackMessages.front(), "宠物将在角色达到5级后开放");
        CHECK_EQ(fixture.featureQueries, 1);
        CHECK_EQ(fixture.dialogueRequests, 0);
        CHECK_EQ(fixture.dialoguesOpened, 0);
        CHECK(fixture.openedFeatures.empty());
    }
}

#endif
