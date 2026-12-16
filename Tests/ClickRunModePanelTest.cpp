#include "doctest/doctest.h"
#include "mugen/sim/town/TownCommands.h"

#if __has_include("ui/widgets/settings/ClickRunModePanel.h")
#    define AF_TEST_HAS_CLICK_RUN_MODE_PANEL 1
#    include "ui/widgets/settings/ClickRunModePanel.h"
#else
#    define AF_TEST_HAS_CLICK_RUN_MODE_PANEL 0
#endif

#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
#    include "ArtifactCacheGuard.h"
#    include "GhostRenderScene.h"
#    include "WidgetTestContext.h"
#    include "core/audio/AudioManager.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/CharacterClassRules.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/sim/World.h"
#    include "mugen/sim/net/NetCodec.h"
#    include "mugen/sim/view/WorldView.h"
#    include "net/client_game.pb.h"
#    include "ui/battle/LocalLoadout.h"
#    include "ui/battle/LocalRoleUtils.h"
#    include "ui/core/Screen.h"
#    include "ui/input/ClickRunModeStore.h"
#    include "ui/input/InputFocus.h"
#    include "ui/input/KeyBindings.h"
#    include "ui/progress/ArtifactSave.h"
#    include "ui/screens/TownScreen.h"
#    include "ui/widgets/common/MessageDialog.h"

#    include <algorithm>
#    include <chrono>
#    include <cstdint>
#    include <cstdlib>
#    include <filesystem>
#    include <memory>
#    include <optional>
#    include <string>
#    include <string_view>
#    include <thread>
#    include <type_traits>
#    include <utility>
#    include <vector>

namespace
{
using namespace gameui;
using namespace fairygui;

constexpr std::int64_t kCharacterA = 9007199254740993LL;  // 2^53 + 1，不能经 double 中转。
constexpr std::int64_t kCharacterB = 123456789012345LL;
constexpr std::int64_t kRoundedCharacterA = 9007199254740992LL;
constexpr std::int64_t kPendingCharacter = 77777777777777LL;
constexpr std::int64_t kAccountIdentity = 88888888888888LL;
constexpr std::string_view kMissingProbe = "\x1f" "clickRunMode.panelTest.absent";

// 沿用存储适配器的缺键探测方式，不把空字符串当成缺键。
std::optional<std::string> readRaw(const std::string& key)
{
    const auto text = ax::UserDefault::getInstance()->getStringForKey(key.c_str(), kMissingProbe);
    if (text.data() == kMissingProbe.data())
        return std::nullopt;
    return std::string(text);
}

// 只恢复本夹具认领的键；先于界面夹具声明，使恢复晚于控件与 AppContext 销毁。
class OwnedUserDefaultKeys
{
public:
    OwnedUserDefaultKeys() = default;
    OwnedUserDefaultKeys(const OwnedUserDefaultKeys&) = delete;
    OwnedUserDefaultKeys& operator=(const OwnedUserDefaultKeys&) = delete;

    std::string own(std::string key)
    {
        for (const auto& entry : m_entries)
            if (entry.first == key)
                return key;
        m_entries.emplace_back(key, readRaw(key));
        return key;
    }

    std::string character(std::int64_t characterId)
    {
        std::string error;
        const auto key = clickRunModeStorageKey(characterId, error);
        REQUIRE(key.has_value());
        return own(*key);
    }

    ~OwnedUserDefaultKeys()
    {
        auto* storage = ax::UserDefault::getInstance();
        for (const auto& [key, original] : m_entries)
        {
            if (original)
                storage->setStringForKey(key.c_str(), *original);
            else
                storage->deleteValueForKey(key.c_str());
        }
        storage->flush();
    }

private:
    std::vector<std::pair<std::string, std::optional<std::string>>> m_entries;
};

// 音频开关是进程级状态；恢复管理器的值后，再恢复存储原文（包括缺键）。
class AudioPreferenceGuard final
{
public:
    AudioPreferenceGuard()
    {
        const auto* root = std::getenv("AXMOL_TEST_WRITABLE_ROOT");
        REQUIRE(root);
        const auto path = std::filesystem::u8path(root);
        REQUIRE(path.is_absolute());
        REQUIRE(std::filesystem::is_directory(path));
        REQUIRE(std::filesystem::equivalent(
            path, std::filesystem::u8path(ax::FileUtils::getInstance()->getNativeWritableAbsolutePath())));
        m_keys.own("audio.musicEnabled");
        m_keys.own("audio.effectsEnabled");
        const auto* audio = game::AudioManager::getInstance();
        m_musicEnabled = audio->musicEnabled();
        m_effectsEnabled = audio->effectsEnabled();
    }

    ~AudioPreferenceGuard()
    {
        auto* audio = game::AudioManager::getInstance();
        audio->setMusicEnabled(m_musicEnabled);
        audio->setEffectsEnabled(m_effectsEnabled);
    }

private:
    OwnedUserDefaultKeys m_keys;
    bool m_musicEnabled = true;
    bool m_effectsEnabled = true;
};

// 原始写入只用于准备存储前置条件；保存行为必须由正式按钮触发。
void seedRaw(const std::string& key, const std::optional<std::string>& text)
{
    auto* storage = ax::UserDefault::getInstance();
    if (text)
        storage->setStringForKey(key.c_str(), *text);
    else
        storage->deleteValueForKey(key.c_str());
    storage->flush();
}

void checkRaw(const std::string& key, const std::string& expected)
{
    const auto text = readRaw(key);
    REQUIRE(text.has_value());
    CHECK(*text == expected);
}

bool ensurePanelGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;
    auto* view = ax::RenderViewImpl::createWithRect("ClickRunModePanel", ax::Rect(0, 0, 1136, 640));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    return true;
}

// 使用 AppContext 的真实管理器，便于同时覆盖构造入口与静态 show 的身份捕获。
class PanelFixture
{
private:
    // 最先创建自动释放池；显式释放上下文时仍保留 Scene，避免管理器访问已析构图层。
    std::unique_ptr<gameui::test::WidgetTestContext> m_appContext =
        std::make_unique<gameui::test::WidgetTestContext>();

public:
    PanelFixture()
    {
        REQUIRE(ensurePanelGraphics());
        m_previousRoot = GRoot::getInstance();
        m_previousForcedRoot = GRoot::_forceRefInst;
        m_appContext->create();
        m_originalSession = session();
        m_scene = ax::Scene::create();
        REQUIRE(m_scene);
        AppContext::get().init(m_scene.get());
        m_root = m_previousRoot ? m_previousRoot : GRoot::getInstance();
        m_originalSize = m_root->getSize();
        m_root->setSize(1136, 640);
        GRoot::_forceRefInst = m_root.get();
        // 已有根保持原场景身份；独立测试图层只承载正式 UIManager 创建的控件。
        m_layer = GComponent::create();
        m_layer->setSize(m_root->getWidth(), m_root->getHeight());
        m_layer->addRelation(m_root.get(), RelationType::Size);
        m_root->addChild(m_layer);
        manager().init(AppContext::get().screenManager(), m_layer);
        if (!m_previousRoot)
        {
            m_scene->onEnter();
            m_enteredScene = true;
        }
    }

