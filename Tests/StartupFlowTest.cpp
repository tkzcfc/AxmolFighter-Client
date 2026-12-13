#include "AppContext.h"
#include "LaunchOptions.h"
#include "StartupController.h"
#include "core/audio/AudioManager.h"
#include "doctest/doctest.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/io/FileUtils.h"
#include "mugen/render/spine/MgSpineUtils.h"
#include "vfs/VirtualFileSystem.h"
#include "resource/ResourceLoaderRegistry.h"
#include "resource/builtin/FguiPackageResource.h"
#include "ui/core/FGUIPackageManager.h"
#include "ui/screens/GameScreen.h"
#include "ui/screens/LoginScreen.h"

#include <chrono>
#include <optional>
#include <thread>
#include <utility>

namespace
{
using Result = StartupController::Result;
using gameui::StartupPhase;
constexpr float kStep = 1.0f / 60;

class BrokenFile final
{
public:
    explicit BrokenFile(const char* path, std::string_view contents = "bad")
    {
        auto memory = vfs::MemoryBackend::create();
        REQUIRE(memory->addFile(path, contents) == vfs::Error::OK);
        m_mount = mugen::io::vfs()->mount("/", memory, {100, vfs::MountFlags::ReadOnly});
        REQUIRE(m_mount != 0);
    }
    ~BrokenFile() { CHECK(mugen::io::vfs()->unmount(m_mount) == vfs::Error::OK); }

private:
    vfs::MountId m_mount = 0;
};

class MissingPage final
{
public:
    explicit MissingPage(const std::string& path)
    {
        // 仅在页文件本身挂载空目录，保留同包描述、骨架、图集和其他页。
        m_mount = mugen::io::vfs()->mountMemory(path, {100, vfs::MountFlags::ReadOnly | vfs::MountFlags::Opaque});
        REQUIRE(m_mount != 0);
    }
    ~MissingPage() { CHECK(mugen::io::vfs()->unmount(m_mount) == vfs::Error::OK); }

private:
    vfs::MountId m_mount = 0;
};

// 其他套件可能已加载配置，临时移出并在场景退出后原样恢复，保留旧行的地址。
class ColdConfig final
{
public:
    ColdConfig() : m_saved(std::exchange(mugen::conf::Config::instance(), mugen::conf::Config{})) {}
    ~ColdConfig() { mugen::conf::Config::instance() = std::move(m_saved); }

private:
    mugen::conf::Config m_saved;
};

class Arguments final
{
public:
    Arguments() { set({}); }
    ~Arguments() { LaunchOptions::init(0, nullptr); }

