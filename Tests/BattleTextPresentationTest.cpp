#include "doctest/doctest.h"

#include "mugen/core/StdC.h"
#include "ui/battle/BattleTextPresentation.h"

#ifdef RUNTIME_IN_AXMOL

#    include "FairyGUI.h"
#    include "WidgetTestContext.h"
#    include "2d/FontAtlas.h"
#    include "display/FUISprite.h"
#    include "mugen/core/io/FileUtils.h"
#    include "mugen/sim/present/PresentationEvent.h"
#    include "ui/core/FGUIPackageManager.h"
#    include "vfs/VirtualFileSystem.h"

#    include <array>
#    include <initializer_list>
#    include <limits>
#    include <memory>
#    include <optional>
#    include <span>
#    include <string>
#    include <string_view>
#    include <utility>
#    include <vector>

namespace
{
using namespace fairygui;
using gameui::BattleTextPresentation;
using mugen::Entity;
using namespace mugen::sim;

// 夹具只使用已有字体中的数字与空白；这是测试数据，不是缺失正式文本的替代品。
constexpr std::string_view kFightTips = R"json({
    "11":{"textContentId":301,"text":" 1\n2 ","type":1,"priority":-4,"time":0,"nextTips":0,"image":0},
    "12":{"textContentId":301,"text":"2","type":1,"priority":2,"time":0,"nextTips":0,"image":0},
    "13":{"textContentId":301,"text":"3","type":1,"priority":-4,"time":0,"nextTips":0,"image":0},
    "14":{"textContentId":301,"text":"4","type":1,"priority":-5,"time":0,"nextTips":0,"image":0},
    "15":{"textContentId":301,"text":"5","type":1,"priority":3,"time":0,"nextTips":0,"image":0},
    "21":{"textContentId":301,"text":"1","type":2,"priority":-4,"time":0,"nextTips":0,"image":"ui://mipzrni9d0tdi"},
    "22":{"textContentId":301,"text":"2","type":2,"priority":2,"time":0,"nextTips":0,"image":0},
    "23":{"textContentId":301,"text":"3","type":2,"priority":-4,"time":0,"nextTips":0,"image":0},
    "24":{"textContentId":301,"text":"4","type":2,"priority":-5,"time":0,"nextTips":0,"image":0},
    "31":{"textContentId":301,"text":"3","type":1,"priority":-4,"time":-0.0,"nextTips":32,"image":0},
    "32":{"textContentId":301,"text":"4","type":2,"priority":-4,"time":0,"nextTips":31,"image":0},
    "33":{"textContentId":301,"text":"3","type":1,"priority":-4,"time":0,"nextTips":34,"image":0},
    "41":{"textContentId":301,"text":"5","type":1,"priority":-4,"time":1.7976931348623157e308,"nextTips":0,"image":0}
})json";
constexpr std::string_view kSceneNames = R"json({"301":"12","302":"23"})json";
constexpr std::string_view kContentText = R"json({"301":"34","302":"45"})json";

bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;
    auto* view = ax::RenderViewImpl::createWithRect("BattleTextPresentation", ax::Rect(0, 0, 1280, 720));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1280, 720, ResolutionPolicy::SHOW_ALL);
    return true;
}

// 只覆盖这三个精确路径；不可用域用空文件遮蔽下层资源，走正式加载器的空字节分支。
class ScopedTextFiles final
{
public:
    ScopedTextFiles(std::optional<std::string_view> fight = kFightTips,
                    std::optional<std::string_view> scene = kSceneNames,
                    std::optional<std::string_view> content = kContentText)
    {
        const std::array<std::pair<const char*, std::optional<std::string_view>>, 3> files{{
            {"UI/fight_tips.json", fight}, {"UI/scene_names.json", scene}, {"UI/content_text.json", content}}};
        auto backend = std::make_shared<vfs::MemoryBackend>();
        for (const auto& [path, bytes] : files)
            REQUIRE(backend->addFile(path, bytes.value_or(std::string_view{})) == vfs::Error::OK);
        m_mount = mugen::io::vfs()->mount("/", std::move(backend), vfs::MountOptions{100, 0});
        REQUIRE_NE(m_mount, 0U);
    }
    ~ScopedTextFiles() { mugen::io::vfs()->unmount(m_mount); }

private:
    vfs::MountId m_mount = 0;
};