    ~PanelFixture()
    {
        // 城镇与其加载器必须先退出；基础 Screen 的空内容留有显式引用直到管理器销毁。
        auto* screens = AppContext::get().screenManager();
        // 本夹具只在栈底上再压入一页。失败时也不能在析构里无界驱动。
        if (m_ownerScreen && screens->getCurrentScreen() != m_ownerScreen)
        {
            const auto pop = screens->popScreen();
            screens->update(0.0f);
            CHECK(pop.committed());
            CHECK(screens->getCurrentScreen() == m_ownerScreen);
        }
        manager().closeAll();
        m_layer->removeFromParent();
        m_root->setSize(m_originalSize.width, m_originalSize.height);
        session() = std::move(m_originalSession);
        if (m_enteredScene)
            m_scene->onExit();
        m_root.reset();
        m_appContext.reset();
        m_ownerContent.reset();
        m_scene.reset();
        GRoot::_forceRefInst = m_previousForcedRoot;
        CHECK(GRoot::getInstance() == m_previousRoot);
    }

    game::model::GameSessionModel& session() { return *AppContext::get().gameSession(); }
    UIManager& manager() { return *AppContext::get().uiManager(); }

    // Screen 本身只提供真实的所有者/栈底；面板和城镇仍由生产类完整创建。
    Screen* ownerScreen()
    {
        if (!m_ownerScreen)
        {
            auto* screens = AppContext::get().screenManager();
            const auto owner = screens->pushScreen<Screen>();
            REQUIRE(owner.pending());
            screens->update(0.0f);
            REQUIRE(owner.committed());
            m_ownerScreen = screens->getCurrentScreen();
            REQUIRE(m_ownerScreen);
            m_ownerContent = m_ownerScreen->getContent();
            REQUIRE(m_ownerContent);
        }
        return m_ownerScreen;
    }

