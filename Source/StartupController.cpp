#include "StartupController.h"

#include "AppContext.h"
#include "LaunchOptions.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/io/FileUtils.h"
#include "mugen/render/spine/MgSpineUtils.h"
#include "resource/builtin/FguiPackageResource.h"
#include "ui/core/FGUIPackageManager.h"
#include "ui/screens/GameScreen.h"
#include "ui/screens/LoginScreen.h"
#include "vfs/VirtualFileSystem.h"

#include <chrono>
#include <exception>
#include <future>
#include <utility>

namespace
{
using namespace fairygui;
using gameui::StartupFailure;
using gameui::StartupPhase;

bool hasComponent(UIPackage& package, const char* name)
{
    // 若条目不存在，直接调用 createObject 在调试版会断言。
    auto* item = package.getItemByName(name);
    if (!item || item->type != PackageItemType::COMPONENT)
    {
        AXLOGE("Startup: invalid component '{}/{}'", package.getName(), name);
        return false;
    }
    return true;
}

GComponent* probe(UIPackage& package, const char* name)
{
    if (!hasComponent(package, name))
        return nullptr;
    return dynamic_cast<GComponent*>(UIPackage::createObject(package.getName(), name));
}

bool validateSpinePages(const std::string& atlas)
{
    // Spine 页不在 FairyGUI 的图集列表里，须在创建任何探测控件前逐页确认可绘制。
    const auto pages = mugen::collectTexturePaths({atlas});
    if (pages.empty())
    {
        AXLOGE("Startup: no texture pages in Spine atlas '{}'", atlas);
        return false;
    }
    auto* textures = ax::Director::getInstance()->getTextureCache();
    for (const auto& page : pages)
    {
        // 引擎在 VFS 未命中时会回落原生目录，缓存也可能仍有旧页。
        const auto path = page.starts_with('/') ? page : "/" + page;
        if (mugen::io::vfs()->fileSize(path) <= 0)
        {
            AXLOGE("Startup: missing Spine texture '{}' from '{}'", page, atlas);
            return false;
        }
        auto* texture = textures->addImage(page);
        if (!texture || !texture->getBackendTexture() || texture->getPixelsWide() <= 0 || texture->getPixelsHigh() <= 0)
        {
            AXLOGE("Startup: invalid Spine texture '{}' from '{}'", page, atlas);
            return false;
        }
    }
    return true;
}

bool hasVisualFiles(UIPackage& package)
{
    // FairyGUI 创建加载动画时会直接使用骨架，缺文件时须在构造控件前退出。
    const auto items = gameui::FGUIPackageManager::collectPackageItems(&package);
    auto* files = ax::FileUtils::getInstance();
    for (auto* item : items.atlasItems)
        if (files->getFileSize(item->file) <= 0)
        {
            AXLOGE("Startup: missing interface atlas '{}'", item->file);
            return false;
        }
    for (auto* item : items.spineItems)
    {
        const auto atlas = gameui::FGUIPackageManager::deriveSpineAtlas(item->file);
        if (files->getFileSize(item->file) <= 0 || files->getFileSize(atlas) <= 0)
        {
            AXLOGE("Startup: missing skeleton or atlas for '{}'", item->file);
            return false;
        }
        if (!validateSpinePages(atlas))
            return false;
    }
    return true;
}

bool validateBasePackage()
{
    // 探测对象必须先于失败批次卸载，避免它们在帧末自动释放时借用已卸载的包。
    ax::AutoreleasePool pool;
    auto& package = *UIPackage::getByName("Common_Base");
    if (!hasVisualFiles(package) || !hasVisualFiles(*UIPackage::getByName("Res_Backgrounds")))
        return false;
    auto* loading = probe(package, "LoadingLayer");
    auto* mask = dynamic_cast<GButton*>(probe(package, "ConnectMaskLayer"));
    auto* dialog = probe(package, "MessageDialog");
    auto* back = dynamic_cast<GButton*>(probe(package, "ButtonBack"));
    if (!loading || !mask || !dialog || !back)
        return false;

    auto* message = dynamic_cast<GLabel*>(dialog->getChild("textContent"));
    auto* buttons = dialog->getController("c1");
    return dynamic_cast<GTextField*>(loading->getChild("loadingStatus")) &&
           dynamic_cast<GProgressBar*>(loading->getChild("progressBar")) &&
           dynamic_cast<GTextField*>(mask->getChild("title")) && message &&
           dynamic_cast<GTextField*>(message->getChild("title")) && buttons && buttons->hasPage("single") &&
           buttons->hasPage("double") && dynamic_cast<GButton*>(dialog->getChild("confirmButtonCenter")) &&
           dynamic_cast<GButton*>(dialog->getChild("confirmButton")) &&
           dynamic_cast<GButton*>(dialog->getChild("cancelButton"));
}

bool validateLoginPackage()
{
    ax::AutoreleasePool pool;
    auto& package = *UIPackage::getByName("Screen_Login");
    if (!hasVisualFiles(package) || !hasComponent(package, "LoginScreen"))
        return false;
    auto* login = probe(package, "LoginDialog");
    if (!login)
        return false;
    for (const char* name : {"usernameInput", "passwordInput"})
    {
        auto* field = dynamic_cast<GComponent*>(login->getChild(name));
        if (!field || !dynamic_cast<GTextInput*>(field->getChild("input")))
            return false;
    }
    return dynamic_cast<GButton*>(login->getChild("loginButton")) &&
           dynamic_cast<GButton*>(login->getChild("toRegisterButton"));
}

bool finished(const std::future<bool>& work)
{
    return !work.valid() || work.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}
}  // namespace