// 包占用覆盖节点的自动释放引用与已排队渲染；不操作其它拥有者的包或缓存。
class HudPackages final
{
public:
    explicit HudPackages(gameui::test::WidgetTestContext& context) : m_context(context)
    {
        if (!gameui::FGUIPackageManager::getInstance().load(m_paths))
            FAIL("Failed to load the required battle HUD packages");
    }
    ~HudPackages()
    {
        auto* renderer = ax::Director::getInstance()->getRenderer();
        renderer->render();
        m_context.clearAutoreleasedObjects();
        renderer->render();
        gameui::FGUIPackageManager::getInstance().unload({m_paths.rbegin(), m_paths.rend()});
    }

private:
    gameui::test::WidgetTestContext& m_context;
    const std::vector<std::string> m_paths{
        "UI/Common_Base", "UI/Res_SkillIcons", "UI/Res_BuffIcons", "UI/Screen_Battle"};
};

template <class T>
T& child(GComponent& parent, const char* name)
{
    auto* object = parent.getChild(name);
    REQUIRE(object);
    auto* typed = object->as<T>();
    REQUIRE(typed);
    return *typed;
}

// 直接实例化正式 HUD，保留其真实父节点和控制区；不需要输入或相机替身。
class TextFixture final
{
public:
    TextFixture()
    {
        REQUIRE(ensureGraphics());
        m_context.create();
        m_packages.emplace(m_context);
        auto* object = UIPackage::createObject("Screen_Battle", "BattleHudPanel");
        REQUIRE(object);
        m_hud = object->as<GComponent>();
        REQUIRE(m_hud);
        m_hud->setSize(1280, 720);
    }
    ~TextFixture()
    {
        m_widget.reset();
        ax::Director::getInstance()->getRenderer()->render();
    }

    GComponent& hud() { return *m_hud; }
    GComponent& root() { return child<GComponent>(*m_hud, "battleText"); }
    GBasicTextField& small() { return child<GBasicTextField>(root(), "smallTipText"); }
    GBasicTextField& large() { return child<GBasicTextField>(root(), "largeTipText"); }
    GGroup& group() { return child<GGroup>(root(), "largeTipGroup"); }
    GLoader& image() { return child<GLoader>(root(), "largeTipImage"); }
    GBasicTextField& title() { return child<GBasicTextField>(root(), "sceneTitleText"); }
    GBasicTextField& denial() { return child<GBasicTextField>(root(), "portalDeniedText"); }
    void open() { m_widget = std::make_unique<BattleTextPresentation>(root()); }
    void destroyWidget() { m_widget.reset(); }
    BattleTextPresentation& widget() { return *m_widget; }
    void accept(std::initializer_list<PresentationEvent> events, Entity localPlayer = {})
    {
        m_widget->accept(std::span<const PresentationEvent>(events.begin(), events.size()), localPlayer);
    }

private:
    gameui::test::WidgetTestContext m_context;
    std::optional<HudPackages> m_packages;
    ax::RefPtr<GComponent> m_hud;
    std::unique_ptr<BattleTextPresentation> m_widget;
};

PresentationEvent textEvent(PresentationPayload payload, Entity recipient = {})
{
    return {0, recipient, 0, 0, std::move(payload)};
}

Entity localRole()
{
    return Entity{(2U << Entity::kIndexBits) | 7U};
}

void checkHidden(const GObject& object)
{
    CHECK_FALSE(object.isVisible());
    CHECK_EQ(object.getAlpha(), doctest::Approx(0.0f));
}

void checkCleared(TextFixture& fixture)
{
    checkHidden(fixture.small());
    checkHidden(fixture.group());
    checkHidden(fixture.title());
    checkHidden(fixture.denial());
    for (auto* text : {&fixture.small(), &fixture.large(), &fixture.title(), &fixture.denial()})
        CHECK(text->getText().empty());
    CHECK_FALSE(fixture.image().isVisible());
    CHECK(fixture.image().getURL().empty());
}