    TownScreen& enterTown()
    {
        ownerScreen();
        auto* screens = AppContext::get().screenManager();
        const auto push = screens->pushScreen<TownScreen>(TownBootParams{41});
        REQUIRE(push.pending());
        REQUIRE(screens->getCurrentScreen() == m_ownerScreen);
        screens->update(0.0f);
        REQUIRE(push.committed());
        auto* town = dynamic_cast<TownScreen*>(screens->getCurrentScreen());
        REQUIRE(town);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while ((!town->isActive() || town->isLoadingCovered()) && std::chrono::steady_clock::now() < deadline)
        {
            ax::Director::getInstance()->getScheduler()->update(1.0f / 60.0f);
            screens->update(1.0f / 60.0f);
            REQUIRE(screens->getCurrentScreen() == town);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(town->isActive());
        REQUIRE_FALSE(town->isLoadingCovered());
        // 不连接服务端；让真实入城请求走失败收尾，移除其消息框后测本地菜单/键盘边界。
        AppContext::get().netClient()->disconnect();
        manager().closeAll();
        REQUIRE(InputFocus::sampler());
        return *town;
    }

    std::shared_ptr<ClickRunModePanel> open(std::int64_t characterId)
    {
        auto panel = manager().open<ClickRunModePanel>(characterId).lock();
        REQUIRE(panel);
        finishShow(*panel);
        return panel;
    }

    std::shared_ptr<ClickRunModePanel> showSelected()
    {
        auto panel = ClickRunModePanel::show().lock();
        REQUIRE(panel);
        finishShow(*panel);
        return panel;
    }

    // 只结束 Dialog 已创建的真实两段 tween，不替换生命周期或任何面板回调。
    void finishShow(UIWidget& widget)
    {
        REQUIRE(widget.getState() == UIState::Showing);
        auto* content = widget.getContent();
        REQUIRE(content);
        auto* scale = GTween::getTween(content, TweenPropType::Scale);
        REQUIRE(scale);
        scale->kill(true);
        auto* scaleY = GTween::getTween(content, TweenPropType::ScaleY);
        REQUIRE(scaleY);
        scaleY->kill(true);
        REQUIRE(widget.getState() == UIState::Visible);
        REQUIRE(widget.getUIManager() == &manager());
        REQUIRE(manager().getTopRenderedWidget() == &widget);
    }

    void finishHide(UIWidget& widget)
    {
        REQUIRE(widget.getState() == UIState::Hiding);
        auto* content = widget.getContent();
        REQUIRE(content);
        auto* scaleY = GTween::getTween(content, TweenPropType::ScaleY);
        REQUIRE(scaleY);
        scaleY->kill(true);
        auto* scale = GTween::getTween(content, TweenPropType::Scale);
        REQUIRE(scale);
        scale->kill(true);
        CHECK(widget.getState() == UIState::None);
        CHECK(widget.getUIManager() == nullptr);
        CHECK(widget.getContent() == nullptr);
    }

    void close(ClickRunModePanel& panel)
    {
        panel.close();
        finishHide(panel);
    }

private:
    game::model::GameSessionModel m_originalSession;
    GRoot* m_previousRoot = nullptr;
    GRoot* m_previousForcedRoot = nullptr;
    ax::RefPtr<ax::Scene> m_scene;
    ax::RefPtr<GRoot> m_root;
    ax::Size m_originalSize;
    GComponent* m_layer = nullptr;
    bool m_enteredScene = false;
    Screen* m_ownerScreen = nullptr;
    ax::RefPtr<GComponent> m_ownerContent;
};

GButton& button(ClickRunModePanel& panel, const std::string& name)
{
    auto* result = panel.getChild<GButton>(name);
    REQUIRE(result);
    return *result;
}

void click(ClickRunModePanel& panel, const std::string& name)
{
    REQUIRE(panel.getState() == UIState::Visible);
    REQUIRE(panel.getUIManager()->getTopRenderedWidget() == &panel);
    auto& target = button(panel, name);
    REQUIRE(target.isVisible());
    REQUIRE(target.isTouchable());
    target.dispatchEvent(UIEventType::Click);
}

// 同时核对当前管理器、独立重载的偏好与真实控件；不启动音频播放。
void checkAudioPreferences(ClickRunModePanel& panel, bool music, bool effects)
{
    const auto* audio = game::AudioManager::getInstance();
    CHECK(audio->musicEnabled() == music);
    CHECK(audio->effectsEnabled() == effects);
    checkRaw("audio.musicEnabled", music ? "true" : "false");
    checkRaw("audio.effectsEnabled", effects ? "true" : "false");
    game::AudioManager reloaded;
    CHECK(reloaded.musicEnabled() == music);
    CHECK(reloaded.effectsEnabled() == effects);
    CHECK(button(panel, "bgmButton").getTitle() == (music ? "关闭音乐" : "开启音乐"));
    CHECK(button(panel, "sfxButton").getTitle() == (effects ? "关闭音效" : "开启音效"));
    auto* musicStatus = panel.getChild<GTextField>("bgmStatusText");
    auto* effectsStatus = panel.getChild<GTextField>("sfxStatusText");
    REQUIRE(musicStatus);
    REQUIRE(effectsStatus);
    CHECK(musicStatus->getText() == (music ? "已开启" : "已关闭"));
    CHECK(effectsStatus->getText() == (effects ? "已开启" : "已关闭"));
}

// 页面名来自发布契约，不把页面下标当作 ClickRunMode 枚举码。
void checkDraft(ClickRunModePanel& panel, const std::string& page, const std::string& status = {})
{
    auto* controller = panel.getContent()->getController("mode");
    REQUIRE(controller);
    CHECK(controller->getSelectedPage() == page);
    auto* runMarker = panel.getContent()->getChild("runSelected");
    auto* walkMarker = panel.getContent()->getChild("walkSelected");
    REQUIRE(runMarker);
    REQUIRE(walkMarker);
    // gearDisplay 通过挂接/移除原生节点生效，不能只读 GObject 的显式 visible 位。
    const bool runVisible = runMarker->isVisible() && runMarker->displayObject()->getParent() != nullptr;
    const bool walkVisible = walkMarker->isVisible() && walkMarker->displayObject()->getParent() != nullptr;
    CHECK(runVisible == (page == "run"));
    CHECK(walkVisible == (page == "walkThenRun"));
    auto* statusText = panel.getChild<GTextField>("statusText");
    REQUIRE(statusText);
    CHECK(statusText->getText() == status);
    auto& save = button(panel, "saveButton");
    CHECK(save.isTouchable() == (page != "unselected"));
    CHECK(save.isGrayed() == (page == "unselected"));
}

GController& modeController(ClickRunModePanel& panel)
{
    auto* controller = panel.getContent()->getController("mode");
    REQUIRE(controller);
    return *controller;
}

// 输入禁用时也主动派发保留的真实 Click，验证生产回调的状态检查。
void dispatchPanelControls(ClickRunModePanel& panel)
{
    const auto state = panel.getState();
    const std::string page = modeController(panel).getSelectedPage();
    for (const char* name : {"walkThenRunChoice", "runChoice", "saveButton", "cancelButton", "closeButton"})
    {
        button(panel, name).dispatchEvent(UIEventType::Click);
        REQUIRE(panel.getState() == state);
        CHECK(modeController(panel).getSelectedPage() == page);
    }
}

void loadPanelSimulationAssets()
{
    auto& config = mugen::conf::Config::instance();
    REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
    auto* assets = mugen::AvatarAssetCache::getInstance();
    REQUIRE((assets->isLoaded() || assets->load("/mugen/config/avatar.bin")));
}

// 职业关系读取现有配置，不从角色/职业编号推断。
mugen::sim::PlayerSetup selectSessionCharacter(PanelFixture& fixture)
{
    loadPanelSimulationAssets();
    const auto classes = mugen::character_class::selectableClasses();
    REQUIRE_FALSE(classes.empty());
    const auto& professions = mugen::conf::Config::instance().table<mugen::conf::ProfessionConfig>();
    const auto profession = std::find_if(professions.begin(), professions.end(), [&](const auto& row) {
        return row.baseClassId == classes.front() && row.parentProfessionId == mugen::conf::ProfessionId::None;
    });
    REQUIRE(profession != professions.end());
    PB::Game::SelectCharacterResp selection;
    selection.mutable_inventory();
    auto* selected = selection.mutable_character();
    selected->set_character_id(kCharacterA);
    selected->set_class_id(static_cast<int32_t>(classes.front()));
    selected->set_profession_id(static_cast<int32_t>(profession->id));
    selected->set_level(1);
    selected->set_name("Panel test character");
    fixture.session().account.playerID = kAccountIdentity;
    REQUIRE(fixture.session().setSelectedFromSelectResp(selection, kCharacterA));
    auto* artifacts = AppContext::get().artifactSave();
    artifacts->hydrateFromCharacter(selection.character());
    const auto confirmed = artifacts->confirmed();
    REQUIRE(confirmed.has_value());
    REQUIRE(confirmed->empty());
    const auto setup = resolveSessionPlayerSetup();
    REQUIRE(setup.has_value());
    return *setup;
}

std::vector<uint8_t> snapshotBytes(const mugen::sim::World& world)
{
    mugen::ByteBuffer bytes;
    world.serialize(bytes);
    return {bytes.data(), bytes.data() + bytes.len()};
}

// 延迟一次真实按钮事件；析构只撤销夹具自己的调度，保留对象直到事件交付完毕。
class DelayedButtonClick
{
public:
    explicit DelayedButtonClick(GButton& target) : m_target(&target)
    {
        ax::Director::getInstance()->getScheduler()->schedule([this](float) {
            ++m_calls;
            m_target->dispatchEvent(UIEventType::Click);
        }, this, 0.0f, 0, 0.05f, false, "ClickRunModePanel.delayedClick");
    }
    ~DelayedButtonClick()
    {
        ax::Director::getInstance()->getScheduler()->unschedule("ClickRunModePanel.delayedClick", this);
    }
    int calls() const { return m_calls; }

private:
    ax::RefPtr<GButton> m_target;
    int m_calls = 0;
};

void advanceDelayedCallbacks()
{
    auto* scheduler = ax::Director::getInstance()->getScheduler();
    scheduler->update(0.0f);
    scheduler->update(0.5f);
    scheduler->update(0.5f);
    TweenManager::update(0.0f);
}

void dispatchKey(ax::EventKeyboard::KeyCode code, bool pressed)
{
    ax::EventKeyboard event(code, pressed);
    ax::Director::getInstance()->getEventDispatcher()->dispatchEvent(&event);
}

GComponent& publishedChild(GComponent& parent, const char* resourceName)
{
    for (auto* child : parent.getChildren())
    {
        auto* item = child->getPackageItem();
        if (item && item->name == resourceName)
        {
            auto* component = child->as<GComponent>();
            REQUIRE(component);
            return *component;
        }
    }
    FAIL("Expected published component child was not created");
    return parent;
}

void checkGeometry(GObject& object, float x, float y, float width, float height)
{
    CHECK(object.getX() == x);
    CHECK(object.getY() == y);
    CHECK(object.getWidth() == width);
    CHECK(object.getHeight() == height);
}

void checkTextStyle(GComponent& content, const char* name, const char* font, float size, ax::Color3B color)
{
    auto* text = content.getChild(name)->as<GTextField>();
    REQUIRE(text);
    CHECK_FALSE(text->isTouchable());
    CHECK(text->getTextFormat()->face == font);
    CHECK(text->getFontSize() == size);
    CHECK(text->getColor() == color);
    CHECK(text->getAutoSize() == AutoSizeType::NONE);
}
}  // namespace
#endif