    void set(std::vector<std::string> options)
    {
        std::vector<char*> argv{nullptr};
        for (auto& option : options)
            argv.push_back(option.data());
        LaunchOptions::init(static_cast<int>(argv.size()), argv.data());
    }
};

class StartupFixture final
{
public:
    StartupFixture()
    {
        REQUIRE_FALSE(AppContext::exists());
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("StartupFlow", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        m_scene = ax::Scene::create();
        m_scene->onEnter();
        // 只控制图标预热的完成时机，包、配置、启动按钮和首屏都走生产实现。
        gameres::ResourceLoaderRegistry::getInstance().registerType<gameres::FguiPackageResource>(
            gameres::ResourceType::FguiPackage, [this](auto resource, const gameres::LoadTaskPtr& task) {
                REQUIRE(gameui::FGUIPackageManager::getInstance().load({resource->getPath()}));
                resource->markAcquired();
                m_tasks.push_back(task);
            });
    }

    ~StartupFixture()
    {
        gameres::ResourceLoaderRegistry::getInstance() = std::move(m_savedRegistry);
        m_pool.clear();
        if (AppContext::exists())
        {
            game::AudioManager::getInstance()->stopBGM();
            AppContext::destroy();
        }
        m_scene->onExit();
    }

    ax::Scene& scene() { return *m_scene.get(); }
    Arguments& arguments() { return m_arguments; }

    void click(const char* name)
    {
        auto* root = m_scene->getChildByName("StartupView");
        REQUIRE(root);
        auto* menu = root->getChildByName("actions");
        REQUIRE(menu);
        auto* button = dynamic_cast<ax::MenuItem*>(menu->getChildByName(name));
        REQUIRE(button);
        button->activate();
    }

    gameres::LoadTaskPtr start(StartupController& flow)
    {
        const auto count = m_tasks.size();
        REQUIRE(flow.update(kStep) == Result::Waiting);
        REQUIRE(flow.state().phase == StartupPhase::Loading);
        for (int i = 0; i < 5 && count == m_tasks.size(); ++i)
            ax::Director::getInstance()->getScheduler()->update(kStep);
        REQUIRE(m_tasks.size() == count + 1);
        return m_tasks.back();
    }

    Result settle(StartupController& flow)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (std::chrono::steady_clock::now() < deadline)
        {
            ax::Director::getInstance()->getScheduler()->update(kStep);
            const auto result = flow.update(kStep);
            if (result != Result::Waiting || flow.state().phase != StartupPhase::Loading)
                return result;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        FAIL("Startup did not settle");
        return Result::Waiting;
    }

private:
    Arguments m_arguments;
    ax::AutoreleasePool m_pool;
    ax::RefPtr<ax::Scene> m_scene;
    gameres::ResourceLoaderRegistry m_savedRegistry = gameres::ResourceLoaderRegistry::getInstance();
    std::vector<gameres::LoadTaskPtr> m_tasks;
};
}  // namespace

TEST_SUITE("StartupFlow")
{
    TEST_CASE("offline validation uses only complete configured values")
    {
        auto& config = mugen::conf::Config::instance();
        if (!config.loaded())
            REQUIRE(config.load("/mugen/config/config.bin"));
        Arguments args;
        CHECK_FALSE(LaunchOptions::offlineBattle().has_value());
        args.set({"--offline-role=mage"});
        CHECK_FALSE(LaunchOptions::offlineBattle().has_value());
        for (const char* bad : {"--offline-room", "--offline-room=-1", "--offline-room=42x",
                                "--offline-room=2147483647", "--offline-room=2147483648"})
        {
            args.set({bad});
            CHECK_FALSE(LaunchOptions::offlineBattle().has_value());
        }
        const std::string room = "--offline-room=2010101";
        for (const char* bad : {"--offline-role=unknown", "--offline-role=0", "--offline-pet=-1",
                                "--autotest-frames=5x", "--autotest-frames=0"})
        {
            args.set({room, bad});
            CHECK_FALSE(LaunchOptions::offlineBattle().has_value());
        }
        const auto& pets = config.table<mugen::conf::PetConfig>();
        REQUIRE_FALSE(pets.empty());
        for (auto cls : mugen::character_class::selectableClasses())
        {
            const auto role = mugen::character_class::defaultRoleId(cls);
            REQUIRE(role.has_value());
            for (const auto id : {static_cast<int32_t>(cls), *role})
            {
                args.set({room, "--offline-role=" + std::to_string(id), "--autotest-frames=5",
                          "--offline-pet=" + std::to_string(pets.front().id)});
                const auto params = LaunchOptions::offlineBattle();
                REQUIRE(params.has_value());
                CHECK(params->roleId == *role);
                CHECK(params->petId == pets.front().id);
                CHECK(params->autotestFrames == 5);
            }
        }
        args.set({room});
        const auto params = LaunchOptions::offlineBattle();
        REQUIRE(params.has_value());
        CHECK(params->roleId == 0);
        CHECK(params->petId == 0);
        CHECK(params->autotestFrames == 0);
    }

    TEST_CASE("a broken base package leaves only the native exit action")
    {
        StartupFixture fixture;
        BrokenFile broken("UI/Common_Base/Common_Base.fui");
        REQUIRE(ax::FileUtils::getInstance()->getFileSize("UI/Common_Base/Common_Base.fui") == 3);
        StartupController flow(fixture.scene());
        CHECK(flow.update(kStep) == Result::Waiting);
        REQUIRE(flow.state().phase == StartupPhase::FatalError);
        CHECK(flow.state().failure == gameui::StartupFailure::Interface);
        CHECK_FALSE(AppContext::exists());
        CHECK_FALSE(fairygui::UIPackage::getByName("Res_Backgrounds"));
        fixture.click("retry");
        CHECK(flow.update(kStep) == Result::Waiting);
        CHECK(flow.state().attempt == 1);
        fixture.click("exit");
        CHECK(flow.update(kStep) == Result::Exit);
    }

    TEST_CASE("cold Spine page failures leave the native exit available without handing off the context")
    {
        StartupFixture fixture;
        bool login = false;
        bool invalid = false;
        SUBCASE("missing loading page") {}
        SUBCASE("missing login page") { login = true; }
        SUBCASE("nonempty loading page cannot decode") { invalid = true; }

        const std::string base = login ? "UI/Screen_Login/ui_fengmian_beijing" : "UI/Common_Base/ui_tx_loading";
        const auto page = base + ".png";
        const auto path = "/" + page;
        auto* fs = mugen::io::vfs();
        REQUIRE(fs->fileSize(path) > 0);
        auto* cache = ax::Director::getInstance()->getTextureCache();
        cache->removeTextureForKey(page);
        cache->removeTextureForKey(path);
        REQUIRE_FALSE(cache->getTextureForKey(path));

        std::optional<MissingPage> missing;
        std::optional<BrokenFile> corrupt;
        if (invalid)
        {
            corrupt.emplace(page.c_str(), std::string(128, 'x'));
            REQUIRE(fs->fileSize(path) == 128);
        }
        else
        {
            missing.emplace(path);
            REQUIRE_FALSE(fs->isFile(path));
        }
        REQUIRE(fs->fileSize("/" + base + ".skel") > 0);
        const auto pages = mugen::collectTexturePaths({base + ".atlas"});
        REQUIRE(pages.size() == 1);
        REQUIRE(pages.front() == page);
        StartupController flow(fixture.scene());
        if (login)
            fixture.start(flow)->complete();
        REQUIRE(fixture.settle(flow) == Result::Waiting);
        REQUIRE(flow.state().phase == StartupPhase::FatalError);
        CHECK(flow.state().failure == gameui::StartupFailure::Interface);
        CHECK_FALSE(AppContext::exists());
        CHECK_FALSE(fairygui::UIPackage::getByName("Common_Base"));
        CHECK_FALSE(fairygui::UIPackage::getByName("Screen_Login"));
        CHECK_FALSE(cache->getTextureForKey(path));
        fixture.click("exit");
        CHECK(flow.update(kStep) == Result::Exit);
        CHECK_FALSE(AppContext::exists());
    }

    TEST_CASE("failed configuration archives are isolated from the retry")
    {
        ColdConfig cold;
        StartupFixture fixture;
        StartupController flow(fixture.scene());
        {
            auto failure = gameui::StartupFailure::GameConfig;
            const char* path = "mugen/config/config.bin";
            SUBCASE("game config") {}
            SUBCASE("avatar")
            {
                failure = gameui::StartupFailure::Avatar;
                path = "mugen/config/avatar.bin";
            }
            BrokenFile broken(path);
            fixture.start(flow)->complete();
            REQUIRE(fixture.settle(flow) == Result::Waiting);
            REQUIRE(flow.state().phase == StartupPhase::RetryableError);
            CHECK(flow.state().failure == failure);
            CHECK_FALSE(mugen::conf::Config::instance().loaded());
            CHECK_FALSE(AppContext::exists());
        }
        fixture.click("retry");
        fixture.start(flow)->complete();
        REQUIRE(fixture.settle(flow) == Result::Running);
        CHECK(flow.state().attempt == 2);
        CHECK(mugen::conf::Config::instance().loaded());
    }

    TEST_CASE("failure releases packages and ten retry clicks create one offline game")
    {
        StartupFixture fixture;
        fixture.arguments().set({"--offline-room=2010101", "--offline-role=swordman"});
        StartupController flow(fixture.scene());
        auto first = fixture.start(flow);
        first->fail("injected icon failure");
        REQUIRE(fixture.settle(flow) == Result::Waiting);
        REQUIRE(flow.state().phase == StartupPhase::RetryableError);
        CHECK(flow.state().failure == gameui::StartupFailure::Resources);
        CHECK_FALSE(AppContext::exists());
        CHECK_FALSE(fairygui::UIPackage::getByName("Res_GeneralIcons"));
        CHECK_FALSE(fairygui::UIPackage::getByName("Common_Base"));
        for (int i = 0; i < 10; ++i)
            fixture.click("retry");
        fixture.click("exit");
        auto second = fixture.start(flow);
        CHECK(flow.state().attempt == 2);
        first->complete();
        CHECK(flow.update(kStep) == Result::Waiting);
        CHECK_FALSE(AppContext::exists());
        second->complete();
        REQUIRE(fixture.settle(flow) == Result::Running);
        auto* screens = AppContext::get().screenManager();
        REQUIRE(dynamic_cast<gameui::GameScreen*>(screens->getCurrentScreen()));
        CHECK(screens->isLoading());
        CHECK_FALSE(AppContext::get().uiManager()->backBlocked());
        const auto children = fairygui::GRoot::getInstance()->getChildren().size();
        CHECK(children == 2);
        CHECK(flow.update(kStep) == Result::Running);
        CHECK(AppContext::get().screenManager() == screens);
    }

    TEST_CASE("online path attaches login and shows one connection mask")
    {
        StartupFixture fixture;
        StartupController flow(fixture.scene());
        fixture.start(flow)->complete();
        REQUIRE(fixture.settle(flow) == Result::Running);
        auto* screens = AppContext::get().screenManager();
        REQUIRE(dynamic_cast<gameui::LoginScreen*>(screens->getCurrentScreen()));
        // 测试版禁止真实连接，同步返回失败并保留重试遮罩。
        auto* root = fairygui::GRoot::getInstance();
        REQUIRE(root->getChildren().size() == 3);
        CHECK(root->getChildAt(2)->isVisible());
        CHECK(AppContext::get().uiManager()->backBlocked());
        CHECK(flow.update(kStep) == Result::Running);
        CHECK(AppContext::get().screenManager() == screens);
        CHECK(root->getChildren().size() == 3);
    }

    TEST_CASE("exit wins over completion and cancelled work cannot affect a later scene")
    {
        StartupFixture fixture;
        gameres::LoadTaskPtr previous;
        {
            StartupController flow(fixture.scene());
            previous = fixture.start(flow);
        }
        CHECK(previous->isCancelled());
        CHECK_FALSE(fixture.scene().getChildByName("StartupView"));
        StartupController flow(fixture.scene());
        auto current = fixture.start(flow);
        previous->complete();
        CHECK(current->isActive());
        current->complete();
        fixture.click("exit");
        fixture.click("exit");
        CHECK(flow.update(kStep) == Result::Exit);
        CHECK(flow.state().phase == StartupPhase::Leaving);
        CHECK(flow.update(kStep) == Result::Exit);
        CHECK_FALSE(AppContext::exists());
        CHECK_FALSE(fairygui::UIPackage::getByName("Common_Base"));
    }
}