// 字形定义与保存的字符串是公开可观测事实，不据此声称实际像素或完整字形覆盖。
void requireDigitDefinitions(GTextField& text, std::u32string_view digits)
{
    text.getTextSize();
    auto* label = dynamic_cast<ax::Label*>(text.displayObject());
    REQUIRE(label);
    // 只读取公开的字体图集定义；这不证明字符被实际绘制。
    auto* atlas = label->getFontAtlas();
    REQUIRE(atlas);
    for (char32_t digit : digits)
    {
        ax::FontLetterDefinition definition{};
        REQUIRE(atlas->getLetterDefinitionForChar(digit, definition));
        CHECK(definition.validDefinition);
    }
}

void finishZeroHold(TextFixture& fixture)
{
    fixture.widget().update(1.0);
    fixture.widget().update(0.0);
}
}  // namespace

TEST_SUITE("BattleTextPresentation")
{
    TEST_CASE("published HUD bindings stay noninteractive and text domains fail independently")
    {
        std::optional<std::string_view> fight = kFightTips;
        std::optional<std::string_view> scene = kSceneNames;
        std::optional<std::string_view> content = kContentText;
        bool fightAvailable = true;
        bool sceneAvailable = true;
        bool contentAvailable = true;
        SUBCASE("valid fixture domains") {}
        SUBCASE("all fixture domains unavailable through empty bytes")
        {
            fight.reset();
            scene.reset();
            content.reset();
            fightAvailable = sceneAvailable = contentAvailable = false;
        }
        SUBCASE("invalid fight domain leaves title and denial available")
        {
            fight = "{";
            fightAvailable = false;
        }
        SUBCASE("empty fight domain leaves title and denial available")
        {
            fight.reset();
            fightAvailable = false;
        }
        SUBCASE("empty scene domain leaves tip and denial available")
        {
            scene.reset();
            sceneAvailable = false;
        }
        SUBCASE("invalid content domain leaves tip and title available")
        {
            content = "[]";
            contentAvailable = false;
        }
        SUBCASE("empty content domain leaves tip and title available")
        {
            content.reset();
            contentAvailable = false;
        }
        ScopedTextFiles files(fight, scene, content);
        TextFixture fixture;
        auto* package = UIPackage::getByName("Screen_Battle");
        REQUIRE(package);
        CHECK_EQ(package->getId(), "mipzrni9");
        CHECK(fixture.hud().getPackageItem() == package->getItemByName("BattleHudPanel"));
        auto& root = fixture.root();
        auto* exported = package->getItem("btxt5");
        REQUIRE(exported);
        CHECK_EQ(exported->name, "BattleTextPresentation");
        CHECK(exported->type == PackageItemType::COMPONENT);
        CHECK(root.getPackageItem() == exported);
        CHECK_EQ(root.getResourceURL(), "ui://mipzrni9btxt5");
        CHECK(root.getParent() == &fixture.hud());
        CHECK_EQ(root.numChildren(), 6);
        CHECK(root.getSize().equals(ax::Size(1280, 720)));
        CHECK(root.isVisible());
        CHECK_FALSE(root.isTouchable());
        CHECK_FALSE(root.getOpaque());
        CHECK_FALSE(root.isOverflowHidden());
        CHECK(root.getMask() == nullptr);
        CHECK(root.getScrollPane() == nullptr);
        CHECK(root.hitTest(ax::Vec2::ZERO, nullptr) == nullptr);
        CHECK(fixture.large().getGroup() == &fixture.group());
        CHECK(fixture.image().getGroup() == &fixture.group());
        CHECK(fixture.large().isVisible());
        CHECK(fixture.image().getURL().empty());
        CHECK_FALSE(fixture.image().isVisible());
        for (int index = 0; index < root.numChildren(); ++index)
            CHECK_FALSE(root.getChildAt(index)->isTouchable());
        for (auto* text : {&fixture.small(), &fixture.title(), &fixture.denial()})
        {
            checkHidden(*text);
            CHECK(text->getText().empty());
        }
        checkHidden(fixture.group());
        for (auto* slot : std::array<GObject*, 4>{&fixture.small(), &fixture.group(), &fixture.title(), &fixture.denial()})
            for (const auto* name : {"playerStatus", "pauseButton", "skillPad", "joystick"})
            {
                auto& control = child<GObject>(fixture.hud(), name);
                const ax::Rect slotRect(slot->getX(), slot->getY(), slot->getWidth(), slot->getHeight());
                const ax::Rect controlRect(control.getX(), control.getY(), control.getWidth(), control.getHeight());
                REQUIRE_GT(controlRect.size.width, 0.0f);
                REQUIRE_GT(controlRect.size.height, 0.0f);
                CHECK_FALSE(slotRect.intersectsRect(controlRect));
            }

        fixture.open();
        checkCleared(fixture);
        const auto local = localRole();
        fixture.accept({textEvent(FightTip{41}), textEvent(SceneTitle{301}),
                        textEvent(PortalDenied{PortalDenialReason::KeyShortage, 301, Entity{9}}, local)}, local);
        fixture.widget().update(0.75);
        CHECK_EQ(fixture.small().isVisible(), fightAvailable);
        CHECK_EQ(fixture.title().isVisible(), sceneAvailable);
        CHECK_EQ(fixture.denial().isVisible(), contentAvailable);
        if (fightAvailable)
        {
            CHECK(fixture.small().getText() == "5");
            CHECK(fixture.small().isVisible());
            requireDigitDefinitions(fixture.small(), U"5");
        }
        if (sceneAvailable)
        {
            CHECK(fixture.title().getText() == "12");
            requireDigitDefinitions(fixture.title(), U"12");
        }
        if (contentAvailable)
        {
            CHECK(fixture.denial().getText() == "34");
            requireDigitDefinitions(fixture.denial(), U"34");
        }
        fixture.destroyWidget();
        checkCleared(fixture);
    }

    TEST_CASE("signed tip priorities zero holds deferred cycles and binary64 holds use public state")
    {
        ScopedTextFiles files;
        TextFixture fixture;
        fixture.open();
        SUBCASE("small equal priority replaces while greater priorities retain FIFO")
        {
            fixture.accept({textEvent(FightTip{11})});
            CHECK(fixture.small().getText() == " 1\n2 ");
            CHECK_FALSE(fixture.small().isUBBEnabled());
            CHECK(fixture.small().getTemplateVars() == nullptr);
            requireDigitDefinitions(fixture.small(), U"12");
            fixture.widget().update(0.1);
            CHECK_EQ(fixture.small().getAlpha(), doctest::Approx(0.5f));
            fixture.accept({textEvent(FightTip{12})});
            CHECK(fixture.small().getText() == " 1\n2 ");
            fixture.accept({textEvent(FightTip{13})});
            CHECK(fixture.small().getText() == "3");
            CHECK_EQ(fixture.small().getAlpha(), doctest::Approx(0.0f));
            finishZeroHold(fixture);
            CHECK(fixture.small().getText() == "2");
            fixture.accept({textEvent(FightTip{14}), textEvent(FightTip{15})});
            CHECK(fixture.small().getText() == "4");
            finishZeroHold(fixture);
            CHECK(fixture.small().getText() == "5");
            finishZeroHold(fixture);
            checkHidden(fixture.small());
        }
        SUBCASE("large equal priority queues and strict smaller interruption discards pending tips")
        {
            fixture.accept({textEvent(FightTip{21})});
            fixture.widget().update(0.1);
            CHECK_EQ(fixture.group().getAlpha(), doctest::Approx(0.5f));
            CHECK_GT(fixture.large().getAlpha(), 0.0f);
            CHECK_GT(fixture.image().getAlpha(), 0.0f);
            CHECK(fixture.image().isVisible());
            CHECK_EQ(fixture.image().getURL(), "ui://mipzrni9d0tdi");
            CHECK(fixture.image().isShrinkOnly());
            CHECK(fixture.image().getFill() == LoaderFillType::SCALE);
            auto* package = UIPackage::getByName("Screen_Battle");
            REQUIRE(package);
            auto* item = package->getItem("d0tdi");
            REQUIRE(item);
            REQUIRE(item->spriteFrame);
            auto* sprite = fixture.image().getSprite();
            REQUIRE(sprite);
            REQUIRE(sprite->getSpriteFrame());
            CHECK(sprite->getTexture() == item->spriteFrame->getTexture());
            CHECK(sprite->getTexture() != UIPackage::getEmptyTexture());
            const auto actual = sprite->getSpriteFrame()->getRectInPixels();
            const auto expected = item->spriteFrame->getRectInPixels();
            CHECK_EQ(actual.origin.x, expected.origin.x);
            CHECK_EQ(actual.origin.y, expected.origin.y);
            CHECK_EQ(actual.size.width, expected.size.width);
            CHECK_EQ(actual.size.height, expected.size.height);
            requireDigitDefinitions(fixture.large(), U"1");
            fixture.accept({textEvent(FightTip{22}), textEvent(FightTip{23})});
            CHECK(fixture.large().getText() == "1");
            finishZeroHold(fixture);
            CHECK(fixture.large().getText() == "2");
            CHECK_FALSE(fixture.image().isVisible());
            finishZeroHold(fixture);
            CHECK(fixture.large().getText() == "3");
            fixture.widget().clear();
            fixture.accept({textEvent(FightTip{21}), textEvent(FightTip{22}), textEvent(FightTip{24})});
            CHECK(fixture.large().getText() == "4");
            CHECK_EQ(fixture.group().getAlpha(), doctest::Approx(0.0f));
            finishZeroHold(fixture);
            checkHidden(fixture.group());
            fixture.widget().update(5.0);
            checkHidden(fixture.group());
        }
        SUBCASE("positive successors cross lanes on later updates without recursively draining a cycle")
        {
            fixture.accept({textEvent(FightTip{31})});
            CHECK(fixture.small().getText() == "3");
            fixture.widget().update(100.0);
            checkHidden(fixture.small());
            checkHidden(fixture.group());
            fixture.widget().update(0.0);
            CHECK(fixture.large().getText() == "4");
            CHECK(fixture.group().isVisible());
            CHECK_EQ(fixture.group().getAlpha(), doctest::Approx(0.0f));
            fixture.widget().update(100.0);
            checkHidden(fixture.group());
            checkHidden(fixture.small());
            fixture.widget().update(0.0);
            CHECK(fixture.small().getText() == "3");
            CHECK(fixture.small().isVisible());
            CHECK_EQ(fixture.small().getAlpha(), doctest::Approx(0.0f));
        }
        SUBCASE("missing successor preserves the parent and lets queued and later tips continue")
        {
            fixture.accept({textEvent(FightTip{33}), textEvent(FightTip{12})});
            CHECK(fixture.small().getText() == "3");
            CHECK(fixture.small().isVisible());
            fixture.widget().update(0.1);
            CHECK_EQ(fixture.small().getAlpha(), doctest::Approx(0.5f));
            fixture.widget().update(1.0);
            checkHidden(fixture.small());
            fixture.widget().update(0.0);
            CHECK(fixture.small().getText() == "2");
            CHECK(fixture.small().isVisible());
            finishZeroHold(fixture);
            checkHidden(fixture.small());
            fixture.accept({textEvent(FightTip{13})});
            CHECK(fixture.small().getText() == "3");
            CHECK(fixture.small().isVisible());
            finishZeroHold(fixture);
            checkHidden(fixture.small());
        }
        SUBCASE("finite maximum hold survives a huge partial delta and still completes without float infinity")
        {
            fixture.accept({textEvent(FightTip{41})});
            fixture.widget().update(0.25);
            constexpr double halfHold = std::numeric_limits<double>::max() / 2.0;
            fixture.widget().update(halfHold);
            CHECK(fixture.small().isVisible());
            CHECK(fixture.small().getText() == "5");
            CHECK_EQ(fixture.small().getAlpha(), doctest::Approx(1.0f));
            fixture.widget().update(halfHold);
            fixture.widget().update(0.25);
            checkHidden(fixture.small());
        }
    }

    TEST_CASE("title motion denial recipient and restart clocks and clear are independent")
    {
        ScopedTextFiles files;
        TextFixture fixture;
        fixture.open();
        const auto base = fixture.title().getPosition();
        fixture.accept({textEvent(SceneTitle{301})});
        fixture.widget().update(0.25);
        checkHidden(fixture.title());
        CHECK(fixture.title().getPosition() == base);
        fixture.widget().update(0.5);
        CHECK(fixture.title().isVisible());
        CHECK(fixture.title().getText() == "12");
        CHECK_EQ(fixture.title().getAlpha(), doctest::Approx(0.5f));
        CHECK_EQ(fixture.title().getX(), doctest::Approx(base.x + 2.5f));
        fixture.widget().update(0.25);
        CHECK_EQ(fixture.title().getAlpha(), doctest::Approx(1.0f));
        CHECK_EQ(fixture.title().getX(), doctest::Approx(base.x + 5.0f));
        fixture.widget().update(0.5);
        CHECK_EQ(fixture.title().getX(), doctest::Approx(base.x + 10.0f));
        fixture.widget().update(0.5);
        CHECK_EQ(fixture.title().getX(), doctest::Approx(base.x + 15.0f));
        fixture.widget().update(0.25);
        CHECK_EQ(fixture.title().getAlpha(), doctest::Approx(0.5f));
        CHECK_EQ(fixture.title().getX(), doctest::Approx(base.x + 17.5f));
        CHECK_EQ(fixture.title().getY(), doctest::Approx(base.y));
        fixture.widget().update(0.25);
        checkHidden(fixture.title());
        CHECK(fixture.title().getPosition() == base);
        fixture.accept({textEvent(SceneTitle{301})});
        fixture.widget().update(0.75);
        fixture.accept({textEvent(SceneTitle{302})});
        checkHidden(fixture.title());
        CHECK(fixture.title().getPosition() == base);
        fixture.widget().update(0.75);
        CHECK(fixture.title().getText() == "23");
        CHECK_EQ(fixture.title().getAlpha(), doctest::Approx(0.5f));

        const auto local = localRole();
        const Entity wrongGeneration{(1U << Entity::kIndexBits) | 7U};
        const Entity portal{(2U << Entity::kIndexBits) | 9U};
        const PortalDenied denied{PortalDenialReason::KeyShortage, 301, portal};
        fixture.accept({textEvent(denied)}, {});
        checkHidden(fixture.denial());
        fixture.accept({textEvent(denied, wrongGeneration)}, local);
        checkHidden(fixture.denial());
        fixture.accept({textEvent(PortalDenied{PortalDenialReason::KeyShortage, 301, local}, portal)}, local);
        checkHidden(fixture.denial());
        fixture.accept({textEvent(denied, local)}, local);
        CHECK(fixture.denial().isVisible());
        CHECK(fixture.denial().getText() == "34");
        CHECK_EQ(fixture.denial().getAlpha(), doctest::Approx(1.0f));
        const auto denialPosition = fixture.denial().getPosition();
        fixture.widget().update(0.75);
        fixture.accept({textEvent(PortalDenied{PortalDenialReason::KeyShortage, 302, portal}, local)}, local);
        CHECK(fixture.denial().getText() == "45");
        fixture.widget().update(0.75);
        CHECK(fixture.denial().isVisible());
        CHECK(fixture.denial().getPosition() == denialPosition);
        fixture.widget().update(0.25);
        checkHidden(fixture.denial());

        fixture.accept({textEvent(FightTip{11}), textEvent(FightTip{12}),
                        textEvent(FightTip{21}), textEvent(FightTip{22}), textEvent(SceneTitle{301}),
                        textEvent(denied, local)}, local);
        fixture.widget().update(0.1);
        fixture.widget().clear();
        checkCleared(fixture);
        CHECK(fixture.title().getPosition() == base);
        CHECK(fixture.denial().getPosition() == denialPosition);
        fixture.widget().update(100.0);
        checkCleared(fixture);
        fixture.accept({textEvent(FightTip{13})});
        CHECK(fixture.small().getText() == "3");
        finishZeroHold(fixture);
        checkHidden(fixture.small());
        checkHidden(fixture.group());
    }
}

#endif