TEST_SUITE("ClickRunModePanel")
{
    TEST_CASE("production header capability")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        CHECK((std::is_base_of_v<gameui::Dialog, gameui::ClickRunModePanel>));
        CHECK((std::is_constructible_v<gameui::ClickRunModePanel, std::int64_t>));
        CHECK((std::is_same_v<decltype(gameui::ClickRunModePanel::show()),
                             std::weak_ptr<gameui::ClickRunModePanel>>));
#endif
    }

    TEST_CASE("absent key shows Run without writing")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        OwnedUserDefaultKeys keys;
        const auto key = keys.character(kCharacterA);
        seedRaw(key, std::nullopt);
        PanelFixture fixture;
        auto panel = fixture.open(kCharacterA);
        checkDraft(*panel, "run");
        CHECK_FALSE(readRaw(key).has_value());
        fixture.close(*panel);
        CHECK_FALSE(readRaw(key).has_value());
#endif
    }

    TEST_CASE("stored zero one and two load without canonicalizing")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        OwnedUserDefaultKeys keys;
        const auto key = keys.character(kCharacterA);
        PanelFixture fixture;
        for (const std::string stored : {"0", "1", "2"})
        {
            INFO("Stored bytes: ", stored);
            seedRaw(key, stored);
            auto panel = fixture.open(kCharacterA);
            checkDraft(*panel, stored == "1" ? "walkThenRun" : "run");
            checkRaw(key, stored);
            fixture.close(*panel);
            checkRaw(key, stored);
        }
#endif
    }

    TEST_CASE("both draft choices save canonically and reopen")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        OwnedUserDefaultKeys keys;
        const auto key = keys.character(kCharacterA);
        PanelFixture fixture;
        for (const bool walk : {false, true})
        {
            INFO("WalkThenRun choice: ", walk);
            const std::string original = walk ? "0" : "2";
            const std::string canonical = walk ? "1" : "0";
            const std::string page = walk ? "walkThenRun" : "run";
            seedRaw(key, original);
            auto panel = fixture.open(kCharacterA);
            click(*panel, walk ? "walkThenRunChoice" : "runChoice");
            checkDraft(*panel, page);
            checkRaw(key, original);
            click(*panel, "saveButton");
            checkRaw(key, canonical);
            fixture.finishHide(*panel);
            auto reopened = fixture.open(kCharacterA);
            checkDraft(*reopened, page);
            checkRaw(key, canonical);
            fixture.close(*reopened);
            checkRaw(key, canonical);
        }
#endif
    }

    TEST_CASE("Cancel and close discard unsaved selection")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        OwnedUserDefaultKeys keys;
        const auto key = keys.character(kCharacterA);
        seedRaw(key, std::string("2"));
        {
            PanelFixture fixture;
            for (const std::string dismissal : {"cancelButton", "closeButton"})
            {
                INFO("Dismissal control: ", dismissal);
                auto panel = fixture.open(kCharacterA);
                click(*panel, "walkThenRunChoice");
                checkDraft(*panel, "walkThenRun");
                checkRaw(key, "2");
                click(*panel, dismissal);
                checkRaw(key, "2");
                fixture.finishHide(*panel);
                checkRaw(key, "2");
                auto reopened = fixture.open(kCharacterA);
                checkDraft(*reopened, "run");
                fixture.close(*reopened);
            }
            auto unsaved = fixture.open(kCharacterA);
            click(*unsaved, "walkThenRunChoice");
            fixture.manager().closeAll();
            CHECK(unsaved->getState() == UIState::None);
            checkRaw(key, "2");
        }
        checkRaw(key, "2");
#endif
    }

    TEST_CASE("malformed storage stays unchanged until explicit choice and Save")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        OwnedUserDefaultKeys keys;
        const auto key = keys.character(kCharacterA);
        PanelFixture fixture;
        for (const std::string stored : {"99", "abc", "", "3", "00"})
        {
            INFO("Malformed bytes: ", stored);
            seedRaw(key, stored);
            auto panel = fixture.open(kCharacterA);
            checkDraft(*panel, "unselected", "读取设置失败，请重新选择后保存。");
            checkRaw(key, stored);
            button(*panel, "saveButton").dispatchEvent(UIEventType::Click);
            CHECK(panel->getState() == UIState::Visible);
            checkRaw(key, stored);
            click(*panel, "cancelButton");
            fixture.finishHide(*panel);
            checkRaw(key, stored);
            auto replacement = fixture.open(kCharacterA);
            checkDraft(*replacement, "unselected", "读取设置失败，请重新选择后保存。");
            click(*replacement, "walkThenRunChoice");
            checkDraft(*replacement, "walkThenRun");
            checkRaw(key, stored);
            click(*replacement, "saveButton");
            checkRaw(key, "1");
            fixture.finishHide(*replacement);
            auto reopened = fixture.open(kCharacterA);
            checkDraft(*reopened, "walkThenRun");
            fixture.close(*reopened);
            checkRaw(key, "1");
        }
#endif
    }

    TEST_CASE("invalid selected identity refuses opening without a write")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        OwnedUserDefaultKeys keys;
        const auto validKey = keys.character(kCharacterA);
        const auto zeroKey = keys.own("input.clickRunMode.0");
        const auto negativeKey = keys.own("input.clickRunMode.-1");
        seedRaw(validKey, std::string("2"));
        seedRaw(zeroKey, std::string("invalid-zero-preimage"));
        seedRaw(negativeKey, std::nullopt);
        PanelFixture fixture;
        fixture.session().selectedCharacterID = kCharacterA;
        for (const std::int64_t invalid : {std::int64_t{0}, std::int64_t{-1}})
        {
            fixture.session().selectedCharacter.characterID = invalid;
            CHECK(ClickRunModePanel::show().expired());
            auto* message = dynamic_cast<MessageDialog*>(fixture.manager().getTopRenderedWidget());
            REQUIRE(message);
            CHECK(message->getChild<GLabel>("textContent")->getText() == "请先选择角色，再打开设置。");
            checkRaw(validKey, "2");
            checkRaw(zeroKey, "invalid-zero-preimage");
            CHECK_FALSE(readRaw(negativeKey).has_value());
            fixture.manager().closeAll();
        }
        checkRaw(validKey, "2");
        checkRaw(zeroKey, "invalid-zero-preimage");
        CHECK_FALSE(readRaw(negativeKey).has_value());
