#include "doctest/doctest.h"

#include "axmol.h"
#include "ui/battle/BattleTouchInput.h"
#include "ui/widgets/common/VirtualJoystick.h"

#include <cmath>

namespace
{
using gameui::BattleTouchInput;
using mugen::sim::BossWarningView;
using mugen::sim::DirectionKey;
using mugen::sim::InputDirection;
using mugen::sim::InputKey;
using mugen::sim::InputKeyMask;
using mugen::sim::InputSampler;
using mugen::sim::InputSource;

// 输入边界只消费只读事实；入口 S 与已过期的尾段显式区分。
BossWarningView warningAt(uint64_t elapsed, int32_t roomId = 7, uint64_t startFrame = 20)
{
    BossWarningView warning;
    warning.present = true;
    warning.blocking = elapsed > 0 && elapsed <= 4;
    warning.roomId = roomId;
    warning.startFrame = startFrame;
    warning.durationFrames = 4;
    warning.elapsedFrames = elapsed;
    return warning;
}

// 使用正式采样器与 HUD 所有权实现，并按协议前态验证每一份输入。
class TouchFixture
{
public:
    auto sample()
    {
        const auto input = sampler.sample(0);
        CHECK(mugen::sim::isValidPlayerInput(input, m_previousHeld));
        mugen::sim::FrameInput frame;
        frame.frame = ++m_frame;
        frame.players.push_back(input);
        CHECK(mugen::sim::isValidFrameInput(frame));
        m_previousHeld = input.held;
        return input;
    }

    InputSampler sampler;
    BattleTouchInput touch{sampler};

private:
    InputKeyMask m_previousHeld = InputKey::None;
    uint64_t m_frame = 0;
};

// 控制台测试使用真实图形设备；不加载 HUD 包或战斗资源。
bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;
    auto* view = ax::RenderViewImpl::createWithRect("WarningTouchInput", ax::Rect(0, 0, 1136, 640));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    return true;
}

// 控制台直接调用 InputProcessor，显式保存 EventDispatcher 通常提供的相机上下文。
class TouchCameraAccess final : public ax::Camera
{
public:
    static ax::Camera* visitingCamera() { return _visitingCamera; }
    static void setVisitingCamera(ax::Camera* camera) { _visitingCamera = camera; }
};

// 使用真实场景的默认相机，离开一次输入派发时恢复相机与坐标矩阵。
class TouchCameraScope
{
public:
    explicit TouchCameraScope(ax::Camera& camera) : m_previousCamera(TouchCameraAccess::visitingCamera())
    {
        auto* director = ax::Director::getInstance();
        director->pushMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);
        director->pushMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        director->loadMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION, camera.getViewProjectionMatrix());
        director->loadIdentityMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        TouchCameraAccess::setVisitingCamera(&camera);
    }

    ~TouchCameraScope()
    {
        TouchCameraAccess::setVisitingCamera(m_previousCamera);
        auto* director = ax::Director::getInstance();
        director->popMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        director->popMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);
    }

private:
    ax::Camera* m_previousCamera;
};

// 实际 GRoot 工厂初始化坐标根及其 InputProcessor，命中与捕获都走正式事件路径。
class JoystickFixture
{
public:
    JoystickFixture()
    {
        m_previousRoot = fairygui::GRoot::getInstance();
        m_previousForcedRoot = fairygui::GRoot::_forceRefInst;
        m_previousCamera = TouchCameraAccess::visitingCamera();
        // 已存在的有效根保持其场景与单例身份；独立运行时完整创建并进入测试场景。
        m_root = m_previousRoot;
        if (!m_root)
        {
            m_scene = ax::Scene::create();
            REQUIRE(m_scene);
            m_root = fairygui::GRoot::create(m_scene.get());
            REQUIRE(m_root);
            m_scene->onEnter();
        }
        REQUIRE(fairygui::GRoot::getInstance() == m_root.get());
        auto* scene = m_root->displayObject()->getScene();
        REQUIRE(scene);
        m_camera = scene->getDefaultCamera();
        REQUIRE(m_camera);
        m_processor = m_root->getInputProcessor();
        REQUIRE(m_processor);

        m_pad = fairygui::GComponent::create();
        m_pad->setSize(100, 100);
        m_root->addChild(m_pad);
        m_area = fairygui::GComponent::create();
        m_area->name = "touchArea";
        m_area->setSize(100, 100);
        m_area->setOpaque(true);
        m_pad->addChild(m_area);
        auto* thumb = fairygui::GComponent::create();
        thumb->name = "thumb";
        thumb->setSize(20, 20);
        thumb->setPosition(40, 40);
        thumb->setTouchable(false);
        m_pad->addChild(thumb);
        REQUIRE(m_joystick.bind(m_pad,
                                [this](DirectionKey key, bool down) { input.touch.setDirectionKey(key, down); },
                                [this]() {
                                    input.touch.syncWarning(m_warning);
                                    return input.touch.enabled();
                                 }));
        input.touch.setCancelCallback([this]() { m_joystick.release(); });
        // Scene 构造会清空 visiting camera；输入调用各自再进入该场景的真实相机上下文。
        TouchCameraAccess::setVisitingCamera(m_previousCamera);
    }

