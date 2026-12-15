#include "WidgetTestContext.h"
#include "ui/battle/LocalBattleMode.h"

#ifdef RUNTIME_IN_AXMOL

#include "net/NetAgent.h"
#include "net/client_game.pb.h"
#include "support/SyntheticPresentationFixture.h"
#include "ui/battle/BattleHudPanel.h"
#include "ui/battle/BattleResultPanel.h"
#include "ui/core/FGUIPackageManager.h"
#include "ui/core/Screen.h"
#include "ui/core/ScreenManager.h"
#include "ui/core/UIWidget.h"

#include <functional>
#include <type_traits>
#include <utility>

namespace gameui
{
namespace
{
static_assert(!std::is_base_of_v<net::NetAgent, UIWidget>);

class WidgetAgent final : public net::NetAgent
{
public:
    void dispatch() { dispatchPush(static_cast<uint16_t>(PB::Game::AccountKickedPush::Id), ""); }
};

class ListeningWidget : public UIWidget
{
public:
    void dispatch() { m_agent.dispatch(); }
    int received() const { return m_received; }
    int deactivated() const { return m_deactivated; }
    int hidden() const { return m_hidden; }

private:
    void onShow() override
    {
        m_agent.listenPush([this](PB::Game::AccountKickedPush&) { ++m_received; });
    }

    void onDeactivate() override
    {
        ++m_deactivated;
        m_agent.detach();
    }

    void onHide() override
    {
        ++m_hidden;
        CHECK(m_deactivated == 1);
        dispatch();
        CHECK(m_received == 1);
    }