#endif
    }

    TEST_CASE("captured identity beyond 2pow53 stays isolated after session selection changes")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        OwnedUserDefaultKeys keys;
        const auto keyA = keys.character(kCharacterA);
        const auto keyB = keys.character(kCharacterB);
        CHECK(keyA == "input.clickRunMode.9007199254740993");
        CHECK(keyA != keyB);
        const std::vector<std::pair<std::string, std::string>> decoys = {
            {keys.character(kRoundedCharacterA), "1"}, {keys.character(kPendingCharacter), "1"},
            {keys.character(kAccountIdentity), "1"}, {keys.character(101), "1"},
        };
        seedRaw(keyA, std::string("2"));
        seedRaw(keyB, std::string("2"));
        for (const auto& [key, stored] : decoys)
            seedRaw(key, stored);
        PanelFixture fixture;
        fixture.session().selectedCharacter.characterID = kCharacterA;
        fixture.session().selectedCharacter.classID = 101;
        fixture.session().selectedCharacterID = kPendingCharacter;
        fixture.session().account.playerID = kAccountIdentity;
        auto captured = fixture.showSelected();
        checkDraft(*captured, "run");
        fixture.session().selectedCharacter.characterID = kCharacterB;
        fixture.session().selectedCharacterID = kCharacterB;
        click(*captured, "walkThenRunChoice");
        checkDraft(*captured, "walkThenRun");
        checkRaw(keyA, "2");
        checkRaw(keyB, "2");
        click(*captured, "saveButton");
        checkRaw(keyA, "1");
        checkRaw(keyB, "2");
        fixture.finishHide(*captured);
        for (const auto& [key, stored] : decoys)
            checkRaw(key, stored);
        auto other = fixture.showSelected();
        checkDraft(*other, "run");
        click(*other, "runChoice");
        checkRaw(keyB, "2");
        click(*other, "saveButton");
        checkRaw(keyB, "0");
        checkRaw(keyA, "1");
        fixture.finishHide(*other);
        fixture.session().selectedCharacter.characterID = kCharacterA;
        auto reopened = fixture.showSelected();
        checkDraft(*reopened, "walkThenRun");
        fixture.close(*reopened);
        checkRaw(keyA, "1");
        checkRaw(keyB, "0");
        for (const auto& [key, stored] : decoys)
            checkRaw(key, stored);
#endif
    }

    TEST_CASE("published nodes resources and mode pages match the contract")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        OwnedUserDefaultKeys keys;
        const auto key = keys.character(kCharacterA);
        seedRaw(key, std::string("2"));
        PanelFixture fixture;
        auto panel = fixture.open(kCharacterA);
        CHECK(UIPackage::getItemURL("Screen_Town", "ClickRunModePanel") == "ui://iejdjmxgv2crm0");
        auto* object = UIPackage::createObjectFromURL("ui://iejdjmxgv2crm0");
        REQUIRE(object);
        ax::RefPtr<GComponent> published(object->as<GComponent>());
        REQUIRE(published);
        auto* item = published->getPackageItem();
        REQUIRE(item);
        REQUIRE(item->owner);
        CHECK(item->id == "v2crm0");
        CHECK(item->name == "ClickRunModePanel");
        CHECK(item->owner->getId() == "iejdjmxg");
        CHECK(item->owner->getName() == "Screen_Town");
        CHECK(published->getWidth() == 700);
        CHECK(published->getHeight() == 640);
        CHECK(published->getOpaque());
        CHECK(published->getScrollPane() == nullptr);
        CHECK(published->getTransitions().empty());
        CHECK(published->numChildren() == 25);
        auto* mode = published->getController("mode");
        REQUIRE(mode);
        CHECK(mode->getPageCount() == 3);
        CHECK(mode->getSelectedIndex() == 0);
        for (const auto& [id, page] : std::vector<std::pair<std::string, std::string>>{
                 {"0", "unselected"}, {"1", "run"}, {"2", "walkThenRun"}})
            CHECK(mode->getPageNameById(id) == page);
        struct PublishedNode
        {
            const char* id;
            const char* name;
            int x;
            int y;
            int width;
            int height;
            const char* text;
        };
        const PublishedNode nodes[] = {
            {"n0_crm", "frame", 0, 0, 700, 640, nullptr},
            {"n1_crm", "titleText", 32, 18, 560, 38, "设置"},
            {"n2_crm", "closeButton", 624, 10, 60, 60, nullptr},
            {"n13_crm", "audioHeading", 36, 82, 120, 30, "声音"},
            {"n14_crm", "audioApplyNote", 230, 86, 434, 26, "立即生效并自动保存"},
            {"n15_crm", "bgmLabel", 36, 130, 260, 30, "背景音乐"},
            {"n16_crm", "bgmDescription", 36, 162, 306, 26, "城镇与战斗中的音乐"},
            {"n17_crm", "bgmStatusText", 364, 140, 104, 28, ""},
            {"n18_crm", "bgmButton", 494, 132, 170, 50, "关闭音乐"},
            {"n19_crm", "sfxLabel", 36, 204, 260, 30, "音效"},
            {"n20_crm", "sfxDescription", 36, 236, 306, 26, "战斗音效与按钮提示音"},
            {"n21_crm", "sfxStatusText", 364, 214, 104, 28, ""},
            {"n22_crm", "sfxButton", 494, 206, 170, 50, "关闭音效"},
            {"n23_crm", "sectionDivider", 36, 280, 628, 1, nullptr},
            {"n24_crm", "movementHeading", 36, 296, 628, 30, "移动方式"},
            {"n3_crm", "runChoice", 36, 340, 170, 50, "直接跑动"},
            {"n4_crm", "runDescription", 228, 346, 436, 42, "按住方向即可跑动。"},
            {"n5_crm", "runSelected", 40, 392, 160, 22, "已选择"},
            {"n6_crm", "walkThenRunChoice", 36, 420, 170, 50, "先走后跑"},
            {"n7_crm", "walkDescription", 228, 424, 436, 46, "先行走，快速再按同一方向后跑动。"},
            {"n8_crm", "walkSelected", 40, 472, 160, 22, "已选择"},
            {"n9_crm", "applyNote", 36, 506, 628, 40, "仅当前角色；保存后，下次进入城镇或本地战斗时生效。"},
            {"n10_crm", "statusText", 36, 546, 628, 26, ""},
            {"n11_crm", "cancelButton", 164, 580, 170, 50, "不保存移动方式"},
            {"n12_crm", "saveButton", 366, 580, 170, 50, "保存移动方式"},
        };
        for (const auto& expected : nodes)
        {
            INFO("Published node: ", expected.name);
            auto* node = published->getChildById(expected.id);
            REQUIRE(node);
            CHECK(node == published->getChild(expected.name));
            checkGeometry(*node, expected.x, expected.y, expected.width, expected.height);
            if (expected.text)
                CHECK(node->getText() == expected.text);
        }
        auto* frame = published->getChild("frame")->as<GImage>();
        REQUIRE(frame);
        CHECK_FALSE(frame->isTouchable());
        REQUIRE(frame->getPackageItem());
        CHECK(frame->getPackageItem()->id == "su8j1j");
        CHECK(frame->getPackageItem()->owner->getId() == "xsbz3guo");
        REQUIRE(frame->getPackageItem()->scale9Grid);
        for (const char* name : {"runChoice", "walkThenRunChoice", "bgmButton", "sfxButton", "saveButton", "cancelButton", "closeButton"})
        {
            auto* control = published->getChild(name)->as<GButton>();
            REQUIRE(control);
            REQUIRE(control->getPackageItem());
            CHECK(control->getPackageItem()->owner->getId() == "xsbz3guo");
            CHECK(control->getPackageItem()->id == (std::string(name) == "closeButton" ? "edc11c" : "mwfib0"));
            if (std::string(name) != "closeButton")
                REQUIRE(control->getChild("title"));
        }
        checkTextStyle(*published, "titleText", "font-title", 28, ax::Color3B(255, 242, 207));
        for (const char* name : {"audioHeading", "movementHeading"})
            checkTextStyle(*published, name, "font-title", 22, ax::Color3B(255, 242, 207));
        for (const char* name : {"bgmLabel", "sfxLabel"})
            checkTextStyle(*published, name, "font-normal", 22, ax::Color3B(217, 225, 234));
        for (const char* name : {"bgmDescription", "sfxDescription"})
            checkTextStyle(*published, name, "font-normal", 18, ax::Color3B(166, 177, 190));
        for (const char* name : {"bgmStatusText", "sfxStatusText"})
            checkTextStyle(*published, name, "font-normal", 20, ax::Color3B(230, 214, 170));
        auto* divider = published->getChild("sectionDivider")->as<GGraph>();
        REQUIRE(divider);
        CHECK_FALSE(divider->isTouchable());
        for (const char* name : {"runDescription", "walkDescription"})
            checkTextStyle(*published, name, "font-normal", 20, ax::Color3B(217, 225, 234));
        for (const char* name : {"runSelected", "walkSelected"})
            checkTextStyle(*published, name, "font-normal", 18, ax::Color3B(255, 228, 160));
        for (const char* name : {"applyNote", "statusText", "audioApplyNote"})
            checkTextStyle(*published, name, "font-normal", 18, ax::Color3B(230, 214, 170));
        const std::pair<const char*, const char*> nativeFonts[] = {
            {"font-title", "fonts/font-title.ttf"},
            {"font-normal", "fonts/font-normal.ttf"},
        };
        for (const auto& [alias, expectedPath] : nativeFonts)
        {
            bool isTTF = false;
            const auto& actualPath = UIConfig::getRealFontName(alias, &isTTF);
            CHECK(actualPath == expectedPath);
            CHECK(isTTF);
            CHECK(ax::FileUtils::getInstance()->isFileExist(actualPath));
        }
        published->setSize(740, 680);
        checkGeometry(*frame, 0, 0, 740, 680);
        CHECK(published->getChild("closeButton")->getX() == 664);
        CHECK(published->getChild("saveButton")->getY() == 620);
        CHECK(published->getChild("cancelButton")->getY() == 620);
        CHECK(panel->hasBackground());
        CHECK_FALSE(panel->isFullscreen());
        CHECK(panel->getRoot()->getOpaque());
        CHECK(panel->getContent()->getOpaque());
        CHECK_FALSE(panel->getContent()->isDraggable());
        REQUIRE(panel->getBackground());
        panel->getBackground()->dispatchEvent(UIEventType::Click);
        CHECK(panel->getState() == UIState::Visible);
        for (const auto size : {ax::Size(1136, 640), ax::Size(1280, 720)})
        {
            GRoot::getInstance()->setSize(size.width, size.height);
            CHECK(panel->getContent()->getX() == size.width / 2);
            CHECK(panel->getContent()->getY() == size.height / 2);
            CHECK(panel->getContent()->getWidth() == 700);
            CHECK(panel->getContent()->getHeight() == 640);
        }
        checkDraft(*panel, "run");
        click(*panel, "walkThenRunChoice");
        checkDraft(*panel, "walkThenRun");
        checkRaw(key, "2");
        fixture.close(*panel);
        seedRaw(key, std::string("abc"));
        auto malformed = fixture.open(kCharacterA);
        checkDraft(*malformed, "unselected", "读取设置失败，请重新选择后保存。");
        CHECK(malformed->getChild<GTextField>("statusText")->getColor() == ax::Color3B(255, 183, 169));
        fixture.close(*malformed);
        checkRaw(key, "abc");