    ~JoystickFixture()
    {
        input.touch.setCancelCallback({});
        m_joystick.release();
        m_processor->removeTouchMonitor(m_area);
        m_pad->removeFromParent();
        if (m_scene)
        {
            m_scene->onExit();
            m_root->displayObject()->removeFromParent();
        }
        m_root.reset();
        m_scene.reset();
        m_pool.clear();
        fairygui::GRoot::_forceRefInst = m_previousForcedRoot;
        TouchCameraAccess::setVisitingCamera(m_previousCamera);
        CHECK(fairygui::GRoot::getInstance() == m_previousRoot);
    }

    void sync(const BossWarningView& warning)
    {
        m_warning = warning;
        input.touch.syncWarning(m_warning);
    }

    void begin(ax::Touch& finger, int id, float x)
    {
        TouchCameraScope camera(*m_camera);
        position(finger, id, x);
        REQUIRE(m_root->hitTest(finger.getLocation(), m_camera) == m_area);
        REQUIRE(m_processor->touchDown(&finger, nullptr));
        CHECK(m_processor->getRecentInput()->getTarget() == m_area);
    }

    void move(ax::Touch& finger, int id, float x)
    {
        TouchCameraScope camera(*m_camera);
        position(finger, id, x);
        m_processor->touchMove(&finger, nullptr);
    }

    void end(ax::Touch& finger)
    {
        TouchCameraScope camera(*m_camera);
        m_processor->touchUp(&finger, nullptr);
    }

    TouchFixture input;

private:
    void position(ax::Touch& finger, int id, float x)
    {
        const auto stage = m_pad->localToGlobal(ax::Vec2(x, 50));
        const auto world = m_root->rootToWorld(stage);
        auto* director = ax::Director::getInstance();
        const auto point = director->convertToUI(world);
        finger.setTouchInfo(id, point.x, point.y);
        // Touch 原样保存 UI 浮点坐标，getLocation 的契约是当前矩阵下的 convertToGL。
        CHECK(finger.getLocationInView().x == point.x);
        CHECK(finger.getLocationInView().y == point.y);
        const auto modeled = director->convertToGL(point);
        const auto actual = finger.getLocation();
        CHECK(actual.x == modeled.x);
        CHECK(actual.y == modeled.y);

        // 默认 3D 投影的 float clip-z 与逆矩阵往返并非恒等；误差不得超过半个物理像素。
        // RenderViewImpl 的 viewport 比例为 design scale × Retina factor × frame zoom。
        auto* view = director->getRenderView();
        const float pixelScale = view->getRetinaFactor() * view->getFrameZoomFactor();
        const float pixelWidth = 1.0f / (view->getScaleX() * pixelScale);
        const float pixelHeight = 1.0f / (view->getScaleY() * pixelScale);
        // 将物理像素映回根坐标，根的缩放也参与 stage 误差上限。
        const auto actualStage = m_root->worldToRoot(actual);
        const auto pixelStageX = m_root->worldToRoot(world + ax::Vec2(pixelWidth, 0)) - stage;
        const auto pixelStageY = m_root->worldToRoot(world + ax::Vec2(0, pixelHeight)) - stage;
        CHECK(std::abs(actualStage.x - stage.x) <=
              0.5f * (std::abs(pixelStageX.x) + std::abs(pixelStageY.x)));
        CHECK(std::abs(actualStage.y - stage.y) <=
              0.5f * (std::abs(pixelStageX.y) + std::abs(pixelStageY.y)));
    }