// 每次尝试只轮询自己的加载器和两个任务，不向调度器传递场景或控制器指针。
class StartupController::Batch final
{
public:
    explicit Batch(std::unique_ptr<ResidentResources> resources) : m_resources(std::move(resources))
    {
        // 配置加载会写入目标对象。使用批次私有的归档，失败或取消都不会发布半份配置。
        if (!mugen::conf::Config::instance().loaded())
            m_gameWork = std::async(std::launch::async, [&game = m_game] { return game.load("/mugen/config/config.bin"); });
        m_avatarWork = std::async(std::launch::async, [&avatar = m_avatar] { return avatar.load("/mugen/config/avatar.bin"); });
        auto& loader = m_resources->loader();
        loader.add<gameres::FguiPackageResource>("UI/Res_GeneralIcons", true, false);
        loader.start({}, {});
    }

    ~Batch()
    {
        // 取消加载器只撤下主线程回调。配置任务独立使用 VFS，离场前必须等读写结束。
        m_resources.reset();
        if (m_gameWork.valid())
            m_gameWork.wait();
        if (m_avatarWork.valid())
            m_avatarWork.wait();
    }

    bool poll(float& progress)
    {
        const bool gameDone = finished(m_gameWork);
        const bool avatarDone = finished(m_avatarWork);
        auto& loader = m_resources->loader();
        // 配置两项各占一份，图标预热按加载器报告的实际进度计一份。
        progress = (gameDone + avatarDone + loader.getProgress()) / 3.0f;
        return gameDone && avatarDone && loader.isFinished();
    }

    StartupFailure finish()
    {
        const auto failed = m_resources->loader().getFailedResources();
        for (const auto& resource : failed)
            AXLOGE("Startup: failed to load '{}': {}", resource->getKey(), resource->getError());
        if (m_gameWork.valid() && !m_gameWork.get())
        {
            AXLOGE("Startup: failed to load /mugen/config/config.bin");
            return StartupFailure::GameConfig;
        }
        if (!m_avatarWork.get())
        {
            AXLOGE("Startup: failed to load /mugen/config/avatar.bin");
            return StartupFailure::Avatar;
        }
        if (!failed.empty())
            return StartupFailure::Resources;

        if (m_game.loaded())
            mugen::conf::Config::instance() = std::move(m_game);
        // 动作图借用同一归档的时间轴节点，移动 map 保留这些节点的地址。
        *mugen::AvatarAssetCache::getInstance() = std::move(m_avatar);
        return StartupFailure::None;
    }

    std::unique_ptr<ResidentResources> takeResources() { return std::move(m_resources); }

private:
    std::unique_ptr<ResidentResources> m_resources;
    mugen::conf::Config m_game;
    mugen::AvatarAssetCache m_avatar;
    std::future<bool> m_gameWork;
    std::future<bool> m_avatarWork;
};

StartupController::StartupController(ax::Scene& scene) : m_scene(scene), m_view(scene)
{
    m_view.render(m_state);
}

StartupController::~StartupController()
{
    release();
}