#endif
    }

    TEST_CASE("audio buttons persist independent preferences immediately across Cancel and reopen")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        OwnedUserDefaultKeys keys;
        const auto key = keys.character(kCharacterA);
        AudioPreferenceGuard preferences;
        seedRaw(key, std::string("2"));
        auto* audio = game::AudioManager::getInstance();
        audio->setMusicEnabled(false);
        audio->setEffectsEnabled(true);
        PanelFixture fixture;
        auto panel = fixture.open(kCharacterA);
        checkAudioPreferences(*panel, false, true);
        click(*panel, "walkThenRunChoice");
        click(*panel, "bgmButton");
        checkAudioPreferences(*panel, true, true);
        click(*panel, "sfxButton");
        checkAudioPreferences(*panel, true, false);
        checkDraft(*panel, "walkThenRun");
        checkRaw(key, "2");
        click(*panel, "cancelButton");
        fixture.finishHide(*panel);
        auto reopened = fixture.open(kCharacterA);
        checkDraft(*reopened, "run");
        checkAudioPreferences(*reopened, true, false);
        click(*reopened, "bgmButton");
        checkAudioPreferences(*reopened, false, false);
        click(*reopened, "closeButton");
        fixture.finishHide(*reopened);
        auto retained = fixture.open(kCharacterA);
        checkAudioPreferences(*retained, false, false);
        click(*retained, "sfxButton");
        checkAudioPreferences(*retained, false, true);
        checkRaw(key, "2");
        fixture.close(*retained);