    WidgetAgent m_agent;
    int m_received = 0;
    int m_deactivated = 0;
    int m_hidden = 0;
};

class DelayedHideWidget final : public ListeningWidget
{
public:
    std::function<void()> takeCompletion() { return std::move(m_done); }

private:
    void doHideAnimation(std::function<void()> done) override { m_done = std::move(done); }
    std::function<void()> m_done;
};

class WidgetOwnerPage final : public Screen
{
public:
    GComponent* onCreateContent() override { return GComponent::create(); }
};

class PackageHold
{
public:
    explicit PackageHold(std::vector<std::string> paths) : m_paths(std::move(paths))
    {
        REQUIRE(FGUIPackageManager::getInstance().load(m_paths));
    }
    ~PackageHold() { FGUIPackageManager::getInstance().unload(m_paths); }

private:
    std::vector<std::string> m_paths;
};

void checkMissingExport(const std::string& missing, const std::string& present)
{
    test::WidgetTestContext context;
    context.create();
    REQUIRE(AppContext::exists());
    auto* common = UIPackage::getByName("Common_Base");
    REQUIRE(common);
    REQUIRE_FALSE(UIPackage::getByName("Screen_Battle"));
    REQUIRE_FALSE(UIPackage::getByName("Res_SkillIcons"));
    REQUIRE_FALSE(UIPackage::getByName("Res_BuffIcons"));

    // 等长改名，保留真实包的偏移、组件数据和另一面板导出。
    constexpr auto path = "UI/Screen_Battle/Screen_Battle.fui";
    const auto data = ax::FileUtils::getInstance()->getDataFromFile(path);
    REQUIRE(data.getSize() > 0);
    std::string bytes(reinterpret_cast<const char*>(data.getBytes()), data.getSize());
    // 字符串表使用大端 16 位长度，排除同名路径和更长的资源名。
    mugen::test::PresentationBytes encoded;
    encoded.string(missing);
    const std::string entry(encoded.bytes().begin(), encoded.bytes().end());
    const auto pos = bytes.find(entry);
    REQUIRE(pos != std::string::npos);
    REQUIRE(bytes.find(entry, pos + entry.size()) == std::string::npos);
    bytes[pos + sizeof(uint16_t)] = '_';

    {
        PackageHold icons({"UI/Res_SkillIcons", "UI/Res_BuffIcons"});
        mugen::test::IsolatedPresentationVfs vfs;
        REQUIRE(vfs.ready());
        vfs.put(path, bytes);
        PackageHold battle({"UI/Screen_Battle"});
        auto* package = UIPackage::getByName("Screen_Battle");
        REQUIRE(package);
        REQUIRE_FALSE(package->getItemByName(missing));
        auto* renamed = package->getItemByName("_" + missing.substr(1));
        REQUIRE(renamed);
        REQUIRE(renamed->type == PackageItemType::COMPONENT);
        auto* other = package->getItemByName(present);
        REQUIRE(other);
        REQUIRE(other->type == PackageItemType::COMPONENT);

        LocalBattleMode mode;
        UIManager ui;
        if (missing == "BattleHudPanel")
            CHECK(ui.open<BattleHudPanel>(mode).expired());
        else
            CHECK(ui.open<BattleResultPanel>(DungeonBattleResult{}, [] {}, [] {}).expired());
        CHECK_FALSE(ui.getTopRenderedWidget());
        CHECK(UIPackage::getByName("Screen_Battle") == package);
        CHECK(UIPackage::getByName("Common_Base") == common);
        CHECK(UIPackage::getByName("Res_SkillIcons"));
        CHECK(UIPackage::getByName("Res_BuffIcons"));
    }
    CHECK_FALSE(UIPackage::getByName("Screen_Battle"));
    CHECK_FALSE(UIPackage::getByName("Res_SkillIcons"));
    CHECK_FALSE(UIPackage::getByName("Res_BuffIcons"));
}
}  // namespace

TEST_SUITE("UIWidgetExport")
{
    TEST_CASE("retained widget detaches once before hide and ignores subsequent pushes")
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("UIWidgetExport", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        ax::RefPtr<ax::Scene> scene;
        test::WidgetTestContext context;
        context.create();
        scene = ax::Scene::create();
        REQUIRE(scene);
        AppContext::get().init(scene.get());
        scene->onEnter();
        auto& ui = *AppContext::get().uiManager();
        const auto checkClosed = [](ListeningWidget& widget) {
            CHECK(widget.getState() == UIState::None);
            CHECK(widget.deactivated() == 1);
            CHECK(widget.hidden() == 1);
            widget.dispatch();
            CHECK(widget.received() == 1);
        };
        SUBCASE("immediate hide")
        {
            auto widget = ui.open<ListeningWidget>().lock();
            REQUIRE(widget);
            REQUIRE(widget->getState() == UIState::Visible);
            widget->dispatch();
            REQUIRE(widget->received() == 1);
            SUBCASE("normal close") { widget->close(); }
            SUBCASE("forced close") { ui.closeAll(); }
            checkClosed(*widget);
        }
        SUBCASE("owner pop interrupts hide and a late completion cannot hide twice")
        {
            constexpr float step = 1.0f / 60.0f;
            auto& screens = *AppContext::get().screenManager();
            const auto base = screens.pushScreen<WidgetOwnerPage>();
            screens.update(step);
            REQUIRE(base.committed());
            auto* original = screens.getCurrentScreen();
            REQUIRE(original);
            const auto owner = screens.pushScreen<WidgetOwnerPage>();
            screens.update(step);
            REQUIRE(owner.committed());
            REQUIRE(screens.getCurrentScreen() != original);

            auto widget = ui.open<DelayedHideWidget>().lock();
            REQUIRE(widget);
            REQUIRE(widget->getState() == UIState::Visible);
            widget->dispatch();
            REQUIRE(widget->received() == 1);
            widget->close();
            REQUIRE(widget->getState() == UIState::Hiding);
            auto done = widget->takeCompletion();
            REQUIRE(done);
            CHECK(widget->deactivated() == 0);
            CHECK(widget->hidden() == 0);

            const auto pop = screens.popScreen();
            screens.update(step);
            REQUIRE(pop.committed());
            REQUIRE(screens.getCurrentScreen() == original);
            checkClosed(*widget);
            done();
            checkClosed(*widget);
        }
        scene->onExit();
    }

    TEST_CASE("Battle HUD missing from a loaded package releases only the widget references")
    {
        checkMissingExport("BattleHudPanel", "BattleResultPanel");
        CHECK_FALSE(UIPackage::getByName("Common_Base"));
    }

    TEST_CASE("Battle result missing from a loaded package releases only the widget references")
    {
        checkMissingExport("BattleResultPanel", "BattleHudPanel");
        CHECK_FALSE(UIPackage::getByName("Common_Base"));
    }
}
}  // namespace gameui

#endif