    // 局部 autorelease 引用在恢复全局根之前排空，避免析构延迟改变后续用例。
    ax::AutoreleasePool m_pool;
    fairygui::GRoot* m_previousRoot = nullptr;
    fairygui::GRoot* m_previousForcedRoot = nullptr;
    ax::Camera* m_previousCamera = nullptr;
    ax::RefPtr<ax::Scene> m_scene;
    ax::RefPtr<fairygui::GRoot> m_root;
    ax::Camera* m_camera = nullptr;
    fairygui::GComponent* m_pad = nullptr;
    fairygui::GComponent* m_area = nullptr;
    gameui::VirtualJoystick m_joystick;
    fairygui::InputProcessor* m_processor = nullptr;
    BossWarningView m_warning;
};
}  // namespace

TEST_SUITE("WarningTouchInput")
{
    TEST_CASE("ordinary fixed and hotbar touches keep coherent press and release edges")
    {
        TouchFixture fixture;
        BattleTouchInput::ButtonTouch attack;
        BattleTouchInput::ButtonTouch hotbar;
        REQUIRE(fixture.touch.beginButton(attack, InputKey::Attack, 1));
        REQUIRE(fixture.touch.beginButton(hotbar, InputKey::Hotbar1, 2));
        CHECK_FALSE(fixture.touch.beginButton(attack, InputKey::Attack, 3));
        CHECK_FALSE(fixture.touch.endButton(attack, 3));
        const auto pressed = fixture.sample();
        CHECK(pressed.held == (InputKey::Attack | InputKey::Hotbar1));
        CHECK(pressed.pressed == pressed.held);
        REQUIRE(fixture.touch.endButton(attack, 1));
        REQUIRE(fixture.touch.endButton(hotbar, 2));
        const auto released = fixture.sample();
        CHECK(released.held == InputKey::None);
        CHECK(released.released == pressed.held);
        CHECK(released.pressed == InputKey::None);
    }

    TEST_CASE("warning clears touch only and accepts keyboard key-up while touch is disabled")
    {
        TouchFixture fixture;
        BattleTouchInput::ButtonTouch attack;
        BattleTouchInput::ButtonTouch hotbar;
        fixture.sampler.setKey(InputKey::Attack, true, InputSource::Keyboard, 41);
        fixture.sampler.setDirectionKey(DirectionKey::Right, true, InputSource::Keyboard, 42);
        REQUIRE(fixture.touch.beginButton(attack, InputKey::Attack, 1));
        REQUIRE(fixture.touch.beginButton(hotbar, InputKey::Hotbar1, 2));
        fixture.touch.setDirectionKey(DirectionKey::Left, true);
        CHECK(fixture.sample().direction == InputDirection::Left);

        fixture.touch.syncWarning(warningAt(0));
        CHECK_FALSE(fixture.touch.enabled());
        const auto cancelled = fixture.sample();
        CHECK(cancelled.held == InputKey::Attack);
        CHECK(cancelled.released == InputKey::Hotbar1);
        CHECK(cancelled.direction == InputDirection::Right);
        CHECK_FALSE(fixture.touch.beginButton(hotbar, InputKey::Hotbar1, 3));
        fixture.touch.setDirectionKey(DirectionKey::Left, true);

        fixture.sampler.setKey(InputKey::Attack, false, InputSource::Keyboard, 41);
        fixture.sampler.setDirectionKey(DirectionKey::Right, false, InputSource::Keyboard, 42);
        const auto keyUp = fixture.sample();
        CHECK(keyUp.held == InputKey::None);
        CHECK(keyUp.released == InputKey::Attack);
        CHECK(keyUp.direction == InputDirection::Neutral);
        fixture.sampler.setKey(InputKey::Jump, true, InputSource::Keyboard, 43);
        CHECK(fixture.sample().pressed == InputKey::Jump);
        fixture.sampler.setKey(InputKey::Jump, false, InputSource::Keyboard, 43);
        CHECK(fixture.sample().released == InputKey::Jump);
    }

    TEST_CASE("mouse touch id minus one still has exclusive button ownership")
    {
        TouchFixture fixture;
        BattleTouchInput::ButtonTouch owner;
        CHECK_FALSE(fixture.touch.endButton(owner, -1));
        REQUIRE(fixture.touch.beginButton(owner, InputKey::Attack, -1));
        CHECK_FALSE(fixture.touch.beginButton(owner, InputKey::Attack, 1));
        CHECK(fixture.sample().held == InputKey::Attack);
        fixture.touch.cancelButton(owner);
        CHECK(fixture.sample().released == InputKey::Attack);
        CHECK_FALSE(fixture.touch.endButton(owner, -1));
    }

    TEST_CASE("entry S cancels before the first catch-up sample even when sampling was deferred")
    {
        TouchFixture fixture;
        BattleTouchInput::ButtonTouch attack;
        REQUIRE(fixture.touch.beginButton(attack, InputKey::Attack, 1));
        CHECK(fixture.sample().held == InputKey::Attack);
        int cancellations = 0;
        fixture.touch.setCancelCallback([&cancellations]() { ++cancellations; });

        const auto entry = warningAt(0);
        REQUIRE_FALSE(entry.blocking);
        fixture.touch.syncWarning(entry);
        // inputReady=false 时不采样，取消边沿仍需保留到下一次生产者采样。
        fixture.touch.syncWarning(warningAt(1));
        CHECK(fixture.touch.generation() == 1);
        CHECK(cancellations == 1);
        const auto firstCatchUp = fixture.sample();
        CHECK(firstCatchUp.released == InputKey::Attack);
        CHECK(firstCatchUp.held == InputKey::None);
        for (uint64_t elapsed = 2; elapsed <= 4; ++elapsed)
        {
            fixture.touch.syncWarning(warningAt(elapsed));
            const auto next = fixture.sample();
            CHECK(next.pressed == InputKey::None);
            CHECK(next.released == InputKey::None);
            CHECK_FALSE(fixture.touch.beginButton(attack, InputKey::Attack, 2));
        }
        CHECK(cancellations == 1);
    }

    TEST_CASE("cancelled old finger cannot release a new finger on the same button")
    {
        TouchFixture fixture;
        BattleTouchInput::ButtonTouch owner;
        REQUIRE(fixture.touch.beginButton(owner, InputKey::Attack, 10));
        fixture.sample();
        fixture.touch.syncWarning(warningAt(0));
        CHECK_FALSE(fixture.touch.endButton(owner, 10));
        CHECK(fixture.sample().released == InputKey::Attack);
        fixture.touch.syncWarning(warningAt(5));
        REQUIRE(fixture.touch.beginButton(owner, InputKey::Attack, 11));
        CHECK(fixture.sample().pressed == InputKey::Attack);
        CHECK_FALSE(fixture.touch.endButton(owner, 10));
        const auto stillHeld = fixture.sample();
        CHECK(stillHeld.held == InputKey::Attack);
        CHECK(stillHeld.released == InputKey::None);
        REQUIRE(fixture.touch.endButton(owner, 11));
        CHECK(fixture.sample().released == InputKey::Attack);
    }

    TEST_CASE("paging invalidates the old button owner without releasing a new page touch")
    {
        TouchFixture fixture;
        BattleTouchInput::ButtonTouch owner;
        REQUIRE(fixture.touch.beginButton(owner, InputKey::Hotbar1, 10));
        fixture.sample();
        fixture.touch.cancelButton(owner);
        CHECK(fixture.sample().released == InputKey::Hotbar1);
        REQUIRE(fixture.touch.beginButton(owner, InputKey::Hotbar2, 11));
        CHECK(fixture.sample().pressed == InputKey::Hotbar2);
        CHECK_FALSE(fixture.touch.endButton(owner, 10));
        CHECK(fixture.sample().held == InputKey::Hotbar2);
        REQUIRE(fixture.touch.endButton(owner, 11));
        CHECK(fixture.sample().released == InputKey::Hotbar2);
    }

    TEST_CASE("late snapshots and restored occurrences use the current active warning window")
    {
        TouchFixture fixture;
        BattleTouchInput::ButtonTouch owner;
        REQUIRE(fixture.touch.beginButton(owner, InputKey::Attack, 1));
        fixture.sample();
        fixture.touch.syncWarning(warningAt(8));
        CHECK(fixture.touch.enabled());
        CHECK(fixture.touch.generation() == 0);
        CHECK(fixture.sample().held == InputKey::Attack);

        fixture.touch.syncWarning(warningAt(2));
        CHECK(fixture.sample().released == InputKey::Attack);
        const auto generation = fixture.touch.generation();
        fixture.touch.syncWarning(warningAt(1));
        fixture.touch.syncWarning(warningAt(0));
        CHECK(fixture.touch.generation() == generation);
        CHECK(fixture.sample().released == InputKey::None);

        // 同样 blocking 的不同身份也必须取消，不只观察布尔上升沿或递增帧号。
        fixture.touch.syncWarning(warningAt(1, 8, 30));
        CHECK(fixture.touch.generation() == generation + 1);
        fixture.touch.syncWarning(warningAt(1, 7, 20));
        CHECK(fixture.touch.generation() == generation + 2);

        fixture.touch.syncWarning(warningAt(7));
        REQUIRE(fixture.touch.beginButton(owner, InputKey::Attack, 2));
        fixture.sample();
        fixture.touch.syncWarning(warningAt(3));
        CHECK(fixture.touch.generation() == generation + 3);
        CHECK(fixture.sample().released == InputKey::Attack);

        fixture.touch.syncWarning({});
        REQUIRE(fixture.touch.beginButton(owner, InputKey::Attack, 3));
        fixture.sample();
        fixture.touch.syncWarning(warningAt(0));
        CHECK(fixture.touch.generation() == generation + 4);
        CHECK(fixture.sample().released == InputKey::Attack);
    }

    TEST_CASE("cancellation is scoped to one battle sampler")
    {
        TouchFixture first;
        TouchFixture second;
        BattleTouchInput::ButtonTouch firstOwner;
        BattleTouchInput::ButtonTouch secondOwner;
        REQUIRE(first.touch.beginButton(firstOwner, InputKey::Attack, 1));
        REQUIRE(second.touch.beginButton(secondOwner, InputKey::Attack, 1));
        first.sample();
        second.sample();
        first.touch.syncWarning(warningAt(0));
        CHECK(first.sample().released == InputKey::Attack);
        CHECK(second.sample().held == InputKey::Attack);
        CHECK(second.touch.enabled());
        CHECK(second.touch.generation() == 0);
    }

    TEST_CASE("joystick rejects disabled begins and cannot revive a cancelled drag")
    {
        REQUIRE(ensureGraphics());
        JoystickFixture fixture;
        ax::Touch oldFinger;
        fixture.begin(oldFinger, 10, 90);
        CHECK(fixture.input.sample().direction == InputDirection::Right);
        fixture.sync(warningAt(0));
        CHECK(fixture.input.sample().direction == InputDirection::Neutral);
        ax::Touch rejectedFinger;
        fixture.begin(rejectedFinger, 11, 90);
        fixture.move(oldFinger, 10, 90);
        CHECK(fixture.input.sample().direction == InputDirection::Neutral);

        fixture.sync(warningAt(5));
        fixture.move(oldFinger, 10, 90);
        fixture.move(rejectedFinger, 11, 90);
        CHECK(fixture.input.sample().direction == InputDirection::Neutral);
        ax::Touch newFinger;
        fixture.begin(newFinger, 12, 10);
        CHECK(fixture.input.sample().direction == InputDirection::Left);
        fixture.end(oldFinger);
        fixture.end(rejectedFinger);
        CHECK(fixture.input.sample().direction == InputDirection::Left);
        fixture.end(newFinger);
        CHECK(fixture.input.sample().direction == InputDirection::Neutral);
    }
}