#endif
    }

    TEST_CASE("Save changes the next applicable setup and not the existing world")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        using namespace mugen::sim;
        OwnedUserDefaultKeys keys;
        const auto key = keys.character(kCharacterA);
        seedRaw(key, std::string("0"));
        gameui::test::ArtifactCacheGuard cache(kCharacterA);
        PanelFixture fixture;
        const auto oldPlayer = selectSessionCharacter(fixture);
        REQUIRE(oldPlayer.clickRunMode == ClickRunMode::Run);
        WorldSetup townSetup;
        townSetup.mode = WorldMode::Town;
        townSetup.roomId = 41;
        townSetup.players.push_back(oldPlayer);
        World live;
        REQUIRE(live.init(townSetup));
        const auto hero = town::spawnTownRole(live, oldPlayer.roleId, oldPlayer.level, {}, 1, 0);
        REQUIRE(hero.value != 0);
        REQUIRE(live.ecs().get<PlayerControlComponent>(hero).clickMode == ClickRunMode::Run);
        const auto offlineBefore = makeExplicitOfflinePlayerSetup(oldPlayer.roleId);
        const auto prewarmBefore = resolveClassPlayerSetup(fixture.session().selectedCharacter.classID);
        REQUIRE(offlineBefore.has_value());
        REQUIRE(prewarmBefore.has_value());
        WorldSetup authoritative;
        authoritative.roomId = 30002;
        authoritative.aiEnabled = false;
        authoritative.players.push_back(oldPlayer);
        const auto authoritativeBytes = mugen::sim::net::encodeWorldSetup(authoritative);
        auto panel = fixture.showSelected();
        click(*panel, "walkThenRunChoice");
        const auto before = snapshotBytes(live);
        const auto hash = live.hash();
        const auto frame = live.frame();
        click(*panel, "saveButton");
        // 同步 Save 前后不推进世界或 Scheduler；比较完整快照，而非只比较选项字段。
        CHECK(live.frame() == frame);
        CHECK(live.hash() == hash);
        CHECK(snapshotBytes(live) == before);
        CHECK(live.setup().players.front().clickRunMode == ClickRunMode::Run);
        CHECK(live.ecs().get<PlayerControlComponent>(hero).clickMode == ClickRunMode::Run);
        checkRaw(key, "1");
        REQUIRE(resolveSessionClickRunMode() == ClickRunMode::WalkThenRun);
        const auto nextLocal = resolveSessionPlayerSetup();
        REQUIRE(nextLocal.has_value());
        CHECK(nextLocal->clickRunMode == ClickRunMode::WalkThenRun);
        auto nextTownSetup = townSetup;
        nextTownSetup.players.front().clickRunMode = *resolveSessionClickRunMode();
        World nextTown;
        REQUIRE(nextTown.init(nextTownSetup));
        const auto nextHero = town::spawnTownRole(nextTown, oldPlayer.roleId, oldPlayer.level, {}, 1, 0);
        REQUIRE(nextHero.value != 0);
        CHECK(nextTown.ecs().get<PlayerControlComponent>(nextHero).clickMode == ClickRunMode::WalkThenRun);
        const auto offlineAfter = makeExplicitOfflinePlayerSetup(oldPlayer.roleId);
        const auto prewarmAfter = resolveClassPlayerSetup(fixture.session().selectedCharacter.classID);
        REQUIRE(offlineAfter.has_value());
        REQUIRE(prewarmAfter.has_value());
        CHECK(offlineBefore->clickRunMode == ClickRunMode::Run);
        CHECK(offlineAfter->clickRunMode == ClickRunMode::Run);
        CHECK(prewarmBefore->clickRunMode == ClickRunMode::Run);
        CHECK(prewarmAfter->clickRunMode == ClickRunMode::Run);
        WorldSetup decoded;
        REQUIRE(mugen::sim::net::decodeWorldSetup(authoritativeBytes, decoded));
        CHECK(decoded.players.front().clickRunMode == ClickRunMode::Run);
        CHECK(mugen::sim::net::encodeWorldSetup(decoded) == authoritativeBytes);
        fixture.finishHide(*panel);
#endif
    }

    TEST_CASE("Showing covered and Hiding callbacks cannot select or save")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        OwnedUserDefaultKeys keys;
        const auto key = keys.character(kCharacterA);
        seedRaw(key, std::string("2"));
        PanelFixture fixture;
        auto panel = fixture.manager().open<ClickRunModePanel>(kCharacterA).lock();
        REQUIRE(panel);
        REQUIRE(panel->getState() == UIState::Showing);
        dispatchPanelControls(*panel);
        checkRaw(key, "2");
        fixture.finishShow(*panel);
        checkDraft(*panel, "run");
        auto cover = MessageDialog::show("Lifecycle coverage").lock();
        REQUIRE(cover);
        fixture.finishShow(*cover);
        REQUIRE(fixture.manager().getTopRenderedWidget() == cover.get());
        dispatchPanelControls(*panel);
        checkRaw(key, "2");
        cover->close();
        REQUIRE(cover->getState() == UIState::Hiding);
        dispatchPanelControls(*panel);
        checkRaw(key, "2");
        fixture.finishHide(*cover);
        fixture.manager().setVisibleByOwner(nullptr, false);
        CHECK_FALSE(panel->getRoot()->isVisible());
        dispatchPanelControls(*panel);
        checkRaw(key, "2");
        fixture.manager().setVisibleByOwner(nullptr, true);
        click(*panel, "walkThenRunChoice");
        panel->close();
        REQUIRE(panel->getState() == UIState::Hiding);
        CHECK_FALSE(button(*panel, "runChoice").isTouchable());
        CHECK_FALSE(button(*panel, "walkThenRunChoice").isTouchable());
        CHECK_FALSE(button(*panel, "saveButton").isTouchable());
        dispatchPanelControls(*panel);
        CHECK(modeController(*panel).getSelectedPage() == "walkThenRun");
        checkRaw(key, "2");
        ax::RefPtr<GButton> hidingSave(&button(*panel, "saveButton"));
        DelayedButtonClick lateSave(*hidingSave);
        fixture.finishHide(*panel);
        advanceDelayedCallbacks();
        CHECK(lateSave.calls() == 1);
        checkRaw(key, "2");
#endif
    }

    TEST_CASE("forced owner teardown rejects retained and delayed clicks")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        OwnedUserDefaultKeys keys;
        const auto key = keys.character(kCharacterA);
        seedRaw(key, std::string("2"));
        PanelFixture fixture;
        fixture.ownerScreen();
        auto* screens = AppContext::get().screenManager();
        for (const bool showing : {true, false})
        {
            INFO("Forced teardown during Showing: ", showing);
            const auto push = screens->pushScreen<Screen>();
            REQUIRE(push.pending());
            screens->update(0.0f);
            REQUIRE(push.committed());
            auto* owner = screens->getCurrentScreen();
            REQUIRE(owner);
            REQUIRE(owner != fixture.ownerScreen());
            ax::RefPtr<GComponent> ownerContent(owner->getContent());
            auto panel = fixture.manager().open<ClickRunModePanel>(kCharacterA).lock();
            REQUIRE(panel);
            ax::RefPtr<GComponent> content(panel->getContent());
            ax::RefPtr<GButton> run(&button(*panel, "runChoice"));
            ax::RefPtr<GButton> walk(&button(*panel, "walkThenRunChoice"));
            ax::RefPtr<GButton> save(&button(*panel, "saveButton"));
            auto* mode = content->getController("mode");
            REQUIRE(mode);
            if (!showing)
            {
                fixture.finishShow(*panel);
                click(*panel, "walkThenRunChoice");
                panel->close();
                REQUIRE(panel->getState() == UIState::Hiding);
            }
            const std::string draft = mode->getSelectedPage();
            REQUIRE(GTween::isTweening(content.get()));
            DelayedButtonClick lateSave(*save);
            const auto pop = screens->popScreen();
            REQUIRE(pop.pending());
            REQUIRE(screens->getCurrentScreen() == owner);
            REQUIRE(GTween::isTweening(content.get()));
            screens->update(0.0f);
            REQUIRE(pop.committed());
            REQUIRE(screens->getCurrentScreen() == fixture.ownerScreen());
            CHECK(panel->getState() == UIState::None);
            CHECK(panel->getUIManager() == nullptr);
            CHECK(panel->getContent() == nullptr);
            CHECK_FALSE(GTween::isTweening(content.get()));
            run->dispatchEvent(UIEventType::Click);
            CHECK(mode->getSelectedPage() == draft);
            walk->dispatchEvent(UIEventType::Click);
            CHECK(mode->getSelectedPage() == draft);
            save->dispatchEvent(UIEventType::Click);
            checkRaw(key, "2");
            advanceDelayedCallbacks();
            CHECK(lateSave.calls() == 1);
            CHECK(mode->getSelectedPage() == draft);
            CHECK_FALSE(GTween::isTweening(content.get()));
            checkRaw(key, "2");
        }