void StartupController::release()
{
    m_initial.cancel();
    if (m_holdsLoginPackage)
    {
        gameui::FGUIPackageManager::getInstance().unload({"UI/Screen_Login"});
        m_holdsLoginPackage = false;
    }
    m_batch.reset();
    if (m_ownsContext)
    {
        AppContext::destroy();
        m_ownsContext = false;
    }
}

void StartupController::fail(StartupFailure failure)
{
    release();
    m_state.failure = failure;
    m_state.phase = failure == StartupFailure::Interface ? StartupPhase::FatalError : StartupPhase::RetryableError;
    m_state.progress01 = -1.0f;
}

void StartupController::prepare()
{
    if (AppContext::exists())
    {
        AXLOGE("Startup: another scene owns the application context");
        fail(StartupFailure::Interface);
        return;
    }
    auto resources = ResidentResources::acquire();
    if (!resources || !validateBasePackage())
    {
        AXLOGE("Startup: missing resident package or invalid Common_Base controls");
        fail(StartupFailure::Interface);
        return;
    }
    try
    {
        m_batch = std::make_unique<Batch>(std::move(resources));
    }
    catch (const std::exception& error)
    {
        AXLOGE("Startup: could not start resource jobs: {}", error.what());
        fail(StartupFailure::Resources);
        return;
    }
    m_state.phase = StartupPhase::Loading;
    m_state.progress01 = 0.0f;
}

void StartupController::checkResources()
{
    if (!m_batch->poll(m_state.progress01))
        return;
    try
    {
        if (const auto failure = m_batch->finish(); failure != StartupFailure::None)
        {
            fail(failure);
            return;
        }
    }
    catch (const std::exception& error)
    {
        AXLOGE("Startup: resource job failed: {}", error.what());
        fail(StartupFailure::Resources);
        return;
    }

    auto offline = LaunchOptions::offlineBattle();
    if (!AppContext::create(m_batch->takeResources()))
    {
        fail(StartupFailure::Interface);
        return;
    }
    m_ownsContext = true;
    m_batch.reset();
    auto& context = AppContext::get();
    context.init(&m_scene);
    if (offline)
    {
        offline->offlineLaunch = true;
        m_initial = context.screenManager()->switchScreen<gameui::GameScreen>(*offline);
    }
    else
    {
        // 登录页直接解引用导出的子控件。探测用的包引用保留到正式页面接管。
        m_holdsLoginPackage = gameui::FGUIPackageManager::getInstance().load({"UI/Screen_Login"});
        if (!m_holdsLoginPackage || !validateLoginPackage())
        {
            AXLOGE("Startup: missing login package or invalid login controls");
            fail(StartupFailure::Interface);
            return;
        }
        m_initial = context.screenManager()->switchScreen<gameui::LoginScreen>();
    }
}

void StartupController::openFirstScreen(float delta)
{
    auto& context = AppContext::get();
    context.update(delta);
    if (m_initial.pending())
        return;
    if (!m_initial.committed())
    {
        AXLOGE("Startup: initial navigation failed with status {}", static_cast<int>(m_initial.status()));
        fail(StartupFailure::Interface);
        return;
    }
    if (m_holdsLoginPackage)
        context.connectToDefaultServer();
    m_ownsContext = false;
    m_result = Result::Running;
}

StartupController::Result StartupController::update(float delta)
{
    if (m_result != Result::Waiting)
        return m_result;

    // 退出与完成同帧时，先撤销本批。重试换代后旧按钮和旧任务都不能再交付。
    if (auto request = m_view.takeAction(); request && request->attempt == m_state.attempt)
    {
        if (request->action == gameui::StartupAction::Exit)
        {
            m_state = {m_state.attempt + 1, StartupPhase::Leaving, -1.0f, StartupFailure::None};
            m_view.render(m_state);
            release();
            m_result = Result::Exit;
            return m_result;
        }
        if (request->action == gameui::StartupAction::Retry && m_state.phase == StartupPhase::RetryableError)
            m_state = {m_state.attempt + 1, StartupPhase::Preparing, -1.0f, StartupFailure::None};
    }
    if (m_state.phase == StartupPhase::Preparing)
        prepare();
    else if (m_batch)
        checkResources();
    if (m_ownsContext)
        openFirstScreen(delta);
    if (m_result == Result::Waiting)
        m_view.render(m_state);
    return m_result;
}