#endif
    }

    TEST_CASE("menu to dialog input boundary remains blocked through Hiding")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        using Key = ax::EventKeyboard::KeyCode;
        using mugen::sim::DirectionKey;
        OwnedUserDefaultKeys keys;
        const auto key = keys.character(kCharacterA);
        keys.own("input.keyBindings");
        seedRaw(key, std::string("2"));
        REQUIRE(KeyBindings::defaults().save());
        REQUIRE(ensurePanelGraphics());
        ghost_render_test::SceneScope runningScene;
        gameui::test::ArtifactCacheGuard cache(kCharacterA);
        PanelFixture fixture;
        REQUIRE(InputFocus::sampler() == nullptr);
        selectSessionCharacter(fixture);
        auto& town = fixture.enterTown();
        auto* sampler = InputFocus::sampler();
        REQUIRE(sampler);
        dispatchKey(Key::KEY_LEFT_ARROW, true);
        dispatchKey(Key::KEY_RIGHT_ARROW, true);
        REQUIRE(sampler->isDirectionKeyDown(DirectionKey::Left));
        REQUIRE(sampler->isDirectionKeyDown(DirectionKey::Right));
        auto* entry = town.getChild<GComponent>("mainMenuButton");
        REQUIRE(entry);
        entry->dispatchEvent(UIEventType::Click);
        ax::RefPtr<GComponent> menu(&publishedChild(*town.getContent(), "MainMenu"));
        auto* slide = GTween::getTween(menu.get(), TweenPropType::X);
        REQUIRE(slide);
        slide->kill(true);
        dispatchKey(Key::KEY_RIGHT_ARROW, false);
        CHECK_FALSE(sampler->isDirectionKeyDown(DirectionKey::Right));
        CHECK(sampler->isDirectionKeyDown(DirectionKey::Left));
        dispatchKey(Key::KEY_UP_ARROW, true);
        CHECK_FALSE(sampler->isDirectionKeyDown(DirectionKey::Up));
        auto* setup = menu->getChild("setupButton")->as<GButton>();
        REQUIRE(setup);
        REQUIRE(setup->isTouchable());
        setup->dispatchEvent(UIEventType::Click);
        auto* opened = dynamic_cast<ClickRunModePanel*>(fixture.manager().getTopRenderedWidget());
        REQUIRE(opened);
        auto panel = std::dynamic_pointer_cast<ClickRunModePanel>(opened->shared_from_this());
        REQUIRE(panel);
        REQUIRE(panel->getState() == UIState::Showing);
        CHECK(InputFocus::sampler() == sampler);
        CHECK_FALSE(sampler->isDirectionKeyDown(DirectionKey::Left));
        CHECK(fixture.manager().hasRenderedWidget());
        dispatchKey(Key::KEY_UP_ARROW, true);
        CHECK_FALSE(sampler->isDirectionKeyDown(DirectionKey::Up));
        auto* closingSlide = GTween::getTween(menu.get(), TweenPropType::X);
        REQUIRE(closingSlide);
        closingSlide->kill(true);
        CHECK(menu->getParent() == nullptr);
        dispatchKey(Key::KEY_UP_ARROW, true);
        CHECK_FALSE(sampler->isDirectionKeyDown(DirectionKey::Up));
        fixture.finishShow(*panel);
        dispatchKey(Key::KEY_LEFT_ARROW, false);
        dispatchKey(Key::KEY_RIGHT_ARROW, true);
        CHECK_FALSE(sampler->isDirectionKeyDown(DirectionKey::Right));
        click(*panel, "cancelButton");
        REQUIRE(panel->getState() == UIState::Hiding);
        CHECK(fixture.manager().hasRenderedWidget());
        dispatchKey(Key::KEY_RIGHT_ARROW, false);
        dispatchKey(Key::KEY_UP_ARROW, true);
        CHECK_FALSE(sampler->isDirectionKeyDown(DirectionKey::Up));
        fixture.finishHide(*panel);
        CHECK_FALSE(fixture.manager().hasRenderedWidget());
        dispatchKey(Key::KEY_UP_ARROW, false);
        dispatchKey(Key::KEY_RIGHT_ARROW, true);
        CHECK(sampler->isDirectionKeyDown(DirectionKey::Right));
        dispatchKey(Key::KEY_RIGHT_ARROW, false);
        CHECK_FALSE(sampler->isDirectionKeyDown(DirectionKey::Right));
        checkRaw(key, "2");
#endif
    }

    TEST_CASE("normal hide clears tweens and reopening reloads storage")
    {
        REQUIRE_MESSAGE(AF_TEST_HAS_CLICK_RUN_MODE_PANEL == 1,
                        "Real production header ui/widgets/settings/ClickRunModePanel.h is required");
#if AF_TEST_HAS_CLICK_RUN_MODE_PANEL
        OwnedUserDefaultKeys keys;
        const auto key = keys.character(kCharacterA);
        seedRaw(key, std::string("0"));
        PanelFixture fixture;
        auto panel = fixture.open(kCharacterA);
        ax::RefPtr<GComponent> content(panel->getContent());
        ax::RefPtr<GButton> retainedSave(&button(*panel, "saveButton"));
        click(*panel, "walkThenRunChoice");
        click(*panel, "cancelButton");
        REQUIRE(GTween::isTweening(content.get()));
        fixture.finishHide(*panel);
        CHECK_FALSE(GTween::isTweening(content.get()));
        advanceDelayedCallbacks();
        checkRaw(key, "0");
        seedRaw(key, std::string("1"));
        auto reopened = fixture.open(kCharacterA);
        checkDraft(*reopened, "walkThenRun");
        CHECK(reopened.get() != panel.get());
        retainedSave->dispatchEvent(UIEventType::Click);
        CHECK(reopened->getState() == UIState::Visible);
        checkDraft(*reopened, "walkThenRun");
        checkRaw(key, "1");
        ax::RefPtr<GComponent> nextContent(reopened->getContent());
        fixture.close(*reopened);
        CHECK_FALSE(GTween::isTweening(nextContent.get()));
        advanceDelayedCallbacks();
        checkRaw(key, "1");
#endif
    }
}
